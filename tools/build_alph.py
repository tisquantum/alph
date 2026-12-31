"""Compile the C that recomp/a32/gen.py generated, with the 32-bit runtime and the graphics layer it shares with the
64-bit one, into build/pikmin3/alph.exe, or alph on Linux.

The Vulkan headers, the Vulkan Memory Allocator and SDL 3 are fetched into toolchain/ on first use. The program needs the
shader translator next to it. --xlate builds it there with the .NET 10 SDK alone, as a self-contained program;
tools/build_xlate.py makes the NativeAOT one, which starts faster but needs Visual Studio's build tools, and one found
in build/xlate is copied.

--target linux makes the Linux program on Windows too: clang from the wheel brings glibc's headers, and Vulkan and SDL are
linked by their names alone (stub()). There libSDL3.so.0 has to be next to the program or on the system.

The compiler is clang from the ziglang wheel in .venv, or --cc. An object is rebuilt when its source, a header of
runtime/a32 or the command line changed.

Usage: build_alph.py [--gen generated/pikmin3] [--out build/pikmin3] [--jobs N] [--cc CLANG] [--xlate]
                     [--target windows|linux]
"""
import argparse
import ctypes
import hashlib
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'runtime' / 'a32'
COMMON = RUNTIME.parent
# Of the 64-bit runtime: everything NVN and Vulkan except frame generation and the probes, and what they stand on.
SHARED = sorted(f for pattern in ('nvn_*.c', 'gfx_*.c', 'vk_*.c', 'tex_*.c') for f in COMMON.glob(pattern)
                if not f.stem.endswith(('_probe', '_sdl', '_win')))
SHARED += [COMMON / f for f in ('audio_cat.c', 'audio_effects.c', 'audio_mixer.c', 'audio_reverb.c', 'audren.c', 'cfg.c',
                                'cursor_art.c', 'input.c', 'input_map.c', 'ipc.c', 'motion_fusion.c',
                                'oom.c', 'platform/common.c', 'rdoc.c', 'sdl_init.c', 'sha256.c',
                                'vk_vma.cpp', 'write_png.c')]
SYSTEM = {'windows': [COMMON / f for f in ('gfx_window_win.c', 'input_win.c', 'platform/win32.c')],
          'linux': [COMMON / f for f in ('gfx_window_sdl.c', 'input_sdl.c', 'platform/linux.c')]}
TOOLCHAIN = ROOT / 'toolchain'
SDL3 = ('https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-devel-3.4.20-mingw.tar.gz',
        'd2d3bf3fb97a90b22e908a306d7362631ef1bab229d988fe6669595dc29cd9ed')
HOST = 'windows' if os.name == 'nt' else 'linux'
VULKAN_HEADERS = ('https://github.com/KhronosGroup/Vulkan-Headers.git', 'v1.4.372')
LIBS = ['-lbcrypt', '-ldwmapi', '-lgdi32', '-limm32', '-lole32', '-lpsapi', '-lshell32', '-luser32', '-luuid', '-lwinmm', '-lws2_32']
CFLAGS = ['-O2', '-g0', '-std=gnu11', '-ffp-contract=off', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all',
          '-fno-asynchronous-unwind-tables', '-Wno-unused-label', '-Wno-unused-variable']

LINUX = 'x86_64-linux-gnu.2.31'                       # the oldest glibc it runs on: Debian 11, Ubuntu 20.10, SteamOS 3
LINUX_LIBS = ['-lm', '-lpthread', '-ldl', '-Wl,-rpath,$ORIGIN', '-Wl,-z,noexecstack']

TRIES = 4                                             # of a compiler that stands still

CXX = {'cc': 'c++', '-std=gnu11': '-std=c++20'}        # the C command line turned into the C++ one


def vulkan_headers():
    path = TOOLCHAIN / 'vulkan-headers'
    if not (path / 'include' / 'vulkan' / 'vulkan.h').is_file():
        url, tag = VULKAN_HEADERS
        print(f'fetching {url} {tag} into {path}')
        subprocess.run(['git', '-c', 'advice.detachedHead=false', 'clone', '-q', '--depth', '1', '-b', tag, url, str(path)],
                       check=True)
    return path / 'include'


