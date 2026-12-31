"""alph/update.py against made-up releases: what counts as newer, and that only an unbroken download is unpacked.

Usage: update.py
"""
import contextlib
import hashlib
import io
import json
import os
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from alph import update as u  # noqa: E402


def package(version, inside=None, more=()):
    b = io.BytesIO()
    top = f'Alph-v{version}-Windows-x64/'
    with zipfile.ZipFile(b, 'w') as z:
        for name, text in (('Alph.exe', 'new'), ('app/VERSION', inside or version), ('app/python/python.exe', 'python'), *more):
            z.writestr(top + name, text)
    return b.getvalue()


class Update(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.app = self.root / 'app'
        self.app.mkdir()
        (self.app / 'VERSION').write_text('1.2.3\n')
        self.served = {}
        environ = {k: v for k, v in os.environ.items() if k != 'RECOMPLAUNCHER_DATA'}
        for p in (mock.patch.multiple(u, APP=self.app, RELEASE=True, LINUX=False, NAME='Alph-v{}-Windows-x64.zip', get=self.get),
                  mock.patch.dict(os.environ, environ, clear=True)):
            p.start()
            self.addCleanup(p.stop)

    def get(self, url, seconds):
        return io.BytesIO(self.served[url])

    def release(self, tag, data=b'', **change):
        name = f'Alph-{tag}-Windows-x64.zip'
        asset = {'name': name, 'browser_download_url': u.FILES + f'{tag}/{name}', 'size': len(data) or 1,
                 'digest': 'sha256:' + hashlib.sha256(data).hexdigest()} | change
        self.served = {u.LATEST: json.dumps({'tag_name': tag, 'assets': [asset]}).encode(), asset['browser_download_url']: data}

    def said(self, what):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            code = what()
        return code, out.getvalue()

    def test_what_is_newer(self):
        for tag, there in (('v1.2.4', True), ('v1.10.0', True), ('v2.0.0', True), ('v1.2.3', False), ('v1.2.2', False), ('v0.9.9', False),
                           ('nightly', False)):
            self.release(tag)
            self.assertEqual(self.said(lambda: u.check(self.root)), (0, f'update 1.2.3 {tag[1:]}\n' if there else ''), tag)

    def test_only_from_the_project_and_with_a_checksum(self):
        for change in ({'browser_download_url': 'https://example.com/x.zip'}, {'digest': None}, {'digest': 'sha256:12'}, {'name': 'other.zip'}):
            self.release('v2.0.0', **change)
            self.assertEqual(self.said(lambda: u.check(self.root)), (0, ''), change)

    def test_nobody_answers(self):
        self.assertEqual(self.said(lambda: u.check(self.root)), (0, ''))

    def test_turned_off(self):
        self.release('v2.0.0')
        (self.root / 'alph').mkdir()
        ini = self.root / 'alph' / 'alph.ini'
        for text, on in (('#update_check = 0\n', True), ('update_check = 0\n', False), ('update_check = 1\n', True)):
            ini.write_text(text)
            self.assertEqual(bool(self.said(lambda: u.check(self.root))[1]), on, text)
        with mock.patch.dict(os.environ, RECOMPLAUNCHER_DATA=str(self.root)):
            self.assertEqual(self.said(lambda: u.check(self.root))[1], '')

    def test_fetch(self):
        self.release('v2.0.0', package('2.0.0'))
        self.assertEqual(self.said(u.fetch)[0], 0)
        self.assertEqual((self.root / 'update' / 'new' / 'Alph.exe').read_text(), 'new')
        self.assertFalse((self.root / 'update' / 'new.zip').exists())

    def test_a_wrong_download_is_not_unpacked(self):
        good = package('2.0.0')
        for data, digest in ((good[:-1], good), (package('2.0.0', '1.9.9'),) * 2):
            self.release('v2.0.0', data, digest='sha256:' + hashlib.sha256(digest).hexdigest())
            code, out = self.said(u.fetch)
            self.assertEqual(code, 1)
            self.assertIn('Nothing was changed', out)
            self.assertFalse((self.root / 'update' / 'new').exists())

    def test_nothing_leaves_the_folder(self):
        self.release('v2.0.0', package('2.0.0', more=(('../../../out.txt', 'x'),)))
        self.said(u.fetch)
        self.assertFalse((self.root / 'out.txt').exists() or (self.root.parent / 'out.txt').exists())


if __name__ == '__main__':
    unittest.main()
