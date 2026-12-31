// Online co-op: two machines run the same game in lockstep (kernel32.c, kern32_lockstep) and send each other nothing but
// what their players press. This file is the connection: UDP, straight between the two or through a relay that hands
// packets on (tools/alph_relay.py), for players who cannot open a port.
//
// Setting up: the joiner asks for the session, which the host sends in pieces: its settings, the date and its save, so
// that both start from the same state. In play each step's input is meant for the step `delay` later, and a packet
// repeats every input the other side has not confirmed, so a lost packet costs nothing unless several in a row are lost.
// Every packet carries a checksum of the simulation at a recent step. The other side's packets are untrusted: every
// length and file name is checked.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net32.h"
#include "platform/platform.h"
#include "runtime32.h"
#include "services32.h"

#define MAGIC 0x48504C41u                                  // "ALPH"
#define PIECE 1024
#define MAX_SESSION (4u << 20)
#define HISTORY 1024                                       // steps kept; a power of two
#define MAX_REPEAT 64                                      // inputs in one packet
enum { T_REGISTER, T_ASK, T_PIECE, T_START, T_INPUT, T_BYE, T_REFUSE };   // T_REGISTER is for the relay alone

#pragma pack(push, 1)
typedef struct { uint32_t magic; uint8_t protocol, type, player, zero; char room[16]; } Header;
typedef struct { Header h; uint8_t game[32]; uint32_t at; } Ask;             // at: bytes of the session it has
typedef struct { Header h; uint32_t at, total; uint8_t data[PIECE]; } Piece;
typedef struct { Header h; uint32_t delay; } Start;
typedef struct { uint32_t buttons; int16_t stick[4]; } Wire;
typedef struct { Header h; uint32_t confirmed, check_step; uint64_t check; uint32_t first, n; Wire input[MAX_REPEAT]; } Input;
#pragma pack(pop)
#define INPUT_BYTES(n) (offsetof(Input, input) + (n) * sizeof(Wire))

static SOCKET sock = INVALID_SOCKET;
static struct sockaddr_in6 peer;                           // or the relay
static int have_peer, relayed;
static char room[16];
static int me;                                             // 0 the host, player 1; 1 the joiner
static uint8_t game[32];

static PlatMutex mu = PLAT_MUTEX_INIT;                     // all below
static PlatCond news = PLAT_COND_INIT;
static uint32_t delay = 2, sent_to, got_to, confirmed;     // inputs exist up to, but without, these steps
static NetInput mine[HISTORY], theirs[HISTORY];
static struct { uint32_t step; uint64_t check; } checks[HISTORY], their_check;
static uint32_t apart_at, last_check;
static int playing, gone, closing;
static uint64_t heard_ns;

static Header header(int type) {
    Header h = {MAGIC, NET32_PROTOCOL, (uint8_t)type, (uint8_t)me, 0, {0}};
    memcpy(h.room, room, sizeof room);
    return h;
}
static void send_bytes(const void *p, size_t n) {
    if (have_peer) sendto(sock, p, (int)n, 0, (const struct sockaddr *)&peer, sizeof peer);
}
static void send_header(int type) { Header h = header(type); send_bytes(&h, sizeof h); }

static int same(const struct sockaddr_in6 *a, const struct sockaddr_in6 *b) {
    return a->sin6_port == b->sin6_port && !memcmp(&a->sin6_addr, &b->sin6_addr, sizeof a->sin6_addr);
}

// One packet of the other side, within ms; 0 when there is none. from: where it came from.
static int receive(void *p, size_t size, int ms, struct sockaddr_in6 *from) {
    uint64_t end = plat_now_ns() + (uint64_t)ms * 1000000;
    for (;;) {
        uint64_t now = plat_now_ns();
        long left = now < end ? (long)((end - now) / 1000) : 0;
        fd_set set;
        FD_ZERO(&set);
        FD_SET(sock, &set);
        struct timeval t = {left / 1000000, left % 1000000};
        if (select((int)sock + 1, &set, NULL, NULL, &t) <= 0) return 0;
        socklen_t len = sizeof *from;
        int n = (int)recvfrom(sock, p, (int)size, 0, (struct sockaddr *)from, &len);
        const Header *h = p;
        if (n < (int)sizeof *h || h->magic != MAGIC || h->player == me || memcmp(h->room, room, sizeof room)) continue;
        if (have_peer && !same(from, &peer)) continue;
        if (h->protocol != NET32_PROTOCOL) {
            if (h->type == T_ASK) send_header(T_REFUSE);
            rt32_log("online: the other side has another version of Alph (protocol %u, this one %u)", h->protocol, NET32_PROTOCOL);
            continue;
        }
        return n;
    }
}