def sdl3():
    """The upstream SDL release for MinGW: its headers, import library and DLL."""
    url, digest = SDL3
    name = url.split('/')[-1]
    path = TOOLCHAIN / 'sdl3' / name.removesuffix('-mingw.tar.gz').replace('-devel', '') / 'x86_64-w64-mingw32'
    if not (path / 'include' / 'SDL3' / 'SDL.h').is_file():
        print(f'fetching {url} into {TOOLCHAIN / "sdl3"}')
        with urllib.request.urlopen(url) as r:
            data = r.read()
        if hashlib.sha256(data).hexdigest() != digest:
            sys.exit(f'{url}: not the pinned file')
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            t.extractall(TOOLCHAIN / 'sdl3', filter='data')
    return path


def vma():
    """The folder of vk_mem_alloc.h, fetched there by tools/build_game.py on first use."""
    if not (TOOLCHAIN / 'vma' / 'vk_mem_alloc.h').is_file():
        from build_game import vma_include
        return vma_include()
    return TOOLCHAIN / 'vma'


def vulkan_library(cc, out):
    """An import library for the vulkan-1.dll of this machine, made from the names it exports."""
    lib = out / 'libvulkan-1.a'
    if not lib.exists():
        dll = (Path(os.environ['SystemRoot']) / 'System32' / 'vulkan-1.dll').read_bytes()
        pe = struct.unpack_from('<I', dll, 60)[0]
        sections, optional = struct.unpack_from('<H', dll, pe + 6)[0], struct.unpack_from('<H', dll, pe + 20)[0]
        table = [struct.unpack_from('<IIII', dll, pe + 24 + optional + 40 * i + 8) for i in range(sections)]

        def at(rva):
            return next(rva - va + raw for size, va, raw_size, raw in table if va <= rva < va + max(size, raw_size))
        exports = at(struct.unpack_from('<I', dll, pe + 24 + 112)[0])
        count, names = struct.unpack_from('<I', dll, exports + 24)[0], at(struct.unpack_from('<I', dll, exports + 32)[0])
        starts = [at(a) for a in struct.unpack_from(f'<{count}I', dll, names)]
        text = '\n'.join(dll[a:dll.index(b'\0', a)].decode() for a in starts)
        definition = out / 'vulkan-1.def'
        definition.write_text(f'LIBRARY vulkan-1.dll\nEXPORTS\n{text}\n')
        subprocess.run([*cc, 'dlltool', '-m', 'i386:x86-64', '-d', str(definition), '-l', str(lib)], check=True)
    return lib


def stub(cc, out, soname, headers, pattern):
    """A library with the functions the headers declare and nothing in them, to link against the real one of that soname."""
    names = sorted({n for h in headers for n in re.findall(pattern, h.read_text(encoding='utf-8'))})
    source, lib = out / f'{soname}.c', out / 'link' / soname
    lib.parent.mkdir(exist_ok=True)
    source.write_text(''.join(f'void {n}(void) {{}}\n' for n in names))
    subprocess.run([*cc, '-w', '-O0', '-shared', '-nostdlib', '-fno-builtin', f'-Wl,-soname,{soname}', str(source), '-o', str(lib)], check=True)
    return lib


