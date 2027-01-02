// Online co-op: two machines run the same game in lockstep (kernel32.c, kern32_lockstep) and send each other nothing but
// what their players press. This file is the connection: UDP, straight between the two or through a relay that hands
// packets on (relay/alph_relay.py), so that nobody has to open a port.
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
#include <unistd.h>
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
#define MAX_REPEAT 56                                      // inputs in one packet, which the relay takes up to 1200 bytes of
enum { T_REGISTER, T_ASK, T_PIECE, T_START, T_INPUT, T_BYE, T_REFUSE, T_RELAY, T_LIST, T_LISTED };   // T_REGISTER and T_LIST are for the relay, T_RELAY and T_LISTED from it
enum { CHECK, READY, NO_ROOM, FULL, BUSY };                // what the relay says to T_REGISTER

#pragma pack(push, 1)
typedef struct { uint32_t magic; uint8_t protocol, type, player, zero; char room[16]; } Header;
typedef struct { Header h; uint8_t game[32]; uint32_t at; } Ask;             // at: bytes of the session it has
typedef struct { Header h; uint32_t at, total; uint8_t data[PIECE]; } Piece;
typedef struct { Header h; uint32_t delay; } Start;
typedef struct { Header h; uint64_t cookie, who; } Register;                 // cookie: the relay's last one; who: this player
typedef struct { char version[8]; uint8_t wants; char name[16]; } Notice;     // what the relay's list says of a host's game
typedef struct { Register r; Notice n; } Advertise;
typedef struct { Header h; uint64_t cookie; uint32_t status; } Relayed;
typedef struct { Register r; uint32_t from; } List;
typedef struct { char room[16]; Notice n; uint16_t minutes; } Listing;
typedef struct { Relayed r; uint16_t total, n; Listing game[24]; } Listed;
typedef struct { uint32_t buttons; int16_t stick[4], point[2], look[2]; } Wire;
#define WIRE_MOUSE 0x80000000u                             // of the buttons, which end before these: mouse is not 0,
#define WIRE_VIEW  0x40000000u                             // and it is 2
typedef struct { Header h; uint32_t confirmed, check_step; uint64_t check; uint32_t first, n; Wire input[MAX_REPEAT]; } Input;
#pragma pack(pop)
#define INPUT_BYTES(n) (offsetof(Input, input) + (n) * sizeof(Wire))

static SOCKET sock = INVALID_SOCKET;
static struct sockaddr_in6 peer;                           // or the relay
static int have_peer, relayed;
static char room[16];
static int me;                                             // 0 the host, player 1; 1 the joiner
static uint8_t game[32];
static uint64_t cookie, who, register_next;                // for the relay
static int status = -1;                                    // its last answer
static Notice notice;                                      // the host's, when anybody may join
static int (*tick)(int state);                             // the start screen's, NULL without one
static const char *trouble;                                // why the session did not come about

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

// Asks the relay for this player's place, and again every second: a router may have given the connection a new port, or
// the relay may have started again.
static void keep_place(uint64_t now) {
    if (!relayed || now < register_next) return;
    Advertise a = {{header(T_REGISTER), cookie, who}, notice};
    send_bytes(&a, notice.name[0] ? sizeof a : sizeof a.r);
    register_next = now + (status == READY ? 1000000000 : 300000000);
}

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
        if (h->type == T_RELAY) {
            const Relayed *r = p;
            if (!relayed || n < (int)sizeof *r) continue;
            int fresh = cookie != r->cookie, was = status;
            cookie = r->cookie, status = (int)r->status;
            if (status == CHECK && fresh) register_next = 0, keep_place(plat_now_ns());
            if (was != status) return 0;                   // the caller looks at it
            continue;
        }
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

static SOCKET new_socket(uint16_t port) {
#ifdef _WIN32
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w)) rt32_fatal("online: Windows Sockets do not start");
#endif
    SOCKET sock = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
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
    return sock;
}

