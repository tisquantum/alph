"""The relay of Alph's online co-op: it hands the packets of a game from one player to the other, so that neither has to
open a port or learns the other's address. README.md says how to run one.

    python alph_relay.py [--port 35101] [--bind ADDRESS]

It needs Python 3 alone, writes no file, and logs numbers only: no addresses, no codes. One process serves everybody, as
a game's two players have to meet in it.

A packet begins with the header of runtime/a32/net32.c: "ALPH", protocol, type, player (0 the host, 1 the joiner), a
zero byte, and the name of the room, the invite code. A player asks for their place with REGISTER, which carries

    cookie   what the relay last told this address, 0 at first. It proves that the address is the sender's own: nobody
             can have the relay send a stranger a game by writing their address on a packet.
    who      a random number of the player's. With it the place follows them when their router gives them a new port.

and hears back a status with the cookie to use. Until the cookie is right the answer is no longer than the question.
Everything else from an address that has a place goes to the other player of the room, unread.

A host who wants anybody to join adds a notice to REGISTER: a name, the version of Alph and what they would like to play.
LIST asks for those notices whose host is still alone, a page at a time. Rooms without a notice are never told of.

--delay, --jitter (ms, one way) and --loss (percent) make a bad connection of it, for tests.
"""
import argparse
import hashlib
import heapq
import random
import secrets
import select
import signal
import socket
import struct
import sys
import time

HEADER = 24
REGISTER, BYE, RELAY, LIST, LISTED = 0, 5, 7, 8, 9
CHECK, READY, NO_ROOM, FULL, BUSY = range(5)     # statuses: net32.c, enum of the same names
QUESTION = struct.Struct('<QQ')                  # cookie, who
ANSWER = struct.Struct('<QI')                    # cookie, status
NOTICE = struct.Struct('<8sB16s')                # version, wants, name: after the QUESTION of a host
PAGE = struct.Struct('<I')                       # the first game wanted: after the QUESTION of LIST
GAMES = struct.Struct('<HH')                     # how many there are, and in this answer: after the ANSWER
GAME = struct.Struct('<16s8sB16sH')              # code, version, wants, name, minutes: each of them
IN_PAGE = 24
WANTS = 4
LARGEST = 1200                                   # bytes of a packet: a piece of a save has 1,056

IDLE = 60                                        # seconds until a silent player's place is free
HERE = 6                                         # a waiting host asks for the place every second: silent for so long, gone
ROOMS = 1000
PLACES_OF_ADDRESS = 16                           # a school or a café is one address
TRIES = 20                                       # codes one address may ask for that nobody hosts, a minute
QUESTIONS = 30                                   # REGISTER packets of one address, a second
PACKETS = (600, 6000)                            # of a room: a second, and at once. A game needs about 200
BYTES = (80_000, 6_000_000)                      # the same: a game needs about 25,000; a save goes over at its start


class Bucket:
    """Lets `rate` a second through, and `most` at once after a rest."""

    def __init__(self, rate, most, now):
        self.rate, self.most, self.left, self.at = rate, most, most, now

    def take(self, n, now):
        self.left = min(self.most, self.left + (now - self.at) * self.rate)
        self.at = now
        if self.left < n:
            return False
        self.left -= n
        return True


class Room:
    def __init__(self, now):
        self.players = [None, None]              # [address, who, last heard]
        self.notice, self.begun = None, now
        self.packets, self.bytes = Bucket(*PACKETS, now), Bucket(*BYTES, now)


