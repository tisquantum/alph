"""The build: from the player's copy to a game that starts. Runs without a window and asks nothing.

Prints RecompLauncher's protocol, which the windows of alph/launcher.c and window.py read too:

    progress <0..1> <text>      the share done; stays at one number while it only checks
    wrong-input <id> <reason>   a file of the player that cannot be used: game, update or keys
    any other line              for the log; on a failure the last ones say why

Each step is skipped when its result is there and was made from the same sources, so a new release compiles what changed and
a second run ends at once with `progress 1 Already built`. A run that was cut off leaves no mark of a finished step.
"""
import ctypes
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time

from . import APP, EXE, LINUX, Folders

PYTHON = sys.executable
SHARES = {'dump': (.02, .30), 'code': (.30, .42), 'compile': (.42, .80), 'shaders': (.80, 1)}
TEXT = {'code': 'Translating the code', 'compile': 'Compiling the game', 'shaders': 'Preparing the shaders'}
GIB = 1 << 30
SPACE = 18 * GIB                                                 # a first build: twice the game while it is unpacked, and 4
CODE = ('recomp/a32', 'recomp/nso.py')
SHADERS = ('tools/alph_shaders.py', 'tools/prepare_shaders.py', 'tools/shader_census.py', 'tools/yaz0.c', 'bin/totk_xlate.id')
PROGRAM = ('runtime', 'tools/build_alph.py', 'tools/gen_nvn32.py', 'VERSION.toolchain')
PF_AVX2 = 40


class Failed(Exception):
    pass


def digest(names):
    """Of the files and folders of APP by these names, whatever their dates."""
    h = hashlib.sha256()
    for name in names:
        p = APP / name
        for f in [p] if p.is_file() else sorted(p.rglob('*')):
            if f.is_file() and '__pycache__' not in f.parts:
                h.update(f.relative_to(APP).as_posix().encode() + b'\0' + hashlib.sha256(f.read_bytes()).digest())
    return h.hexdigest()


def read(path):
    try:
        return json.loads(path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}


def write(path, value):
    part = path.with_name(path.name + '.part')
    part.write_text(json.dumps(value, indent=1), encoding='utf-8')
    part.replace(path)


def free_memory():
    if LINUX:
        with open('/proc/meminfo', encoding='ascii') as f:
            return next(int(line.split()[1]) * 1024 for line in f if line.startswith('MemAvailable'))

    class Status(ctypes.Structure):
        _fields_ = [('size', ctypes.c_uint32), ('load', ctypes.c_uint32)] + [(n, ctypes.c_uint64) for n in 'tfpqvwx']
    s = Status(size=ctypes.sizeof(Status))
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s))
    return s.f


def jobs():
    """Compilers at a time: one for each processor, of up to 1.5 GB each."""
    return max(1, min(os.cpu_count() or 1, int(free_memory() / (1.5 * GIB))))


def has_avx2():
    if LINUX:
        with open('/proc/cpuinfo', encoding='ascii', errors='replace') as f:
            return ' avx2 ' in f.read()
    return ctypes.windll.kernel32.IsProcessorFeaturePresent(PF_AVX2)


