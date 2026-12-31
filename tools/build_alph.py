"""Compile the C that recomp/a32/gen.py generated, with the 32-bit runtime and the graphics layer it shares with the
64-bit one, into build/pikmin3/alph.exe.

The Vulkan headers, the Vulkan Memory Allocator and SDL 3 are fetched into toolchain/ on first use. The program needs the
shader translator next to it. --xlate builds it there with the .NET 10 SDK alone, as a self-contained program;
tools/build_xlate.py makes the NativeAOT one, which starts faster but needs Visual Studio's build tools, and one found
in build/xlate is copied.

The compiler is clang from the ziglang wheel in .venv, or --cc. An object is rebuilt when its source, a header of
runtime/a32 or the command line changed.

Usage: build_alph.py [--gen generated/pikmin3] [--out build/pikmin3] [--jobs N] [--cc CLANG] [--xlate]
"""
import argparse
import hashlib
import io
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'runtime' / 'a32'
COMMON = RUNTIME.parent
# Of the 64-bit runtime: everything NVN and Vulkan except frame generation and the probes, and what they stand on.
SHARED = sorted(f for pattern in ('nvn_*.c', 'gfx_*.c', 'vk_*.c', 'tex_*.c') for f in COMMON.glob(pattern)
                if not f.stem.endswith(('_probe', '_sdl')))
SHARED += [COMMON / f for f in ('audio_cat.c', 'audio_effects.c', 'audio_mixer.c', 'audio_reverb.c', 'audren.c', 'cfg.c',
                                'cursor_art.c', 'input.c', 'input_map.c', 'input_win.c', 'ipc.c', 'motion_fusion.c',
                                'oom.c', 'platform/common.c', 'platform/win32.c', 'rdoc.c', 'sdl_init.c', 'sha256.c',
                                'vk_vma.cpp', 'write_png.c')]
TOOLCHAIN = ROOT / 'toolchain'
SDL3 = ('https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-devel-3.4.20-mingw.tar.gz',
        'd2d3bf3fb97a90b22e908a306d7362631ef1bab229d988fe6669595dc29cd9ed')
VULKAN_HEADERS = ('https://github.com/KhronosGroup/Vulkan-Headers.git', 'v1.4.372')
LIBS = ['-lbcrypt', '-ldwmapi', '-lgdi32', '-limm32', '-lole32', '-lpsapi', '-lshell32', '-luser32', '-luuid', '-lwinmm', '-lws2_32']
CFLAGS = ['-O2', '-g0', '-std=gnu11', '-ffp-contract=off', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all',
          '-fno-asynchronous-unwind-tables', '-Wno-unused-label', '-Wno-unused-variable']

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
    if not (path / 'bin' / 'SDL3.dll').is_file():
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


def icon(cc, out):
    """The program's icon as an object of the link."""
    res = out / 'alph.res'
    subprocess.run([*cc, 'rc', '--', str(RUNTIME / 'alph.rc'), str(res)], check=True)
    return res


def translator(out):
    """Ryujinx's shader translator from the sources tools/build_xlate.py prepares, without NativeAOT."""
    import build_xlate
    dotnet = shutil.which('dotnet', path=f'{TOOLCHAIN / "dotnet"}{os.pathsep}{os.environ["PATH"]}')
    if not dotnet:
        sys.exit('missing: dotnet (.NET 10 SDK), on PATH or in toolchain/dotnet')
    build_xlate.BUILD = out / 'xlate'
    build_xlate.verify_vendor()
    source, work = build_xlate.prepare_sources(), build_xlate.BUILD / 'xlate'
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    for name in ('Program.cs', 'totk_xlate.csproj'):
        shutil.copy2(build_xlate.XLATE / name, work / name)
    subprocess.run([dotnet, 'publish', str(work / 'totk_xlate.csproj'), '-c', 'Release', '-r', 'win-x64',
                    '--self-contained', 'true', '-p:PublishAot=false', '-p:PublishSingleFile=true',
                    '-p:PublishReadyToRun=true', '-p:InvariantGlobalization=true', f'-p:RyuSrc={source}',
                    '-o', str(build_xlate.BUILD / 'publish')],
                   env={**os.environ, 'DOTNET_ROOT': str(Path(dotnet).parent), 'DOTNET_CLI_TELEMETRY_OPTOUT': '1'}, check=True)
    shutil.copy2(build_xlate.BUILD / 'publish' / build_xlate.EXE, out / build_xlate.EXE)
    build_xlate.write_identity(out / build_xlate.EXE)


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
    args = ap.parse_args()
    cc = [args.cc, '-march=x86-64-v3'] if args.cc else [sys.executable, '-m', 'ziglang', 'cc', '-march=x86_64_v3']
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
    vulkan, res = vulkan_library(zig, args.out), icon(zig, args.out)
    obj = args.out / 'obj'
    obj.mkdir(parents=True, exist_ok=True)
    sources = sorted(args.gen.glob('*.c')) + sorted(RUNTIME.glob('*.c')) + SHARED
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
        r = subprocess.run([*command, *warn, '-c', str(src), '-o', str(o)], capture_output=True, text=True)
        if r.returncode == 0:
            key_file.write_text(key)
        return src, o, r.returncode or -1, r.stderr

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
    rsp.write_text('\n'.join(f'"{o.as_posix()}"' for o in objects))
    exe = args.out / 'alph.exe'
    r = subprocess.run([*(CXX.get(a, a) for a in cc), '-O2', '-g0', f'@{rsp}', str(res), str(vulkan),
                        str(sdl / 'lib' / 'libSDL3.dll.a'), *LIBS, '-o', str(exe)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr[:4000])
    copy_new(sdl / 'bin' / 'SDL3.dll', args.out / 'SDL3.dll')
    print(f'{exe}: {exe.stat().st_size / 1e6:.0f} MB')
    if args.xlate:
        translator(args.out)
        return
    for name in ('totk_xlate.exe', 'totk_xlate.id'):
        src, dst = ROOT / 'build' / 'xlate' / name, args.out / name
        if not src.exists():
            if not dst.exists():
                print(f'no {dst}: the game draws nothing without it (--xlate)')
        elif not dst.exists() or dst.stat().st_mtime < src.stat().st_mtime:
            shutil.copy2(src, dst)


if __name__ == '__main__':
    main()
