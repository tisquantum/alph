"""tools/extract_alph.py on small made-up copies of the game: .nup packages and folders, good and wrong ones.

Usage: extract.py
"""
import hashlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import extract_alph as x  # noqa: E402

NONE = 0xffffffff
CODE, FILES = {'main': b'code of the update'}, {'a/one.szs': b'1' * 100, 'two.bin': b'new', 'empty': b''}
OLD = {'exefs/main': b'code of the game', 'romfs/a/one.szs': b'1' * 100, 'romfs/two.bin': b'old'}
NEW = {f'exefs/{k}': v for k, v in CODE.items()} | {f'romfs/{k}': v for k, v in FILES.items()}


def nup(packages):
    """A .nup of (title, version, kind, {path: data}), every file stored as it is."""
    dirs, files, blob, pool = [], [], b'', b''

    def name(s):
        nonlocal pool
        pool += s.encode()
        return len(pool) - len(s.encode()), len(s.encode())

    def add(label, tree):                                 # returns ('d', index); children are node ids filled in below
        index = len(dirs)
        dirs.append([name(label), []])
        for key in sorted({p.split('/')[0] for p in tree}):
            if key in tree:
                data, start = tree[key], len(blob)
                store(data)
                files.append((name(key), len(data), start, hashlib.sha256(data).digest()))
                dirs[index][1].append(('f', len(files) - 1))
            else:
                dirs[index][1].append(('d', add(key, {p[len(key) + 1:]: d for p, d in tree.items() if p.startswith(key + '/')})))
        return index

    def store(data):
        nonlocal blob
        blob += data + bytes(-len(data) % 16)
    records = []
    for title, version, kind, tree in packages:
        root = add('', tree)
        inside = {pool[dirs[i][0][0]:sum(dirs[i][0])].decode(): i for t, i in dirs[root][1] if t == 'd'}
        records.append((title, root, inside.get('exefs', NONE), inside.get('romfs', NONE), version, kind))
    slots, rows = [], []
    for label, children in dirs:
        rows.append(struct.pack('<IIIIQ', *label, len(slots), len(children), 0))
        slots += [i if t == 'd' else len(dirs) + i for t, i in children]
    pool_at = 0x30 + 0x40 * len(records) + 0x18 * len(dirs) + 0x50 * len(files) + 4 * len(slots)
    toc_size = pool_at + len(pool)
    blob_at = (0x80 + toc_size + 15) & ~15
    toc = struct.pack('<4sIQQQQQ', b'TOC\1', len(records), len(dirs), len(files), pool_at, len(pool), 0)
    toc += b''.join(struct.pack('<QIIIIBB', *r, 0) + bytes(0x40 - 26) for r in records) + b''.join(rows)
    toc += b''.join(struct.pack('<IIQQQ32sB', *n, size, blob_at + start if size else 0, size, sha, 0) + bytes(15) for n, size, start, sha in files)
    toc += struct.pack(f'<{len(slots)}I', *slots) + pool
    head = struct.pack('<4sHHQQ32sQQII', b'NUP\1', 0x80, 1, 0x80, toc_size, hashlib.sha256(toc).digest(), blob_at,
                       blob_at + len(blob), len(records), 0)
    return (head.ljust(0x80, b'\0') + toc).ljust(blob_at, b'\0') + blob


class Extract(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir, self.out = Path(tmp.name), Path(tmp.name) / 'out' / 'dump'
        good = self.folder('good', NEW)
        files, size, digest = x.listing(good / 'romfs')
        known = dict(x.KNOWN, exefs={'main': hashlib.sha256(CODE['main']).hexdigest()},
                     romfs={'files': files, 'bytes': size, 'listing': digest})
        self.addCleanup(setattr, x, 'KNOWN', x.KNOWN)
        x.KNOWN = known
        self.version = known['version']

    def folder(self, name, tree):
        for path, data in tree.items():
            (self.dir / name / path).parent.mkdir(parents=True, exist_ok=True)
            (self.dir / name / path).write_bytes(data)
        return self.dir / name

    def take(self, source, *more):
        if isinstance(source, bytes):
            (self.dir / 'game.nup').write_bytes(source)
            source = self.dir / 'game.nup'
        x.extract(source, *(more or (None, None)), self.out, None)
        found = {p.relative_to(self.out).as_posix(): p.read_bytes() for p in self.out.rglob('*') if p.is_file()}
        self.assertEqual(found, NEW)

    def refused(self, source, input, words, *more):
        with self.assertRaises(x.WrongInput) as e:
            self.take(source, *more)
        self.assertEqual(e.exception.input, input)
        self.assertIn(words, str(e.exception))
        self.assertEqual([p.name for p in self.out.parent.iterdir()], [])      # nothing half done is left

    def test_update_lies_over_the_game(self):
        self.take(nup([(x.TITLE, 0, 0, OLD), (x.TITLE | 0x800, self.version, 1, NEW)]))

    def test_the_right_one_of_two_updates(self):
        later = NEW | {'exefs/main': b'code of a later update'}
        self.take(nup([(x.TITLE, 0, 0, OLD), (x.TITLE, self.version, 1, NEW), (x.TITLE, self.version + 65536, 1, later)]))

    def test_a_merged_dump_packed_as_the_game(self):
        self.take(nup([(x.TITLE, 0, 0, NEW)]))

    def test_folder(self):
        self.take(self.dir / 'good')

    def test_without_the_update(self):
        self.refused(nup([(x.TITLE, 0, 0, OLD)]), 'game', 'another version')

    def test_another_game(self):
        self.refused(nup([(0x0100F2C0115B6000, 0, 0, NEW)]), 'game', 'another game')

    def test_damaged(self):
        data = nup([(x.TITLE, 0, 0, NEW)])
        at = data.index(b'1' * 100)
        self.refused(data[:at] + b'2' + data[at + 1:], 'game', 'damaged')
        self.refused(data[:-16], 'game', 'damaged')

    def test_a_name_that_leaves_the_folder(self):
        self.refused(nup([(x.TITLE, 0, 0, NEW | {'romfs/..\\..\\evil': b'x'})]), 'game', 'impossible name')

    def test_changed_files(self):
        self.refused(self.folder('modded', NEW | {'romfs/two.bin': b'longer than it was'}), 'game', 'changed')

    def test_no_keys(self):
        (self.dir / 'game.nsp').write_bytes(b'PFS0')
        self.refused(self.dir / 'game.nsp', 'keys', 'prod.keys')

    def test_an_earlier_result_stays_until_the_new_one_is_there(self):
        self.take(self.dir / 'good')
        with self.assertRaises(x.WrongInput):
            x.extract(self.folder('modded', {'exefs/main': b'?', 'romfs/a': b''}), None, None, self.out, None)
        self.assertTrue((self.out / 'romfs' / 'two.bin').is_file())


if __name__ == '__main__':
    unittest.main()