def busy(root):
    """The processor time and the bytes read and written by a process and those it started (Windows)."""
    from ctypes import wintypes as w

    class Entry(ctypes.Structure):
        _fields_ = [('size', w.DWORD), ('usage', w.DWORD), ('id', w.DWORD), ('heap', ctypes.c_size_t), ('module', w.DWORD),
                    ('threads', w.DWORD), ('parent', w.DWORD), ('priority', w.LONG), ('flags', w.DWORD), ('exe', w.WCHAR * 260)]
    k = ctypes.WinDLL('kernel32')
    k.CreateToolhelp32Snapshot.restype = k.OpenProcess.restype = w.HANDLE
    k.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
    k.CloseHandle.argtypes = [w.HANDLE]
    k.Process32FirstW.argtypes = k.Process32NextW.argtypes = [w.HANDLE, ctypes.POINTER(Entry)]
    k.GetProcessTimes.argtypes = [w.HANDLE] + [ctypes.POINTER(ctypes.c_uint64)] * 4
    k.GetProcessIoCounters.argtypes = [w.HANDLE, ctypes.POINTER(ctypes.c_uint64 * 6)]
    snapshot, e, parents = k.CreateToolhelp32Snapshot(2, 0), Entry(), {}
    e.size = ctypes.sizeof(e)
    more = k.Process32FirstW(snapshot, ctypes.byref(e))
    while more:
        parents[e.id] = e.parent
        more = k.Process32NextW(snapshot, ctypes.byref(e))
    k.CloseHandle(snapshot)
    family, grown = {root}, True
    while grown:
        new = {i for i, p in parents.items() if p in family and i not in family}
        family, grown = family | new, bool(new)
    seen = []
    for i in sorted(family):
        h = k.OpenProcess(0x1000, False, i)                 # PROCESS_QUERY_LIMITED_INFORMATION
        if h:
            t, io = [ctypes.c_uint64() for _ in range(4)], (ctypes.c_uint64 * 6)()
            k.GetProcessTimes(h, *map(ctypes.byref, t))
            k.GetProcessIoCounters(h, ctypes.byref(io))
            k.CloseHandle(h)
            seen.append((i, t[2].value, t[3].value, *io))
    return seen


def run_watched(command, env=None):
    """Runs a compiler: its exit code and what it said. On Windows zig now and then stops for good, all its threads waiting for
    each other. One that has used no processor time and read and written nothing for a minute is ended and started again."""
    for attempt in range(TRIES):
        with tempfile.TemporaryFile() as said:
            p = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=said, stderr=said, env=env)
            last, idle = None, 0
            while idle < 30:
                try:
                    p.wait(2)
                    said.seek(0)
                    return p.returncode, said.read().decode(errors='replace')
                except subprocess.TimeoutExpired:
                    now = busy(p.pid) if os.name == 'nt' else idle
                    idle, last = idle + 1 if now == last else 0, now
            subprocess.run(['taskkill', '/f', '/t', '/pid', str(p.pid)], capture_output=True)
            p.wait()
        print(f'the compiler stood still and was ended (try {attempt + 1} of {TRIES})', flush=True)
    return 1, f'The compiler stood still {TRIES} times. A virus scanner may hold it up. Try again.'


def windows_libraries(zig):
    """What a C++ program for Windows is linked with besides its own objects: the C start-up code, libc++ and import libraries,
    in the order the linker wants them. Zig builds them from its sources in its first link, and that is where it stood still on
    players' PCs, most of the times on some. So they are made once, into toolchain/winlibs, and a release brings them along."""
    folder = TOOLCHAIN / 'winlibs'
    names = folder / 'order.txt'                            # written last
    if not names.is_file():
        folder.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory() as t:
            source = Path(t) / 'any.cpp'
            source.write_text('#include <windows.h>\nint main() { return 0; }\n')
            code, text = run_watched([*zig, 'c++', '-march=x86_64_v3', '-O2', '-g0', str(source), *LIBS, '-o', str(Path(t) / 'any.exe')],
                                     {**os.environ, 'ZIG_VERBOSE_LINK': '1', 'ZIG_LOCAL_CACHE_DIR': t})
            link = next((line for line in text.splitlines() if line.startswith('lld-link ')), '')
            files = [Path(m) for m in re.findall(r'(\S+[\\/]o[\\/][0-9a-f]{32}[\\/]\S+\.(?:lib|obj))', link) if Path(m).stem != 'any']
            if code or not any(p.name == 'crt2.obj' for p in files) or not any(p.name == 'kernel32.lib' for p in files):
                sys.exit(f'the libraries of Windows programs could not be made:\n{text[-3000:]}')
            for p in files:
                shutil.copyfile(p, folder / p.name)
        names.write_text('\n'.join(p.name for p in files) + '\n')
    return [folder / n for n in names.read_text().split()]