class Build:
    def __init__(self, folders):
        self.f, self.shown, self.lines = folders, None, []
        folders.logs.mkdir(parents=True, exist_ok=True)
        self.log = (folders.logs / 'build.log').open('w', encoding='utf-8', errors='replace')

    def say(self, line):
        print(line, flush=True)
        print(line, file=self.log, flush=True)

    def progress(self, share, text):
        now = f'progress {share:.3f} {text}'
        if now != self.shown:
            self.shown = now
            print(now, flush=True)

    def step(self, name, share, text=None):
        first, last = SHARES[name]
        self.progress(first + (last - first) * min(share, 1), text or TEXT[name])

    def run(self, name, command, share):
        """Runs a tool of the kit; share(line) turns a line of it into the share done, or None. Returns its exit code."""
        self.step(name, 0)
        self.log.write('+ ' + ' '.join(map(str, command)) + '\n')
        zig = self.f.cache / 'zig'
        env = {**os.environ, 'PYTHONUTF8': '1', 'PYTHONUNBUFFERED': '1', 'ZIG_GLOBAL_CACHE_DIR': str(zig),
               'ZIG_LOCAL_CACHE_DIR': str(zig)}
        p = subprocess.Popen(list(map(str, command)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=self.f.data,
                             encoding='utf-8', errors='replace')
        self.lines = []
        for line in p.stdout:
            print(line, end='', file=self.log)
            done = share(line)
            if done is not None:
                self.step(name, done)
            elif line.strip():
                self.lines = self.lines[-7:] + [line.rstrip()]
        self.log.flush()
        return p.wait()

    def must(self, name, command, share, sorry):
        if self.run(name, command, share):
            for line in self.lines:
                self.say(line)
            raise Failed(sorry)

    # ---- the steps
    def dump(self, game, update, keys):
        sys.path.insert(0, str(APP / 'tools'))
        import extract_alph
        mark = self.f.dump / 'dump.json'
        if read(mark).get('build_id') == extract_alph.KNOWN['build_id'] and (self.f.dump / 'romfs').is_dir():
            return
        if not game:
            raise extract_alph.WrongInput('game', 'Choose your copy of the game.')
        if shutil.disk_usage(self.f.data).free < SPACE:
            raise Failed(f'Setting the game up needs {SPACE // GIB} GB free on this drive. Free some space and try again.')
        hactool = APP / 'bin' / f'hactool{EXE}'
        if not hactool.is_file():
            hactool = APP / 'toolchain' / 'hactool' / f'hactool{EXE}'
        extract_alph.extract(game, update, keys, self.f.dump, hactool, lambda share, text: self.step('dump', share, text))
        write(mark, {'build_id': extract_alph.KNOWN['build_id'], 'version': extract_alph.KNOWN['display_version']})

    def code(self, want):
        out = self.f.cache / 'code'
        if read(out / 'made.json').get('from') == want:
            return
        (out / 'made.json').unlink(missing_ok=True)
        start = time.monotonic()
        self.must('code', [PYTHON, APP / 'recomp/a32/gen.py', '--exefs', self.f.dump / 'exefs', '--out', out, '--jobs', jobs()],
                  lambda line: min((time.monotonic() - start) / 60, .95), "The game's code could not be translated.")
        write(out / 'made.json', {'from': want})

    def compile(self):
        out, code = self.f.cache / 'build', self.f.cache / 'code'

        def share(line):
            m = re.match(r'compiled (\d+) of (\d+)', line)
            return int(m[1]) / int(m[2]) * .97 if m else None
        self.must('compile', [PYTHON, APP / 'tools/build_alph.py', '--gen', code, '--out', out, '--jobs', jobs(), '--progress'],
                  share, 'The game could not be compiled.')
        self.f.game.mkdir(parents=True, exist_ok=True)
        (self.f.game / 'code').mkdir(exist_ok=True)
        for p in [*code.glob('*.img'), code / 'symbols.txt']:          # what alph.exe loads at the start
            shutil.copyfile(p, self.f.game / 'code' / p.name)
        sdl = APP / 'bin' / 'libSDL3.so.0' if LINUX else out / 'SDL3.dll'
        for p in (*([sdl] if sdl.is_file() else []), *(self.translator() / n for n in (f'totk_xlate{EXE}', 'totk_xlate.id'))):
            shutil.copy(p, self.f.game / p.name)                       # with the right to run it
        part = self.f.game / 'alph.part'
        shutil.copy(out / f'alph{EXE}', part)
        part.replace(self.f.exe)
        shutil.rmtree(self.f.cache / 'zig', ignore_errors=True)        # the objects are kept, so its own cache is not needed

    @staticmethod
    def translator():
        return APP / 'bin' if (APP / 'bin' / f'totk_xlate{EXE}').is_file() else APP / 'build' / 'pikmin3'

    def shaders(self):
        """Not needed to play: without it the game stops for a moment whenever it meets a new shader."""
        def share(line):
            m = re.search(r'prepare: (\d+) of (\d+) pairs', line)
            return int(m[1]) / int(m[2]) if m and int(m[2]) else None
        if self.run('shaders', [PYTHON, APP / 'tools/alph_shaders.py', '--romfs', self.f.dump / 'romfs', '--exefs', self.f.dump / 'exefs',
                                '--out', self.f.game], share):
            for line in self.lines:
                self.say(line)
            self.say('The shaders could not be prepared ahead of play. The game prepares them as it meets them, with short stops.')

    def all(self, game, update, keys):
        self.progress(.01, 'Checking')
        if not has_avx2():
            raise Failed('This PC cannot run the game: its processor has no AVX2 (Intel Core of 2013, AMD Ryzen, or later).')
        want = {'code': digest(CODE), 'shaders': digest(SHADERS)}
        want['program'] = digest(PROGRAM) + want['code']
        have = read(self.f.built)
        dumped = read(self.f.dump / 'dump.json')
        if dumped and have == want and self.f.exe.is_file():
            self.progress(1, 'Already built')
            return
        self.dump(game, update, keys)
        if have.get('program') != want['program'] or not self.f.exe.is_file():
            self.f.built.unlink(missing_ok=True)
            self.code(want['code'])
            self.compile()
        if have.get('shaders') != want['shaders']:
            self.shaders()
        write(self.f.built, want)
        self.progress(1, 'Ready to play')


def main(data, game, update, keys):
    folders = Folders(data)
    folders.data.mkdir(parents=True, exist_ok=True)
    build = Build(folders)
    sys.path.insert(0, str(APP / 'tools'))
    from extract_alph import WrongInput
    try:
        build.all(game, update, keys)
    except WrongInput as e:
        build.say(f'wrong-input {e.input} {e}')
        return 1
    except Failed as e:
        build.say(str(e))
        return 1
    except PermissionError as e:
        build.say(f'{e.filename} is in use or may not be written. Close the game, and try again.')
        return 1
    except OSError as e:
        build.say(f'{e.strerror or e} ({e.filename or folders.data})')
        return 1
    return 0
