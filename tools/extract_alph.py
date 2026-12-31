"""Take Pikmin 3 Deluxe with its update out of the player's own copy: OUT/exefs and OUT/romfs, checked.

The copy is one of
  a .nup package, which holds the game and the update without encryption;
  an .nsp, .xci, .nsz or .xcz of the game, and one of the update unless the first holds both, with the console's
  prod.keys;
  a folder with exefs and romfs, already merged with the update.

    python tools\\extract_alph.py --game=FILE|DIR [--update=FILE] [--keys=prod.keys] --out=DIR [--hactool=EXE]

tools/data/alph.json says what comes out of a good copy: hashes of the code, and the number, size and names of the files
of the RomFS. A folder is linked where the drive allows it, else copied. Key values are read from the player's file by
this program and by hactool, and never printed.
"""
import argparse
import hashlib
import json
import mmap
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tools' / 'vendor' / 'macnativegames')]
KNOWN = json.loads((ROOT / 'tools' / 'data' / 'alph.json').read_text(encoding='utf-8'))
TITLE = int(KNOWN['title_id'], 16)
CONTAINERS = ('.nsp', '.xci', '.nsz', '.xcz')
BKTR = 4                                        # encryption type of a section that is a patch to the base game's
HACTOOL_FAILED = re.compile(r'\(FAIL\)|\(INVALID\)|Failed to|Error:')
UNSIGNED = re.compile(r'\s*(?:Fixed-Key Signature|NPDM Signature|Signature) \(FAIL\)')   # needs Nintendo's public keys


class WrongInput(Exception):
    """A file of the player that cannot be used. input: game, update or keys; the text is for the player."""

    def __init__(self, input, text):
        self.input = input
        super().__init__(text)


# ---- the .nup package (its SPEC.md, https://github.com/a55uka/nup): plain files, each one zstd frame or stored as it is
class Nup:
    def __init__(self, path):
        with path.open('rb') as f:
            self.data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        head = self.data[:0x80]
        if len(head) < 0x80 or head[:4] != b'NUP\1':
            raise WrongInput('game', 'This is not a .nup package of the format this version reads.')
        toc_at, size, digest, _, total = struct.unpack_from('<QQ32sQQ', head, 8)
        toc = self.data[toc_at:toc_at + size]
        if total != len(self.data) or hashlib.sha256(toc).digest() != digest:
            raise WrongInput('game', 'This .nup package is damaged or was not copied completely.')
        _, packages, dirs, files, pool, pool_size = struct.unpack_from('<IIQQQQ', toc, 0)
        at, names = 0x30, toc[pool:pool + pool_size]
        self.packages = [struct.unpack_from('<QIIIIBB', toc, at + 0x40 * i) for i in range(packages)]
        at += 0x40 * packages
        self.dirs = []
        for i in range(dirs):
            off, length, first, count = struct.unpack_from('<IIII', toc, at + 0x18 * i)
            self.dirs.append((names[off:off + length].decode(), first, count))
        at += 0x18 * dirs
        self.files = []
        for i in range(files):
            off, length, size, start, stored, sha, codec = struct.unpack_from('<IIQQQ32sB', toc, at + 0x50 * i)
            self.files.append((names[off:off + length].decode(), size, start, stored, sha, codec))
        at += 0x50 * files
        self.children = struct.unpack_from(f'<{(pool - at) // 4}I', toc, at)

    def tree(self, node, prefix=''):
        """{path: file index} below a directory. A name that would leave it is refused."""
        found = {}
        _, first, count = self.dirs[node]
        for child in self.children[first:first + count]:
            is_dir = child < len(self.dirs)
            name = self.dirs[child][0] if is_dir else self.files[child - len(self.dirs)][0]
            if name in ('', '.', '..') or re.search(r'[/\\:\0]', name):
                raise WrongInput('game', 'This .nup package is damaged: a file in it has an impossible name.')
            if is_dir:
                found.update(self.tree(child, f'{prefix}{name}/'))
            else:
                found[prefix + name] = child - len(self.dirs)
        return found

    def write(self, index, path):
        _, size, start, stored, sha, codec = self.files[index]
        data = self.data[start:start + stored]
        if codec == 1:
            from compression import zstd            # Python 3.14
            try:
                data = zstd.decompress(data)
            except zstd.ZstdError:
                data = b''
        elif codec:
            raise WrongInput('game', 'This .nup package is packed in a way this version does not read.')
        if len(data) != size or hashlib.sha256(data).digest() != sha:
            raise WrongInput('game', 'This .nup package is damaged or was not copied completely.')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return size


