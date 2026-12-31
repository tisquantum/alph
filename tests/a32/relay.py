"""The relay of online co-op (relay/alph_relay.py): who gets a place, what is passed on, and the limits. No game files."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'relay'))
import alph_relay as r  # noqa: E402

A, B, C = ('192.0.2.1', 1000), ('192.0.2.2', 2000), ('192.0.2.3', 3000)


def head(kind, player, room):
    return b'ALPH' + bytes((2, kind, player, 0)) + room.ljust(16, b'\0')


class Relayed(unittest.TestCase):
    def setUp(self):
        self.now, self.sent = 100.0, []
        self.relay = r.Relay(lambda data, to: self.sent.append((data, to)), lambda: self.now)

    def ask(self, address, player, room=b'CODE', who=1, cookie=None):
        self.sent.clear()
        cookie = self.relay.cookie(address) if cookie is None else cookie
        self.relay.packet(head(r.REGISTER, player, room) + struct.pack('<QQ', cookie, who), address)
        if not self.sent:
            return None
        (data, to), = self.sent
        self.assertEqual(to, address)
        self.assertEqual(data[:24], head(r.RELAY, 2, room))
        self.sent.clear()
        return struct.unpack_from('<QI', data, 24)[1]


class Places(Relayed):
    def test_play(self):
        self.assertEqual(self.ask(A, 0), r.READY)
        self.assertEqual(self.ask(B, 1), r.READY)
        for player, src, dst in ((0, A, B), (1, B, A)):
            packet = head(4, player, b'CODE') + b'input'
            self.relay.packet(packet, src)
            self.assertEqual(self.sent.pop(), (packet, dst))

    def test_cookie(self):
        self.assertEqual(self.ask(A, 0, cookie=0), r.CHECK)
        self.assertEqual(self.ask(A, 0, cookie=self.relay.cookie(B)), r.CHECK)
        self.assertFalse(self.relay.rooms)

    def test_answer_is_no_longer(self):
        question = head(r.REGISTER, 0, b'CODE') + bytes(16)
        self.relay.packet(question, A)
        self.assertLessEqual(len(self.sent[0][0]), len(question))

    def test_no_room_and_guessing(self):
        got = [self.ask(B, 1, b'GUESS%d' % i) for i in range(r.TRIES + 5)]
        self.assertEqual(got, [r.NO_ROOM] * r.TRIES + [r.BUSY] * 5)
        self.ask(A, 0)
        self.assertEqual(self.ask(B, 1), r.READY)      # a code that is hosted still works

    def test_third_player(self):
        self.ask(A, 0), self.ask(B, 1, who=5)
        self.assertEqual(self.ask(C, 1, who=6), r.FULL)
        self.assertEqual(self.ask(C, 0, who=6), r.FULL)
        self.relay.packet(head(4, 1, b'CODE') + b'x', C)
        self.assertFalse(self.sent)

    def test_new_port(self):
        self.ask(A, 0), self.ask(B, 1, who=5)
        new = (B[0], 2001)
        self.assertEqual(self.ask(new, 1, who=5), r.READY)
        self.relay.packet(head(4, 0, b'CODE') + b'x', A)
        self.assertEqual(self.sent.pop()[1], new)
        self.assertEqual(len(self.relay.places), 2)
        self.assertEqual(self.relay.held[B[0]], 1)

    def test_new_port_alone_in_room(self):
        self.ask(A, 0)
        self.assertEqual(self.ask((A[0], 1001), 0), r.READY)
        self.assertEqual(list(self.relay.places), [(A[0], 1001)])

    def test_next_game(self):
        self.ask(A, 0, b'ONE')
        self.assertEqual(self.ask(A, 0, b'TWO'), r.READY)
        self.assertEqual([n.strip(b'\0') for n in self.relay.rooms], [b'TWO'])

    def test_idle_and_bye(self):
        self.ask(A, 0), self.ask(B, 1)
        for _ in range(3):
            self.relay.packet(head(r.BYE, 0, b'CODE'), A)
        self.assertEqual(len(self.sent), 3)
        self.now += 6
        self.relay.sweep(self.now)
        self.assertEqual(list(self.relay.places), [B])
        self.now += r.IDLE + 1
        self.relay.sweep(self.now)
        self.assertFalse(self.relay.rooms or self.relay.places or self.relay.held)

    def test_places_of_one_address(self):
        got = [self.ask((A[0], 5000 + i), 0, b'R%d' % i) for i in range(r.PLACES_OF_ADDRESS + 1)]
        self.assertEqual(got[-2:], [r.READY, r.BUSY])

    def test_rate(self):
        self.ask(A, 0), self.ask(B, 1)
        for _ in range(10000):
            self.relay.packet(head(4, 0, b'CODE') + b'x', A)
        self.assertEqual(len(self.sent), r.PACKETS[1])

    def test_rubbish(self):
        for data in (b'', b'ALPH', bytes(24), b'ALPH' + bytes(1300), head(4, 2, b'CODE'), head(4, 0, b'CODE'), head(0, 0, b'CODE'),
                     head(0, 0, b'') + bytes(16)):
            self.relay.packet(data, A)
        self.assertFalse(self.sent or self.relay.rooms)


class Games(Relayed):
    def host(self, address, room, name=b'Alph', wants=1, who=1):
        self.relay.packet(head(r.REGISTER, 0, room) + struct.pack('<QQ', self.relay.cookie(address), who) +
                          r.NOTICE.pack(b'0.4.0', wants, name), address)
        self.sent.clear()

    def list(self, address=C, at=0, cookie=None):
        self.now += 2
        self.sent.clear()
        cookie = self.relay.cookie(address) if cookie is None else cookie
        self.relay.packet(head(r.LIST, 0, b'') + struct.pack('<QQI', cookie, 0, at), address)
        (data, to), = self.sent
        self.sent.clear()
        self.assertEqual((to, data[5]), (address, r.LISTED))
        self.assertLessEqual(len(data), r.LARGEST)
        if struct.unpack_from('<QI', data, 24)[1] == r.CHECK:
            self.assertEqual(len(data), 36)
            return None
        total, n = r.GAMES.unpack_from(data, 36)
        games = [r.GAME.unpack_from(data, 40 + i * r.GAME.size) for i in range(n)]
        self.assertEqual(len(data), 40 + n * r.GAME.size)
        return total, [(g[0].strip(b'\0'), g[3].strip(b'\0'), g[2]) for g in games]

    def test_list(self):
        self.ask(A, 0, b'SECRET')
        self.host(B, b'OPEN')
        self.assertIsNone(self.list(cookie=5))
        self.assertEqual(self.list(), (1, [(b'OPEN', b'Alph', 1)]))
        self.ask(C, 1, b'OPEN')
        self.assertEqual(self.list(), (0, []))

    def test_host_leaves(self):
        self.host(B, b'OPEN')
        self.relay.packet(head(r.BYE, 0, b'OPEN'), B)
        self.assertEqual(self.list(), (0, []))
        self.now += 5
        self.list()
        self.assertFalse(self.relay.rooms)

    def test_host_silent(self):
        self.host(B, b'OPEN')
        self.assertEqual(self.list()[0], 1)
        self.now += r.HERE
        self.assertEqual(self.list()[0], 0)

    def test_names(self):
        self.host(A, b'ONE', b'<b>\x1b\xffAl  ph', 9)
        self.assertEqual(self.list(), (1, [(b'ONE', b'bAl ph', 0)]))
        self.host(A, b'ONE', b'\x01\x02')
        self.assertEqual(self.list(), (0, []))

    def test_pages(self):
        for i in range(30):
            self.now += .01
            self.host(('198.51.100.%d' % i, 1), b'R%d' % i)
        total, first = self.list()
        self.assertEqual((total, len(first), first[0][0]), (30, r.IN_PAGE, b'R29'))
        self.assertEqual(len(self.list(at=24)[1]), 6)
        self.assertEqual(self.list(at=4_000_000_000)[1], [])


if __name__ == '__main__':
    unittest.main()
