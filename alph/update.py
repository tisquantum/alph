"""Looks for a newer release on GitHub, and gets it.

    python -m alph --check-update     prints "update <this version> <the newer one>" if there is one, and nothing if not or if
                                      nobody answers
    python -m alph --fetch-update     downloads it, with progress lines as prepare.py's

What was downloaded has to have the SHA-256 that GitHub gives for it. On Windows it is then unpacked to update/new next to
Alph.exe, which puts it in place (alph/launcher.c): a program cannot replace itself while it runs. An AppImage can, and is
replaced here. The data folder is never touched, and the next start builds what has changed.

RecompLauncher updates what it has installed itself, so nothing is looked for under it, nor with update_check = 0 in alph.ini.
"""
import hashlib
import json
import os
import re
import shutil
import ssl
import sys
import urllib.request
import zipfile
from pathlib import Path

from . import APP, LINUX, RELEASE, Folders

LATEST = 'https://api.github.com/repos/tisquantum/alph/releases/latest'
FILES = 'https://github.com/tisquantum/alph/releases/download/'
NAME = 'Alph-v{}-Linux-x64.AppImage' if LINUX else 'Alph-v{}-Windows-x64.zip'
CERTIFICATES = ('/etc/ssl/certs/ca-certificates.crt', '/etc/pki/tls/certs/ca-bundle.crt', '/etc/ssl/ca-bundle.pem', '/etc/ssl/cert.pem')
ROOM = 2 << 30


class Failed(Exception):
    pass


def version(s):
    m = re.fullmatch(r'v?(\d+)\.(\d+)\.(\d+)', s.strip())
    return tuple(map(int, m.groups())) if m else None


def own_version():
    return (APP / 'VERSION').read_text(encoding='utf-8').strip()


def program():
    """What an update replaces: the folder of Alph.exe, or the AppImage; None if there is no such thing here."""
    if not LINUX:
        return APP.parent
    image = Path(os.environ.get('APPIMAGE') or '')
    return image if image.is_file() and os.access(image.parent, os.W_OK) else None


def wanted(data):
    if not RELEASE or os.environ.get('RECOMPLAUNCHER_DATA') or not program():
        return False
    ini = Folders(data).game / 'alph.ini'
    text = ini.read_text(encoding='utf-8', errors='replace') if ini.is_file() else ''
    said = re.findall(r'(?mi)^\s*update_check\s*=\s*(\S*)', text)
    return not said or said[-1] != '0'


def get(url, seconds):
    context = ssl.create_default_context()
    if LINUX and not context.cert_store_stats()['x509_ca']:  # this Python looks for them where the system it was built on has them
        for f in CERTIFICATES:
            if os.path.isfile(f):
                context.load_verify_locations(f)
                break
    return urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'Alph'}), timeout=seconds, context=context)


def newer(seconds):
    """(version, address, SHA-256, size) of a release above this one, or None."""
    with get(LATEST, seconds) as r:
        release = json.loads(r.read(4 << 20))
    there = version(release['tag_name'])
    if not there or there <= version(own_version()):
        return None
    name = '.'.join(map(str, there))
    for a in release['assets']:
        digest = a.get('digest') or ''
        if a['name'] == NAME.format(name) and a['browser_download_url'].startswith(FILES) and re.fullmatch('sha256:[0-9a-f]{64}', digest):
            return name, a['browser_download_url'], digest[7:], a['size']
    return None


def check(data):
    try:
        if wanted(data) and (found := newer(3)):
            print('update', own_version(), found[0], flush=True)
    except Exception as e:                                  # no network, no answer, or not one of this form: another time
        print(f'no update found: {e}', file=sys.stderr)
    return 0


def progress(share, text):
    print(f'progress {share:.3f} {text}', flush=True)


def download(url, sha256, size, to):
    h, n = hashlib.sha256(), 0
    with get(url, 30) as r, to.open('wb') as f:
        while part := r.read(1 << 20):
            f.write(part)
            h.update(part)
            n += len(part)
            progress(n / size * .8, f'Downloading: {n / 1e6:.0f} of {size / 1e6:.0f} MB')
    if h.hexdigest() != sha256:
        raise Failed('What was downloaded is not what was released. Nothing was changed.')


def unpack(package, to, name):
    """The zip's one folder becomes `to`."""
    part = to.with_name('part')
    with zipfile.ZipFile(package) as z:
        members = z.infolist()
        for i, m in enumerate(members):
            z.extract(m, part)
            if i % 500 == 0:
                progress(.8 + i / len(members) * .19, 'Unpacking')
    inside = part / f'Alph-v{name}-Windows-x64'
    if (inside / 'app' / 'VERSION').read_text(encoding='utf-8').strip() != name or not (inside / 'Alph.exe').is_file() \
            or not (inside / 'app' / 'python' / 'python.exe').is_file():
        raise Failed('The new version is not complete. Nothing was changed.')
    inside.rename(to)
    part.rmdir()


def fetch():
    try:
        found, place = newer(20), program()
        if not found or not place:
            raise Failed('The new version is no longer there.')
        name, url, sha256, size = found
        if shutil.disk_usage(place if place.is_dir() else place.parent).free < ROOM:
            raise Failed('The new version needs 2 GB of free space.')
        if LINUX:
            new = place.with_name(f'.{place.name}.new')
            try:
                download(url, sha256, size, new)
                new.chmod(place.stat().st_mode | 0o111)
                new.replace(place)
            finally:
                new.unlink(missing_ok=True)
        else:
            folder = place / 'update'
            shutil.rmtree(folder, ignore_errors=True)
            folder.mkdir(exist_ok=True)
            package = folder / 'new.zip'
            download(url, sha256, size, package)
            unpack(package, folder / 'new', name)
            package.unlink()
        progress(1, 'Done')
        return 0
    except Failed as e:
        print(e, flush=True)
    except Exception as e:
        print('The new version could not be put on this PC. Nothing was changed.', e, sep='\n', flush=True)
    return 1


def clean():
    """What the last update has left: Alph.exe, now ended, had moved the version before to update/old."""
    folder = APP.parent / 'update'
    if RELEASE and not LINUX and (folder / 'old').is_dir():
        shutil.rmtree(folder, ignore_errors=True)