def link_windows(zig, out, objects, libraries):
    """The link as zig itself has it done (ZIG_VERBOSE_LINK=1 shows it), without zig around it."""
    exe, rsp = out / 'alph.exe', out / 'link.rsp'
    arguments = ['-lldmingw', '-ERRORLIMIT:0', '-NOLOGO', '-DEBUG', f'-PDB:{out / "alph.pdb"}', '-PDBALTPATH:alph.pdb', '-STACK:16777216',
                 '-BASE:5368709120', '-BUILD-ID:NO', '-MACHINE:X64', '-BREPRO', f'-OUT:{exe}', f'-IMPLIB:{out / "alph.lib"}',
                 '-ALTERNATENAME:__image_base__=__ImageBase', *objects, *libraries, *windows_libraries(zig)]
    rsp.write_text('\n'.join(f'"{a}"' for a in map(str, arguments)), encoding='utf-8')
    return run_watched([*zig, 'lld-link', f'@{rsp}'])


def icon(cc, out):
    """The program's icon as an object of the link."""
    res = out / 'alph.res'
    subprocess.run([*cc, 'rc', '--', str(RUNTIME / 'alph.rc'), str(res)], check=True)
    return res


def translator(out, target=None):
    """Ryujinx's shader translator from the sources tools/build_xlate.py prepares, without NativeAOT."""
    import build_xlate
    dotnet = shutil.which('dotnet', path=f'{TOOLCHAIN / "dotnet"}{os.pathsep}{os.environ["PATH"]}')
    if not dotnet:
        sys.exit('missing: dotnet (.NET 10 SDK), on PATH or in toolchain/dotnet')
    linux = (target or HOST) == 'linux'
    build_xlate.BUILD = out / 'xlate'
    build_xlate.verify_vendor()
    source, work = build_xlate.prepare_sources(), build_xlate.BUILD / 'xlate'
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    for name in ('Program.cs', 'totk_xlate.csproj'):
        shutil.copy2(build_xlate.XLATE / name, work / name)
    subprocess.run([dotnet, 'publish', str(work / 'totk_xlate.csproj'), '-c', 'Release', '-r', 'linux-x64' if linux else 'win-x64',
                    '--self-contained', 'true', '-p:PublishAot=false', '-p:PublishSingleFile=true',
                    '-p:PublishReadyToRun=true', '-p:InvariantGlobalization=true', f'-p:RyuSrc={source}',
                    '-o', str(build_xlate.BUILD / 'publish')],
                   env={**os.environ, 'DOTNET_ROOT': str(Path(dotnet).parent), 'DOTNET_CLI_TELEMETRY_OPTOUT': '1'}, check=True)
    name = 'totk_xlate' + ('' if linux else '.exe')
    shutil.copy2(build_xlate.BUILD / 'publish' / name, out / name)
    build_xlate.write_identity(out / name)


