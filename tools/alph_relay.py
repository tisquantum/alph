"""The relay of Alph's online co-op, for players who cannot open a port: run it on any machine both can reach.

    python alph_relay.py [--port 35101]

Both players start the game with --relay <this machine> and the same --room name, one of them with --host. The relay hands
each packet of a room to the other player in it. It keeps nothing, knows nothing of the game, and needs only Python 3.

--delay, --jitter (ms, one way) and --loss (percent) make a bad connection of it, for tests.
"""
import argparse
import heapq
import random
import select
import socket
import time

HEADER = 24              # net32.c, Header: magic, protocol, type, player, zero, char room[16]
IDLE = 60                # seconds until a silent player's place is free
MOST = 4096              # rooms
RATE = 4000              # packets a second for one room: a session needs about 200


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--port', type=int, default=35101)
    ap.add_argument('--delay', type=float, default=0)
    ap.add_argument('--jitter', type=float, default=0)
    ap.add_argument('--loss', type=float, default=0)
    o = ap.parse_args()
    s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
    s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
    if hasattr(socket, 'SIO_UDP_CONNRESET'):
        s.ioctl(socket.SIO_UDP_CONNRESET, False)
    s.bind(('::', o.port))
    print(f'relay: UDP port {o.port}', flush=True)
    rooms = {}           # name: {player: (address, last heard)}
    counts, second = {}, 0
    late = []            # (when, number, packet, address)
    n = 0
    while True:
        now = time.monotonic()
        while late and late[0][0] <= now:
            _, _, packet, to = heapq.heappop(late)
            send(s, packet, to)
        wait = max(0, late[0][0] - now) if late else 5
        if not select.select([s], [], [], wait)[0]:
            continue
        try:
            packet, address = s.recvfrom(2048)
        except OSError:
            continue
        if len(packet) < HEADER or packet[:4] != b'ALPH' or packet[6] > 1:
            continue
        player, name = packet[6], packet[8:24]
        now = time.monotonic()
        if int(now) != second:
            second = int(now)
            counts.clear()
            for r in [r for r, who in rooms.items() if all(now - t > IDLE for _, t in who.values())]:
                del rooms[r]
        if name not in rooms:
            if len(rooms) >= MOST or not name.strip(b'\0'):
                continue
            rooms[name] = {}
        counts[name] = counts.get(name, 0) + 1
        if counts[name] > RATE:
            continue
        room = rooms[name]
        if player in room and room[player][0] != address and now - room[player][1] < IDLE:
            continue     # the place is taken
        room[player] = (address, now)
        other = room.get(1 - player)
        if not other or random.uniform(0, 100) < o.loss:
            continue
        if o.delay or o.jitter:
            n += 1
            heapq.heappush(late, (now + (o.delay + random.uniform(0, o.jitter)) / 1000, n, packet, other[0]))
        else:
            send(s, packet, other[0])


def send(s, packet, to):
    try:
        s.sendto(packet, to)
    except OSError:
        pass


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        pass