def from_nup(source, out, progress):
    nup = Nup(source)
    none = 0xffffffff
    base = [p for p in nup.packages if p[5] == 0 and p[0] == TITLE]
    updates = [p for p in nup.packages if p[5] == 1 and p[0] in (TITLE, TITLE | 0x800)]
    updates.sort(key=lambda p: (p[4] == KNOWN['version'], p[4]))
    if not base and not updates:
        raise WrongInput('game', f'This package holds another game, not {KNOWN["name"]}.')
    files = {}                                  # the update's tree lies over the base game's
    for p in base[:1] + updates[-1:]:            # without an update: perhaps a dump merged with it, which the check tells
        for name, node in (('exefs', p[2]), ('romfs', p[3])):
            if node != none:
                files.update({f'{name}/{k}': v for k, v in nup.tree(node).items()})
    total, done = sum(nup.files[i][1] for i in files.values()) or 1, 0
    for name, index in files.items():
        done += nup.write(index, out / name)
        progress(done / total, 'Unpacking the game')


# ---- a folder
def from_folder(source, out, progress):
    if not (source / 'exefs' / 'main').is_file() or not (source / 'romfs').is_dir():
        raise WrongInput('game', 'This folder has no exefs and romfs in it.')
    files = [p for part in ('exefs', 'romfs') for p in (source / part).rglob('*') if p.is_file()]
    links = True
    for i, p in enumerate(files):
        target = out / p.relative_to(source)
        target.parent.mkdir(parents=True, exist_ok=True)
        if links:
            try:
                os.link(p, target)
            except OSError:                     # another drive, or one without links
                links = False
        if not links:
            shutil.copyfile(p, target)
        progress((i + 1) / len(files), 'Copying the game')


# ---- .nsp, .xci and their compressed forms
def program_ncas(path, keys, input):
    """(tickets, [(record, is a patch)]) of the game's programs in a container."""
    from extract_exefs import common_tickets, container_entries, nca_inventory
    try:
        with path.open('rb') as f:
            _, entries = container_entries(f, path.stat().st_size)
            tickets, records = common_tickets(f, entries), nca_inventory(f, entries, keys)
    except (ValueError, struct.error) as e:
        if 'header_key' in str(e) or 'check prod.keys' in str(e):
            raise WrongInput('keys', 'These keys do not open the game file. Choose the prod.keys of your own console.') from None
        raise WrongInput(input, f'This file could not be read ({e}). It may be damaged or not copied completely.') from None
    if not any(int(r['title_id'], 16) & ~0x800 == TITLE for r, _ in records):
        raise WrongInput(input, f'This file holds another game, not {KNOWN["name"]}.')
    return tickets, [(path, r, any(h[0x400 + 512 * i + 4] == BKTR for i in range(4))) for r, h in records
                     if r['content_type'] == 0 and int(r['title_id'], 16) & ~0x800 == TITLE]


def copy_nca(source, record, target, progress):
    left = size = record['size']
    with source.open('rb') as src, target.open('wb') as dst:
        src.seek(record['nca_offset'])
        while left:
            data = src.read(min(left, 8 << 20))
            if not data:
                raise WrongInput('game', 'The game file ends early: it was not copied completely.')
            dst.write(data)
            left -= len(data)
            progress(1 - left / size)