static int resolve(const char *where, uint16_t port, struct sockaddr_in6 *out) {   // "name", "name:port", "[v6]:port"
    char name[256], number[8];
    snprintf(name, sizeof name, "%s", where);
    snprintf(number, sizeof number, "%u", port);
    char *colon = strrchr(name, ':'), *bracket = strchr(name, ']');
    if (colon && (bracket ? colon > bracket : strchr(name, ':') == colon)) *colon = 0, snprintf(number, sizeof number, "%s", colon + 1);
    char *host = name;
    if (*host == '[' && bracket) host++, *bracket = 0;
    struct addrinfo hints = {.ai_family = AF_INET6, .ai_socktype = SOCK_DGRAM, .ai_flags = AI_V4MAPPED | AI_ALL}, *found = NULL;
    if (getaddrinfo(host, number, &hints, &found) || !found) return 0;
    const struct addrinfo *pick = found;                   // IPv4 first: a home's IPv6 is more often closed
    for (const struct addrinfo *a = found; a; a = a->ai_next)
        if (IN6_IS_ADDR_V4MAPPED(&((struct sockaddr_in6 *)a->ai_addr)->sin6_addr)) { pick = a; break; }
    memcpy(out, pick->ai_addr, sizeof *out);
    freeaddrinfo(found);
    return 1;
}

static void open_socket(uint16_t port) {
#ifdef _WIN32
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w)) rt32_fatal("online: Windows Sockets do not start");
#endif
    sock = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    int off = 0;
    setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off);
#ifdef _WIN32
    BOOL no = FALSE;                                       // a closed port at the other end must not fail our next receive
    DWORD bytes;
    WSAIoctl(sock, _WSAIOW(IOC_VENDOR, 12), &no, sizeof no, NULL, 0, &bytes, NULL, NULL);
#endif
    struct sockaddr_in6 any = {.sin6_family = AF_INET6, .sin6_port = htons(port), .sin6_addr = in6addr_any};
    if (sock == INVALID_SOCKET || bind(sock, (struct sockaddr *)&any, sizeof any))
        rt32_fatal("online: UDP port %u is in use", port);
}

// ---- setting up
static void host_wait(const uint8_t *session, uint32_t size) {
    uint64_t next = 0, asked = 0, best = UINT64_MAX;
    rt32_log("online: waiting for the other player");
    notice32("Waiting for the other player to join", 0);
    for (;;) {
        uint8_t in[2048];
        struct sockaddr_in6 from;
        uint64_t now = plat_now_ns();
        if (relayed && now >= next) send_header(T_REGISTER), next = now + 1000000000;
        int n = receive(in, sizeof in, 200, &from);
        const Ask *a = (const Ask *)in;
        if (n < (int)sizeof *a || a->h.type != T_ASK) continue;
        if (!have_peer) peer = from, have_peer = 1;
        if (memcmp(a->game, game, sizeof game)) {
            rt32_log("online: the other player has another version of the game");
            notice32("A player with another version of the game tried to join", 0);
            send_header(T_REFUSE);
            if (!relayed) have_peer = 0;
            continue;
        }
        now = plat_now_ns();
        if (asked && now - asked < best) best = now - asked;                 // a round trip: the pieces out, the next question in
        if (a->at < size) {
            asked = now;
            for (uint32_t at = a->at, k = 0; at < size && k < 16; k++, at += PIECE) {
                Piece p = {header(T_PIECE), at, size, {0}};
                uint32_t bytes = size - at < PIECE ? size - at : PIECE;
                memcpy(p.data, session + at, bytes);
                send_bytes(&p, offsetof(Piece, data) + bytes);
            }
            continue;
        }
        double ms = best == UINT64_MAX ? 100 : (double)best / 1e6;
        delay = 1 + (uint32_t)(ms / 2 / 33.3 + 0.999);
        const char *forced = getenv("ALPH_NET_DELAY");
        if (forced) delay = (uint32_t)atoi(forced);
        delay = delay < 1 ? 1 : delay > 12 ? 12 : delay;
        rt32_log("online: connected; a round trip takes %.0f ms, so input is %u steps ahead", ms, delay);
        notice32("The other player is here", 4);
        Start s = {header(T_START), delay};
        for (int i = 0; i < 3; i++) send_bytes(&s, sizeof s);
        return;
    }
}