// ---- setting up
static int failed(const char *why) {                       // the start screen says it; without one the game ends
    if (!tick) notice32_fatal(why);
    trouble = why;
    return 0;
}
static int cancelled(int state) {
    if (!tick || !tick(state)) return 0;
    trouble = "";
    return 1;
}
// 1: the relay has a place for this player
static int placed(uint64_t begun) {
    if (!relayed || status == READY) return 1;
    if (status == FULL) return failed(me ? "Somebody has already joined this game" : "This code is in use");
    if (status == BUSY) return failed("The relay is busy. Try again in a minute");
    if (status == NO_ROOM) return failed("There is no game with this code");
    if (plat_now_ns() - begun > 10000000000ull) return failed("The relay does not answer");
    return 0;
}
static int host_wait(const uint8_t *session, uint32_t size) {
    uint64_t begun = plat_now_ns(), asked = 0, best = UINT64_MAX;
    rt32_log("online: waiting for the other player");
    if (!tick && !relayed) notice32("Waiting for the other player to join", 0);
    for (;;) {
        uint8_t in[2048];
        struct sockaddr_in6 from;
        uint64_t now = plat_now_ns();
        keep_place(now);
        if (cancelled(!relayed || status == READY ? NET32_OPEN : NET32_CONNECTING)) return 0;
        int n = receive(in, sizeof in, tick ? 15 : 200, &from);
        if (!placed(begun)) {
            if (trouble) return 0;
            continue;
        }
        const Ask *a = (const Ask *)in;
        if (n < (int)sizeof *a || a->h.type != T_ASK) continue;
        if (!have_peer) peer = from, have_peer = 1;
        if (memcmp(a->game, game, sizeof game)) {
            rt32_log("online: the other player has another version of the game");
            if (!tick) notice32("A player with another version of the game tried to join", 0);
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
        return 1;
    }
}

static uint8_t *join_wait(uint32_t *size) {
    uint8_t *session = malloc(MAX_SESSION);
    uint32_t at = 0, total = 0;
    uint64_t next = 0, begun = plat_now_ns();
    rt32_log("online: asking the host for the game");
    if (!tick) notice32("Looking for the host", 0);
    for (;;) {
        uint8_t in[2048];
        struct sockaddr_in6 from;
        uint64_t now = plat_now_ns();
        keep_place(now);
        if (cancelled(total ? NET32_LOADING : NET32_CONNECTING)) return free(session), NULL;
        if (now >= next && (!relayed || status == READY)) {
            Ask a = {header(T_ASK), {0}, at};
            memcpy(a.game, game, sizeof game);
            send_bytes(&a, sizeof a);
            next = now + 250000000;
        }
        int n = receive(in, sizeof in, tick ? 15 : 50, &from);
        if (!placed(begun)) {
            if (trouble) return free(session), NULL;
            continue;
        }
        if (!n) {
            if (plat_now_ns() - begun > (tick ? 30000000000ull : 120000000000ull) && !total) return failed("The host does not answer"), free(session), NULL;
            continue;
        }
        begun = plat_now_ns();
        const Header *h = (const Header *)in;
        const Piece *p = (const Piece *)in;
        const Start *s = (const Start *)in;
        if (h->type == T_REFUSE) return failed("The host has another version of the game or of Alph"), free(session), NULL;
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

// ---- the relay's list of games anybody may join. It has a socket of its own, open while the start screen shows the list.
static SOCKET list = INVALID_SOCKET;
static struct sockaddr_in6 list_at;
static uint64_t list_cookie, list_next;
static Net32Game listed[NET32_GAMES];
static int list_n;

static void close_socket(SOCKET s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}
static void list_ask(uint32_t from) {
    List l = {{{MAGIC, NET32_PROTOCOL, T_LIST, 0, 0, {0}}, list_cookie, 0}, from};
    sendto(list, (const char *)&l, sizeof l, 0, (const struct sockaddr *)&list_at, sizeof list_at);
}
int net32_list_open(const char *relay) {
    net32_list_close();
    list = new_socket(0);
    list_cookie = 0, list_next = 0, list_n = 0;
    if (resolve(relay, NET32_RELAY_PORT, &list_at)) return 1;
    net32_list_close();
    return 0;
}
void net32_list_close(void) {
    if (list != INVALID_SOCKET) close_socket(list);
    list = INVALID_SOCKET;
}
int net32_list(const Net32Game **games) {
    if (list == INVALID_SOCKET) return -1;
    uint64_t now = plat_now_ns();
    if (now >= list_next) list_next = now + 2000000000, list_ask(0);
    int got = -1;
    for (;;) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(list, &set);
        struct timeval t = {0, 0};
        if (select((int)list + 1, &set, NULL, NULL, &t) <= 0) break;
        uint8_t in[2048];
        struct sockaddr_in6 from;
        socklen_t len = sizeof from;
        int n = (int)recvfrom(list, (char *)in, sizeof in, 0, (struct sockaddr *)&from, &len);
        const Listed *l = (const Listed *)in;
        if (n < (int)sizeof l->r || !same(&from, &list_at) || l->r.h.magic != MAGIC || l->r.h.type != T_LISTED) continue;
        if (l->r.status == CHECK) {
            if (list_cookie != l->r.cookie) list_cookie = l->r.cookie, list_ask(0);
            continue;
        }
        if (n < (int)offsetof(Listed, game) || l->n > 24 || n < (int)(offsetof(Listed, game) + l->n * sizeof(Listing))) continue;
        list_n = 0;
        for (int i = 0; i < l->n && list_n < NET32_GAMES; i++) {
            const Listing *g = &l->game[i];
            Net32Game *o = &listed[list_n++];
            *o = (Net32Game){.wants = g->n.wants, .minutes = g->minutes, .total = l->total};
            snprintf(o->room, sizeof o->room, "%.15s", g->room);
            snprintf(o->version, sizeof o->version, "%.8s", g->n.version);
            snprintf(o->name, sizeof o->name, "%.16s", g->n.name);
            for (char *c = o->name; *c; c++) if (*c < 32 || *c > 126) *c = '?';
            for (char *c = o->version; *c; c++) if (*c < 32 || *c > 126) *c = '?';
        }
        got = list_n;
    }
    *games = listed;
    return got;
}

// ---- play
static void send_input(void) {                             // mu held
    Input p = {header(T_INPUT), got_to, last_check, checks[last_check % HISTORY].check, confirmed, 0, {{0}}};
    p.n = sent_to - confirmed < MAX_REPEAT ? sent_to - confirmed : MAX_REPEAT;
    for (uint32_t i = 0; i < p.n; i++) {
        const NetInput *k = &mine[(confirmed + i) % HISTORY];
        p.input[i].buttons = ((uint32_t)k->buttons & ~(WIRE_MOUSE | WIRE_VIEW)) | (k->mouse ? WIRE_MOUSE : 0) | (k->mouse == 2 ? WIRE_VIEW : 0);
        memcpy(p.input[i].point, k->point, sizeof k->point), memcpy(p.input[i].look, k->look, sizeof k->look);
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
        keep_place(plat_now_ns());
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
                uint32_t b = p->input[i].buttons;
                k->buttons = b & ~(WIRE_MOUSE | WIRE_VIEW), k->mouse = !(b & WIRE_MOUSE) ? 0 : b & WIRE_VIEW ? 2 : 1;
                memcpy(k->point, p->input[i].point, sizeof k->point), memcpy(k->look, p->input[i].look, sizeof k->look);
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

const char *net32_trouble(void) { return trouble; }
int net32_start(const Net32Options *o, const uint8_t id[32], const uint8_t *session, uint32_t size, uint8_t **got, uint32_t *got_size) {
    memcpy(game, id, sizeof game);
    memset(room, 0, sizeof room);
    if (o->room) snprintf(room, sizeof room, "%s", o->room);
    me = !o->host, relayed = o->relay != NULL, tick = o->tick, trouble = NULL;
    have_peer = 0, cookie = 0, status = -1, register_next = 0;
    if (!plat_random(&who, sizeof who)) who = plat_now_ns();
    if (relayed && !room[0]) rt32_fatal("online: a relay needs a room name (--room), the same for both players");
    memset(&notice, 0, sizeof notice);
    if (o->host && o->name) {
        memcpy(notice.name, o->name, strnlen(o->name, sizeof notice.name));
        if (o->version) memcpy(notice.version, o->version, strnlen(o->version, sizeof notice.version));
        notice.wants = (uint8_t)o->wants;
    }
    sock = new_socket(o->host && !relayed ? o->port ? o->port : NET32_PORT : 0);
    const char *to = relayed ? o->relay : o->join;
    int ok = 1;
    if (to) {
        if (!resolve(to, relayed ? NET32_RELAY_PORT : NET32_PORT, &peer)) {
            rt32_log("online: there is no computer named %s", to);
            ok = failed(relayed ? "The relay was not found. Is this PC online?" : "There is no computer of that name");
        }
        have_peer = ok;
    }
    if (ok && o->host) {
        if (size > MAX_SESSION) rt32_fatal("online: the save is too large to send");
        ok = host_wait(session, size);
    } else if (ok) ok = (*got = join_wait(got_size)) != NULL;
    if (!ok) {
        for (int i = 0; i < 3 && relayed && status == READY; i++) send_header(T_BYE);
        close_socket(sock);
        sock = INVALID_SOCKET;
        return 0;
    }
    heard_ns = plat_now_ns();
    sent_to = got_to = confirmed = delay;                  // nobody presses anything in the first steps
    playing = 1;
    if (!plat_thread_spawn(receiver, NULL, "online", 0)) rt32_fatal("online: cannot start a thread");
    atexit(net32_stop);
    return 1;
}