class Relay:
    def __init__(self, send, clock=time.monotonic):
        self.send, self.clock = send, clock
        self.secret = secrets.token_bytes(32)
        self.rooms = {}                          # name: Room
        self.places = {}                         # address: (name, player)
        self.questions, self.tries, self.held = {}, {}, {}   # of an IP address: Bucket, Bucket, places
        self.passed = self.dropped = 0
        self.games, self.games_at = [], -9
        self.swept = clock()

    def cookie(self, address):
        digest = hashlib.blake2b(f'{address[0]} {address[1]}'.encode(), key=self.secret, digest_size=8).digest()
        return int.from_bytes(digest, 'little') or 1

    def packet(self, data, address):
        if not HEADER <= len(data) <= LARGEST or data[:4] != b'ALPH' or data[6] > 1:
            self.dropped += 1
            return
        now = self.clock()
        if now - self.swept > 5:
            self.sweep(now)
        name, player = data[8:24], data[6]
        if data[5] in (REGISTER, LIST):
            self.register(data, name, player, address, now)
            return
        room = self.rooms.get(name)
        if self.places.get(address) != (name, player) or not room:
            self.dropped += 1
            return
        # A goodbye comes three times: the place is kept a moment for the others
        room.players[player][2] = now - IDLE + 3 if data[5] == BYE else now
        other = room.players[1 - player]
        if not other or not room.packets.take(1, now) or not room.bytes.take(len(data), now):
            self.dropped += 1
            return
        self.passed += 1
        self.send(data, other[0])

    def register(self, data, name, player, address, now):
        ip = address[0]
        if ip not in self.questions:
            if len(self.questions) >= 50_000:
                return
            self.questions[ip] = Bucket(QUESTIONS, 2 * QUESTIONS, now)
        rest, listing = data[HEADER + QUESTION.size:], data[5] == LIST
        if len(data) < HEADER + QUESTION.size or name.strip(b'\0') == b'' and not listing or not self.questions[ip].take(1, now):
            self.dropped += 1
            return
        cookie, who = QUESTION.unpack_from(data, HEADER)
        right, page = cookie == self.cookie(address), b''
        if not right:
            status = CHECK
        elif listing:
            status, page = READY, self.page(rest, now)
        else:
            status = self.place(name, player, who, address, now)
            if status == READY and not player:
                self.rooms[name].notice = notice(rest)
        header = data[:5] + bytes((LISTED if listing else RELAY, 2, 0)) + name
        self.send(header + ANSWER.pack(self.cookie(address), status) + page, address)

    def page(self, rest, now):
        if now - self.games_at > 1:              # everybody who looks within a second sees the same
            self.games_at = now
            open_ = [(room.begun, name, room.notice) for name, room in self.rooms.items()
                     if room.notice and room.players[0] and not room.players[1] and now - room.players[0][2] < HERE]
            self.games = [GAME.pack(name, *told, min(int(now - begun) // 60, 65535)) for begun, name, told in sorted(open_, reverse=True)]
        at = PAGE.unpack_from(rest)[0] if len(rest) >= PAGE.size else 0
        some = self.games[at:at + IN_PAGE]
        return GAMES.pack(len(self.games), len(some)) + b''.join(some)

    def place(self, name, player, who, address, now):
        ip, room = address[0], self.rooms.get(name)
        if room and room.players[player]:
            mine = room.players[player]
            if mine[1] != who:
                return FULL
            if mine[0] != address:
                self.free(name, player)
                room = self.rooms.get(name)
            else:
                mine[2] = now
                return READY
        if self.places.get(address, (name, player)) != (name, player):
            self.free(*self.places[address])     # this player has begun another game
            room = self.rooms.get(name)
        if self.held.get(ip, 0) >= PLACES_OF_ADDRESS:
            return BUSY
        if not room:
            if player:
                tries = self.tries.setdefault(ip, Bucket(TRIES / 60, TRIES, now))
                return NO_ROOM if tries.take(1, now) else BUSY
            if len(self.rooms) >= ROOMS:
                return BUSY
            room = self.rooms[name] = Room(now)
        room.players[player] = [address, who, now]
        self.places[address] = (name, player)
        self.held[ip] = self.held.get(ip, 0) + 1
        return READY

    def free(self, name, player):
        """Takes a player's place away, and the room with its last player."""
        room = self.rooms[name]
        address = room.players[player][0]
        room.players[player] = None
        del self.places[address]
        self.held[address[0]] -= 1
        if not self.held[address[0]]:
            del self.held[address[0]]
        if room.players == [None, None]:
            del self.rooms[name]

    def sweep(self, now):
        self.swept = now
        for name, room in list(self.rooms.items()):
            for player in (0, 1):
                if room.players[player] and now - room.players[player][2] > IDLE:
                    self.free(name, player)
        for kept, most in ((self.questions, 60), (self.tries, 600)):
            for ip in [ip for ip, b in kept.items() if now - b.at > most]:
                del kept[ip]


def notice(data):
    """A host's notice as others may see it, or None: letters, digits and a few signs, as net32.c lets a player write."""
    if len(data) < NOTICE.size:
        return None
    version, wants, name = NOTICE.unpack_from(data)

    def plain(text):
        text = text.split(b'\0')[0].decode('ascii', 'replace')
        return ' '.join(''.join(c for c in text if c.isascii() and (c.isalnum() or c in ' .-_')).split()).encode()
    name = plain(name)
    return (plain(version), wants if wants < WANTS else 0, name) if name else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--port', type=int, default=35101)
    ap.add_argument('--bind', default='::', help='the address or name to listen at; every one of this machine by default')
    ap.add_argument('--delay', type=float, default=0)
    ap.add_argument('--jitter', type=float, default=0)
    ap.add_argument('--loss', type=float, default=0)
    o = ap.parse_args()
    family, _, _, _, where = socket.getaddrinfo(o.bind, o.port, type=socket.SOCK_DGRAM)[0]
    s = socket.socket(family, socket.SOCK_DGRAM)
    if family == socket.AF_INET6:
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
    if hasattr(socket, 'SIO_UDP_CONNRESET'):
        s.ioctl(socket.SIO_UDP_CONNRESET, False)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
    s.setblocking(False)
    s.bind(where)
    late = []                                    # (when, number, packet, address)
    numbers = iter(range(1 << 62))

    def send(packet, to):
        try:
            s.sendto(packet, to)
        except OSError:
            pass

    def send_badly(packet, to):
        if random.uniform(0, 100) >= o.loss:
            heapq.heappush(late, (time.monotonic() + (o.delay + random.uniform(0, o.jitter)) / 1000, next(numbers), packet, to))

    def end(*_):
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, end)
    relay = Relay(send_badly if o.delay or o.jitter or o.loss else send)
    print(f'relay: UDP port {o.port}', flush=True)
    said, before = time.monotonic(), None
    while True:
        now = time.monotonic()
        while late and late[0][0] <= now:
            send(*heapq.heappop(late)[2:])
        if select.select([s], [], [], min(5, max(0, late[0][0] - now)) if late else 5)[0]:
            for _ in range(64):                  # then the late ones and the log get their turn
                try:
                    packet, address = s.recvfrom(2048)
                except BlockingIOError:
                    break
                except OSError:
                    continue
                relay.packet(packet, address[:2])
        if now - said > 60:
            relay.sweep(now)
            state = (len(relay.rooms), len(relay.places), relay.passed, relay.dropped)
            if state != before:
                print('relay: {} games, {} players; since the start {} packets passed on, {} dropped'.format(*state), flush=True)
            said, before = now, state


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