static uint8_t *join_wait(uint32_t *size) {
    uint8_t *session = malloc(MAX_SESSION);
    uint32_t at = 0, total = 0;
    uint64_t next = 0, begun = plat_now_ns();
    rt32_log("online: asking the host for the game");
    notice32("Looking for the host", 0);
    for (;;) {
        uint8_t in[2048];
        struct sockaddr_in6 from;
        uint64_t now = plat_now_ns();
        if (now >= next) {
            Ask a = {header(T_ASK), {0}, at};
            memcpy(a.game, game, sizeof game);
            send_bytes(&a, sizeof a);
            next = now + 250000000;
        }
        int n = receive(in, sizeof in, 50, &from);
        if (!n) {
            if (plat_now_ns() - begun > 120000000000ull) notice32_fatal("The host does not answer");
            continue;
        }
        const Header *h = (const Header *)in;
        const Piece *p = (const Piece *)in;
        const Start *s = (const Start *)in;
        if (h->type == T_REFUSE) notice32_fatal("The host has another version of the game or of Alph");
        if (h->type == T_PIECE && n > (int)offsetof(Piece, data)) {
            uint32_t bytes = (uint32_t)n - offsetof(Piece, data);
            if (p->total > MAX_SESSION || (total && p->total != total)) continue;
            total = p->total;
            if (p->at != at || bytes > total - at) continue;                 // out of order: asked for again
            memcpy(session + at, p->data, bytes);
            at += bytes;
            if (at == total || at / PIECE % 16 == 0) next = 0;
        }
        if (h->type == T_START && n >= (int)sizeof *s && total && at == total && s->delay >= 1 && s->delay <= 12) {
            delay = s->delay;
            rt32_log("online: connected; input is %u steps ahead", delay);
            notice32("Connected to the host", 4);
            *size = total;
            return session;
        }
    }
}

// ---- play
static void send_input(void) {                             // mu held
    Input p = {header(T_INPUT), got_to, last_check, checks[last_check % HISTORY].check, confirmed, 0, {{0}}};
    p.n = sent_to - confirmed < MAX_REPEAT ? sent_to - confirmed : MAX_REPEAT;
    for (uint32_t i = 0; i < p.n; i++) {
        const NetInput *k = &mine[(confirmed + i) % HISTORY];
        p.input[i].buttons = (uint32_t)k->buttons;
        for (int s = 0; s < 4; s++) p.input[i].stick[s] = (int16_t)k->stick[s];
    }
    send_bytes(&p, INPUT_BYTES(p.n));
}

static void compare(void) {                                // mu held: the same step's checksum on both sides
    uint32_t s = their_check.step;
    if (!s || checks[s % HISTORY].step != s || checks[s % HISTORY].check == their_check.check || apart_at) return;
    apart_at = s;
    rt32_log("online: the two games are no longer the same at step %u", s);
}

static void receiver(void *arg) {
    (void)arg;
    uint8_t in[2048];
    struct sockaddr_in6 from;
    for (;;) {
        int n = receive(in, sizeof in, 15, &from);
        plat_mutex_lock(&mu);
        if (closing) { plat_mutex_unlock(&mu); return; }
        const Header *h = (const Header *)in;
        const Input *p = (const Input *)in;
        if (n) heard_ns = plat_now_ns();
        if (n && h->type == T_ASK) {                       // the start was lost
            Start s = {header(T_START), delay};
            send_bytes(&s, sizeof s);
        } else if (n && h->type == T_BYE) {
            gone = 1;
        } else if (n >= (int)INPUT_BYTES(0) && h->type == T_INPUT && p->n <= MAX_REPEAT && n >= (int)INPUT_BYTES(p->n)) {
            for (uint32_t i = 0; i < p->n; i++) {
                if (p->first + i != got_to) continue;
                NetInput *k = &theirs[got_to++ % HISTORY];
                k->buttons = p->input[i].buttons;
                for (int s = 0; s < 4; s++) k->stick[s] = p->input[i].stick[s];
            }
            if (p->confirmed > confirmed && p->confirmed <= sent_to) confirmed = p->confirmed;
            if (p->check_step > their_check.step) their_check.step = p->check_step, their_check.check = p->check, compare();
        } else if (!n) send_input();                       // nothing for a while: what was sent may be lost
        plat_cond_broadcast(&news);
        plat_mutex_unlock(&mu);
    }
}