def copy_new(src, dst):
    """A copy that is there already is left alone: a running game holds it open."""
    if not dst.exists() or dst.read_bytes() != src.read_bytes():
        shutil.copy2(src, dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--gen', type=Path, default=ROOT / 'generated' / 'pikmin3')
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'pikmin3')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--cc', help='a clang to use instead of the ziglang wheel')
    ap.add_argument('--xlate', action='store_true', help='build the shader translator too')
    ap.add_argument('--progress', action='store_true', help='print a line for each file, for a setup to show')
    ap.add_argument('--target', choices=SYSTEM, default=HOST)
    args = ap.parse_args()
    args.out, linux = args.out.resolve(), args.target == 'linux'
    cc = [args.cc, '-march=x86-64-v3'] if args.cc else [sys.executable, '-m', 'ziglang', 'cc', '-march=x86_64_v3']
    if linux:
        cc += ['-target', LINUX] if not args.cc else []
        cc += ['-fPIC', '-D_GNU_SOURCE']                    # low addresses are the guest's, so the program goes elsewhere
    if not any(args.gen.glob('*.c')):
        sys.exit(f'no generated code in {args.gen}: run recomp/a32/gen.py first')
    args.out.mkdir(parents=True, exist_ok=True)
    calls = args.out / 'nvn32_calls.inc'
    subprocess.run([sys.executable, str(ROOT / 'tools' / 'gen_nvn32.py'), '--out', str(calls)], check=True)
    sdl = sdl3()
    base = [*cc, *CFLAGS, f'-I{RUNTIME}', f'-I{COMMON}', f'-I{args.gen}', f'-I{args.out}',
            '-DRT_CPU_LEVEL=3', '-DALPH', f'-I{vulkan_headers()}', f'-I{vma()}', f'-I{sdl / "include"}',
            f'-I{COMMON / "third_party"}']
    zig = [sys.executable, '-m', 'ziglang']
    if linux:
        libraries = [stub(cc, args.out, 'libvulkan.so.1', (vulkan_headers() / 'vulkan').glob('*.h'), r'VKAPI_CALL (vk\w+)\('),
                     stub(cc, args.out, 'libSDL3.so.0', (sdl / 'include' / 'SDL3').glob('*.h'), r'SDLCALL (SDL_\w+)\('), *LINUX_LIBS]
    else:
        libraries = [icon(zig, args.out), vulkan_library(zig, args.out), sdl / 'lib' / 'libSDL3.dll.a', *(LIBS if args.cc else [])]
    obj = args.out / 'obj'
    obj.mkdir(parents=True, exist_ok=True)
    sources = sorted(args.gen.glob('*.c')) + sorted(RUNTIME.glob('*.c')) + SHARED + SYSTEM[args.target]
    common = hashlib.sha256('\0'.join(base).encode())
    for h in sorted(RUNTIME.glob('*.h')) + sorted((COMMON / 'platform').glob('*.h')):
        common.update(h.read_bytes())
    shared = hashlib.sha256()
    for h in sorted(COMMON.glob('*.h')) + sorted(COMMON.glob('*.inc')) + [calls]:
        shared.update(h.read_bytes())

    def build(src):
        o, key_file = obj / (src.stem + '.o'), obj / (src.stem + '.key')
        key = common.copy()
        key.update(src.read_bytes())
        if src.parent == RUNTIME:
            key.update((args.gen / 'layout.h').read_bytes())
        if src.parent != args.gen:
            key.update(shared.digest())
        key = key.hexdigest()
        if o.exists() and key_file.exists() and key_file.read_text() == key:
            return src, o, 0, ''
        key_file.unlink(missing_ok=True)
        warn = ['-Wall'] if src.parent == RUNTIME else ['-w']
        command = [CXX.get(a, a) for a in base] if src.suffix == '.cpp' else base
        code, text = run_watched([*command, *warn, '-c', str(src), '-o', str(o)])
        if code == 0:
            key_file.write_text(key)
        return src, o, code or -1, text

    t0, objects, built, failed = time.time(), [], 0, 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for src, o, code, err in pool.map(build, sources):
            objects.append(o)
            if args.progress:
                print(f'compiled {len(objects)} of {len(sources)}', flush=True)
            built += code != 0
            if code > 0:
                failed += 1
            if err and (code > 0 or src.parent == RUNTIME):
                print(f'{src.name}:\n{err[:3000]}', file=sys.stderr)
    print(f'{built} of {len(sources)} files compiled in {time.time() - t0:.0f} s, {failed} failed', flush=True)
    if failed:
        sys.exit(1)
    rsp = args.out / 'link.rsp'
    rsp.write_text('\n'.join(f'"{o.as_posix()}"' for o in objects), encoding='utf-8')
    exe = args.out / ('alph' if linux else 'alph.exe')
    if args.progress:
        print('linking', flush=True)
    if linux or args.cc:
        code, text = run_watched([*(CXX.get(a, a) for a in cc), '-O2', '-g0', f'@{rsp}', *(['-pie'] if linux else []), *map(str, libraries), '-o', str(exe)])
    else:
        code, text = link_windows(zig, args.out, objects, libraries)
    if code:
        sys.exit(text[:4000])
    if not linux:
        copy_new(sdl / 'bin' / 'SDL3.dll', args.out / 'SDL3.dll')
    print(f'{exe}: {exe.stat().st_size / 1e6:.0f} MB')
    if args.xlate:
        translator(args.out, args.target)
        return
    for name in ('totk_xlate' + ('' if linux else '.exe'), 'totk_xlate.id'):
        src, dst = ROOT / 'build' / 'xlate' / name, args.out / name
        if not src.exists() or args.target != HOST:
            if not dst.exists():
                print(f'no {dst}: the game draws nothing without it (--xlate)')
        elif not dst.exists() or dst.stat().st_mtime < src.stat().st_mtime:
            shutil.copy2(src, dst)


if __name__ == '__main__':
    main()