def from_containers(game, update, keys_path, hactool, out, temp, progress):
    from extract_exefs import load_keys
    from extract_update_romfs import hactool_prod_keys
    if not keys_path:
        raise WrongInput('keys', 'An .nsp or .xci needs the prod.keys of your own console.')
    try:
        keys = load_keys(keys_path)
        hactool_prod_keys(keys_path, temp / 'prod.keys')
    except (ValueError, OSError):
        raise WrongInput('keys', 'This is not a keys file that can be read. Choose the prod.keys of your own console.') from None
    tickets, programs = {}, []
    for name, path in (('game', game), ('update', update)):
        if not path:
            continue
        if path.suffix.lower() in ('.nsz', '.xcz'):
            import ncz
            plain = temp / f'{name}.nsp'
            try:
                ncz.unpack(path, plain, lambda done, total: progress(.3 * done / (total or 1), 'Decompressing the game file'))
            except ValueError as e:
                raise WrongInput(name, f'This file could not be decompressed ({e}).') from None
            path = plain
        more, found = program_ncas(path, keys, name)
        tickets.update(more)
        programs += found
    base = [p for p in programs if not p[2]]
    patch = [p for p in programs if p[2]]
    if not base:
        raise WrongInput('game', 'This file is only the update. Choose the game here.')
    if not patch:
        raise WrongInput('update', f'The update is missing. Choose the file of update {KNOWN["display_version"]}.')
    (temp / 'title.keys').write_text(''.join(f'{r.hex()} = {k.hex()}\n' for r, k in tickets.items()))
    copy_nca(*base[0][:2], temp / 'base.nca', lambda f: progress(.3 + .2 * f, 'Copying the game'))
    copy_nca(*patch[0][:2], temp / 'update.nca', lambda f: None)
    command = [str(hactool), '-x', '-y', '--disablekeywarns', '--suppresskeys', '-k', str(temp / 'prod.keys'),
               f'--basenca={temp / "base.nca"}', f'--exefsdir={out / "exefs"}', f'--romfsdir={out / "romfs"}',
               str(temp / 'update.nca')]
    log = temp / 'hactool.log'
    with log.open('wb') as f:
        run = subprocess.Popen(command, stdout=f, stderr=subprocess.STDOUT, env={**os.environ, 'MNG_TITLE_KEYS': str(temp / 'title.keys')})
        size, before = KNOWN['romfs']['bytes'], shutil.disk_usage(out).free
        while run.poll() is None:
            progress(.5 + .5 * min(max(before - shutil.disk_usage(out).free, 0) / size, 1), 'Unpacking the game')
            time.sleep(1)
    lines = [re.sub(r'[0-9A-Fa-f]{32,}', '<hex>', s) for s in log.read_text(encoding='utf-8', errors='replace').splitlines()
             if HACTOOL_FAILED.search(s) and not UNSIGNED.match(s)]
    if run.returncode or lines:
        print('\n'.join(lines[:5]))
        raise WrongInput('game', 'The game could not be unpacked: a file is damaged, or the keys are older than the update.')


# ---- the check
def listing(romfs):
    """(number of files, bytes, digest of the sorted names and sizes) of a RomFS folder."""
    rows, total = [], 0
    for folder, _, names in os.walk(romfs):
        for n in names:
            p = Path(folder) / n
            size = p.stat().st_size
            total += size
            rows.append(f'{p.relative_to(romfs).as_posix()} {size}\n')
    return len(rows), total, hashlib.sha256(''.join(sorted(rows)).encode()).hexdigest()


def problem(out):
    """What is wrong with OUT/exefs and OUT/romfs, or None."""
    for name, want in KNOWN['exefs'].items():
        p = out / 'exefs' / name
        if not p.is_file():
            return f'exefs/{name} is missing'
        if hashlib.sha256(p.read_bytes()).hexdigest() != want:
            return (f'The code is of another version. This needs {KNOWN["name"]} with update {KNOWN["display_version"]} '
                    f'({KNOWN["version"]}).')
    want = KNOWN['romfs']
    if listing(out / 'romfs') != (want['files'], want['bytes'], want['listing']):
        return "The game's files are not complete, or were changed (mods). Use an unchanged copy."


def extract(game, update, keys, out, hactool, progress=lambda share, text: None):
    """Fills OUT, which appears under its name only when it is complete and checked."""
    out.parent.mkdir(parents=True, exist_ok=True)
    part = out.with_name(out.name + '.part')
    shutil.rmtree(part, ignore_errors=True)
    part.mkdir()
    try:
        with tempfile.TemporaryDirectory(prefix='unpack-', dir=out.parent) as temp:
            if game.is_dir():
                from_folder(game, part, progress)
            elif not game.is_file():
                raise WrongInput('game', 'This file is not there any more. Choose it again.')
            elif game.suffix.lower() == '.nup':
                from_nup(game, part, progress)
            elif game.suffix.lower() in CONTAINERS:
                from_containers(game, update, keys, hactool, part, Path(temp), progress)
            else:
                raise WrongInput('game', 'Choose a .nup, .nsp, .xci, .nsz or .xcz, or a folder with exefs and romfs.')
        progress(1, 'Checking the game')
        wrong = problem(part)
        if wrong:
            raise WrongInput('game', wrong)
        shutil.rmtree(out, ignore_errors=True)
        part.rename(out)
    finally:
        shutil.rmtree(part, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--game', type=Path, required=True)
    ap.add_argument('--update', type=Path)
    ap.add_argument('--keys', type=Path)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--hactool', type=Path, default=ROOT / 'toolchain' / 'hactool' / ('hactool.exe' if os.name == 'nt' else 'hactool'))
    a = ap.parse_args()
    last = [None]

    def progress(share, text):
        if (int(share * 20), text) != last[0]:
            last[0] = int(share * 20), text
            print(f'{share:4.0%} {text}', flush=True)
    try:
        extract(a.game, a.update, a.keys, a.out, a.hactool, progress)
    except WrongInput as e:
        sys.exit(f'{e.input}: {e}')
    print(f'{a.out}: {KNOWN["name"]} {KNOWN["display_version"]}')


if __name__ == '__main__':
    main()