void net32_check(uint32_t step, uint64_t check) {
    plat_mutex_lock(&mu);
    checks[step % HISTORY].step = step, checks[step % HISTORY].check = check;
    last_check = step;
    compare();
    plat_mutex_unlock(&mu);
}

static double wait_ms;
static uint32_t waits;
void net32_exchange(uint32_t step, const NetInput *local, NetInput both[2]) {
    static const NetInput none;
    plat_mutex_lock(&mu);
    if (!gone) {
        mine[sent_to++ % HISTORY] = *local;                // for the step `delay` ahead: net32_start put in the first ones
        send_input();
    }
    uint64_t begun = plat_now_ns(), said = 0;
    while (!gone && got_to <= step) {
        plat_cond_wait_ns(&news, &mu, 100000000);
        uint64_t now = plat_now_ns(), silent = now - heard_ns;
        if (!said && now - begun > 1000000000) said = now, rt32_log("online: waiting for the other player at step %u", step), notice32("Waiting for the other player", 0);
        if (now - begun > 30000000000ull && silent > 20000000000ull) gone = 1;
    }
    if (said && !gone) notice32(NULL, 0);
    uint64_t waited = plat_now_ns() - begun;
    double ms = (double)waited / 1e6;
    frame32_idle(waited);
    if (ms > 1) wait_ms += ms, waits++;
    both[me] = step < delay ? none : mine[step % HISTORY];
    both[!me] = got_to > step ? theirs[step % HISTORY] : none;
    // Two games that differ only drift further apart. The host's goes on alone, and is what the two can start from again.
    int left = gone && got_to <= step, apart = apart_at != 0 && !gone;
    if (apart && !me) gone = 1;
    plat_mutex_unlock(&mu);
    if (apart && getenv("ALPH_NET_STRICT")) rt32_fatal("online: the two games are no longer the same");
    if (apart && me) notice32_fatal("The two games no longer match. Join again when the host has saved and restarted");
    if (left && me) notice32_fatal("The host has left the game");
    if ((left || apart) && playing) {
        playing = 0;
        rt32_log("online: the game goes on without the other player");
        notice32(apart ? "The two games no longer match. Save, then host again to go on together" : "The other player has left", 10);
    }
}

int net32_me(void) { return me; }
int net32_peek(uint32_t step, int player, NetInput *in) {
    plat_mutex_lock(&mu);
    int known = !gone && step >= delay && step < (player == me ? sent_to : got_to);
    if (known) *in = player == me ? mine[step % HISTORY] : theirs[step % HISTORY];
    plat_mutex_unlock(&mu);
    return known;
}

void net32_stop(void) {
    if (sock == INVALID_SOCKET) return;
    plat_mutex_lock(&mu);
    closing = 1;
    if (!gone) for (int i = 0; i < 3; i++) send_header(T_BYE);
    if (waits) rt32_log("online: waited %u times for the other player, %.1f ms each", waits, wait_ms / waits);
    plat_mutex_unlock(&mu);
}

uint8_t *net32_start(const Net32Options *o, const uint8_t id[32], const uint8_t *session, uint32_t size, uint32_t *got) {
    uint8_t *theirs_session = NULL;
    memcpy(game, id, sizeof game);
    if (o->room) snprintf(room, sizeof room, "%s", o->room);
    me = !o->host;
    relayed = o->relay != NULL;
    if (relayed && !room[0]) rt32_fatal("online: a relay needs a room name (--room), the same for both players");
    open_socket(o->host && !relayed ? o->port ? o->port : NET32_PORT : 0);
    const char *to = relayed ? o->relay : o->join;
    if (to) {
        if (!resolve(to, relayed ? NET32_RELAY_PORT : NET32_PORT, &peer)) rt32_fatal("online: there is no computer named %s", to);
        have_peer = 1;
    }
    if (o->host) {
        if (size > MAX_SESSION) rt32_fatal("online: the save is too large to send");
        host_wait(session, size);
    } else theirs_session = join_wait(got);
    heard_ns = plat_now_ns();
    sent_to = got_to = confirmed = delay;                  // nobody presses anything in the first steps
    playing = 1;
    if (!plat_thread_spawn(receiver, NULL, "online", 0)) rt32_fatal("online: cannot start a thread");
    atexit(net32_stop);
    return theirs_session;
}
