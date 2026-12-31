"""Assemble a release of Alph for the system it runs on: build/release/Alph-v<VERSION>-Windows-x64.zip or
Alph-v<VERSION>-Linux-x64.AppImage, and the folder it was made from.

A release holds no game code, data or picture. It is a build kit: Alph.exe (alph/launcher.c) takes the player's own copy of
the game and builds the game on their PC with the tools that come along:

    Alph.exe, recomplauncher.json, README.txt, LICENSE, THIRD_PARTY_NOTICES.md, licenses/
    app/python/      python.org's embeddable Python and the packages of tools/requirements-alph.txt, a C compiler (ziglang) among them
    app/alph/        the build and the start (prepare.py, play.py)
    app/recomp, app/tools, app/runtime     the translator, its tools and the runtime, as in the repository
    app/toolchain/   headers and libraries of SDL 3, Vulkan and VMA, and what zig links Windows programs with
    app/bin/         hactool.exe and the shader translator, built here

    .venv\\Scripts\\python tools\\release_alph.py [--no-zip]

On Linux AppRun (alph/AppRun) stands in for Alph.exe, Python is python-build-standalone's, whose Tk draws the setup window, and
app/bin also has SDL 3, built here from its source. The AppImage is AppImage's runtime with the folder as a squashfs behind it.

Needs the .NET 10 SDK (PATH or toolchain/dotnet) and the network; on Linux also cmake, a C compiler, mksquashfs and the headers
SDL lists in its docs/README-linux.md. .github/workflows/release.yml runs it on both systems for a tag.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_alph  # noqa: E402
import check_content  # noqa: E402

PYTHON = ('https://www.python.org/ftp/python/3.14.9/python-3.14.9-embed-amd64.zip',
          '3c01d7cfc666f746a6f064f60fb2156ab0ec464d3d738ab796371a46a9bb24a2')
LINUX = os.name != 'nt'
PYTHON_LINUX = ('https://github.com/astral-sh/python-build-standalone/releases/download/20261215/'
                'cpython-3.14.11%2B20261215-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz',
                'af8720bd1e0d71d84f3da6cbf0d8ac93fc1bc381e868f173c880a3f134bd0b19')
SDL_SOURCE = ('https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz',
              'f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f')
APPIMAGE = ('https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64',
            '2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d')
ZIG = [sys.executable, '-m', 'ziglang']
TOOLS = ('alph_shaders.py', 'build_alph.py', 'check_content.py', 'extract_alph.py', 'gen_nvn32.py', 'ncz.py', 'prepare_shaders.py',
         'shader_census.py', 'shader_list.py', 'yaz0.c', 'data/alph.json', 'vendor/macnativegames/')
# Parts of runtime/ that only the TotK port compiles
NOT_NEEDED = ('runtime/third_party/FidelityFX/', 'runtime/third_party/imgui/', 'runtime/shaders/', 'runtime/ui/fonts/')
NEEDED = ('runtime/third_party/imgui/imstb_truetype.h', 'runtime/third_party/imgui/LICENSE.txt', 'runtime/ui/fonts/Roboto-Medium.ttf',
          'runtime/ui/fonts/LICENSE-Roboto.txt')               # what runtime/a32/text32.c takes of them


def fetch(url, digest):
    path = ROOT / 'toolchain' / 'dl' / url.split('/')[-1]
    if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        path.parent.mkdir(parents=True, exist_ok=True)
        print(f'fetching {url}')
        with urllib.request.urlopen(url) as r:
            path.write_bytes(r.read())
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            sys.exit(f'{url}: not the pinned file')
    return path


def tracked(*paths):
    """Files of the repository, so that nothing else can slip into a release."""
    out = subprocess.run(['git', 'ls-files', '-z', '--', *paths], cwd=ROOT, check=True, capture_output=True).stdout.decode()
    return [p for p in out.split('\0') if p]


def copy(paths, app):
    for p in paths:
        (app / p).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / p, app / p)


def python(app):
    folder = app / 'python'
    if LINUX:
        with tarfile.open(fetch(*PYTHON_LINUX)) as t:
            t.extractall(app, filter='tar')                    # it is in a folder named python
        for part in ('include', 'share', 'lib/pkgconfig'):
            shutil.rmtree(folder / part, ignore_errors=True)
        packages = folder / 'lib' / 'python3.14' / 'site-packages'
        install(packages, 'manylinux_2_12_x86_64', 'manylinux2014_x86_64', 'manylinux_2_28_x86_64', 'manylinux_2_34_x86_64')
        return
    with zipfile.ZipFile(fetch(*PYTHON)) as z:
        z.extractall(folder)
    # A Python with a ._pth file takes its whole path from it: the packages, and app/ for the alph package
    (folder / 'python314._pth').write_text('python314.zip\n.\nLib/site-packages\n..\n', encoding='utf-8')
    install(folder / 'Lib' / 'site-packages', 'win_amd64')


def install(packages, *platforms):
    subprocess.run([sys.executable, '-m', 'pip', 'install', '-q', '--disable-pip-version-check', '--no-deps', '--no-compile', '--only-binary',
                    ':all:', *(x for p in platforms for x in ('--platform', p)), '--python-version', '3.14', '--target', str(packages),
                    '-r', str(ROOT / 'tools' / 'requirements-alph.txt')], check=True)
    shutil.rmtree(packages / 'bin', ignore_errors=True)


def toolchain(app):
    kit = app / 'toolchain'
    shutil.copytree(build_alph.vulkan_headers(), kit / 'vulkan-headers' / 'include', ignore=shutil.ignore_patterns('*.hpp', '*.cppm'))
    sdl = build_alph.sdl3()
    for part in ('include',) if LINUX else ('include', 'bin/SDL3.dll', 'lib/libSDL3.dll.a'):
        target = kit / sdl.relative_to(ROOT / 'toolchain') / part
        target.parent.mkdir(parents=True, exist_ok=True)
        (shutil.copytree if (sdl / part).is_dir() else shutil.copyfile)(sdl / part, target)
    if not LINUX:
        build_alph.windows_libraries(ZIG)
        shutil.copytree(ROOT / 'toolchain' / 'winlibs', kit / 'winlibs')
    (kit / 'vma').mkdir()
    shutil.copyfile(build_alph.vma() / 'vk_mem_alloc.h', kit / 'vma' / 'vk_mem_alloc.h')
    return sdl


def sdl_library():
    """libSDL3.so.0 with every video, sound and input back end; SDL opens the system's libraries for them when it needs them."""
    built = ROOT / 'build' / 'release' / 'sdl'
    library = built / 'libSDL3.so.0'
    if not library.is_file():
        built.mkdir(parents=True, exist_ok=True)
        with tarfile.open(fetch(*SDL_SOURCE)) as t:
            t.extractall(built, filter='data')
        source = built / SDL_SOURCE[0].split('/')[-1].removesuffix('.tar.gz')
        subprocess.run(['cmake', '-S', str(source), '-B', str(built), '-DCMAKE_BUILD_TYPE=Release', '-DSDL_STATIC=OFF',
                        '-DSDL_TEST_LIBRARY=OFF', '-DSDL_INSTALL=OFF'], check=True)
        subprocess.run(['cmake', '--build', str(built), '--parallel'], check=True)
        subprocess.run(['strip', '--strip-unneeded', str(library.resolve())], check=True)
    return library


def tools(app):
    """hactool, the shader translator and, on Linux, SDL."""
    binaries = app / 'bin'
    binaries.mkdir()
    exe = '' if LINUX else '.exe'
    hactool = ROOT / 'toolchain' / 'hactool' / f'hactool{exe}'
    if not hactool.is_file():
        subprocess.run([sys.executable, str(ROOT / 'tools' / 'build_hactool.py'), '--zig'], check=True)
    shutil.copy(hactool, binaries / hactool.name)
    if LINUX:
        shutil.copy(sdl_library(), binaries / 'libSDL3.so.0')
    import build_xlate
    built = ROOT / 'build' / 'release' / 'xlate'
    mark = built / 'totk_xlate.id'
    if not mark.is_file() or mark.read_text().split()[0] != build_xlate.identity():
        built.mkdir(parents=True, exist_ok=True)
        build_alph.translator(built)
    for name in (f'totk_xlate{exe}', 'totk_xlate.id'):
        shutil.copy(built / name, binaries / name)


def launcher(out):
    if LINUX:
        for name in ('AppRun', 'alph.desktop'):
            shutil.copy(ROOT / 'alph' / name, out / name)
        (out / 'AppRun').chmod(0o755)
        icon = (ROOT / 'runtime' / 'a32' / 'alph.ico').read_bytes()             # its largest picture is a PNG
        start = icon.rindex(b'\x89PNG')
        (out / 'alph.png').write_bytes(icon[start:icon.index(b'IEND', start) + 8])
        (out / '.DirIcon').write_bytes((out / 'alph.png').read_bytes())
        return
    work = ROOT / 'build' / 'release'
    res = work / 'launcher.res'
    subprocess.run([*ZIG, 'rc', '--', str(ROOT / 'alph' / 'launcher.rc'), str(res)], check=True)
    a32 = ROOT / 'runtime' / 'a32'
    subprocess.run([*ZIG, 'cc', '-O2', '-s', '-std=gnu23', '-municode', '-target', 'x86_64-windows-gnu', '-Wl,--subsystem,windows',
                    '-I', str(a32), '-I', str(a32.parent), str(ROOT / 'alph' / 'launcher.c'), str(a32 / 'draw32.c'), str(a32 / 'text32.c'),
                    str(res), '-lole32', '-luuid', '-lshell32', '-luser32', '-lgdi32', '-ldwmapi',
                    '-o', str(out / 'Alph.exe')], check=True)


def licenses(out, sdl):
    folder = out / 'licenses'
    folder.mkdir()
    python = out / 'app' / 'python'
    packages = python / ('lib/python3.14' if LINUX else 'Lib') / 'site-packages'
    for src, name in ((sdl.parent / 'LICENSE.txt', 'SDL3'), (ROOT / 'toolchain' / 'vulkan-headers' / 'LICENSE.md', 'Vulkan-Headers'),
                      (ROOT / 'toolchain' / 'hactool' / 'LICENSE', 'hactool'), (packages.parent / 'LICENSE.txt' if LINUX else python / 'LICENSE.txt', 'Python'),
                      (ROOT / 'toolchain' / 'src' / 'hactool' / 'mbedtls' / 'apache-2.0.txt', 'mbedtls'),
                      (packages / 'ziglang' / 'LICENSE', 'Zig'), (ROOT / 'tools' / 'vendor' / 'macnativegames' / 'LICENSE', 'MacNativeGames'),
                      (ROOT / 'tools' / 'vendor' / 'ryujinx' / 'LICENSE.txt', 'Ryujinx')):
        shutil.copyfile(src, folder / f'{name}.txt')


def check(out):
    """No game content: every file but the third-party packages by tools/check_content.py, those for generated code only."""
    found = []
    for p in out.rglob('*'):
        if p.is_file():
            third = 'site-packages' in p.parts
            found += [f'{p}: {w}' for w in check_content.problems_for(p, allow_large=True) if not third or 'generated' in w]
    # the pattern for the marker is in its own source
    found = [f for f in found if not f.startswith(str(out / 'app' / 'tools' / 'check_content.py'))]
    if found:
        sys.exit('\n'.join(found))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--no-zip', action='store_true')
    args = ap.parse_args()
    version = (ROOT / 'VERSION').read_text().strip()
    name = f'Alph-v{version}-' + ('Linux-x64' if LINUX else 'Windows-x64')
    out = ROOT / 'build' / 'release' / name
    shutil.rmtree(out, ignore_errors=True)
    app = out / 'app'
    app.mkdir(parents=True)
    copy([p for p in tracked('runtime') if not p.startswith(NOT_NEEDED) or p in NEEDED], app)
    copy(tracked('recomp/a32', 'recomp/nso.py', *(f'tools/{t}' for t in TOOLS)), app)
    copy([p for p in tracked('alph') if p.endswith('.py')] + ['VERSION'], app)
    python(app)
    sdl = toolchain(app)
    tools(app)
    launcher(out)
    licenses(out, sdl)
    for p in ('recomplauncher.json', 'LICENSE', 'THIRD_PARTY_NOTICES.md'):
        shutil.copyfile(ROOT / p, out / p)
    shutil.copyfile(ROOT / 'alph' / 'README.txt', out / 'README.txt')
    (app / 'VERSION.toolchain').write_text((ROOT / 'tools' / 'requirements-alph.txt').read_text() + sdl.parent.name + '\n')
    check(out)
    # the kit's own Python finds everything a build needs
    subprocess.run([str(app / 'python' / ('bin/python3' if LINUX else 'python.exe')), '-c', 'import alph.prepare, alph.play, alph.window, sys; sys.path.insert(0, r"' + str(app / 'tools') + '"); '
                    'import extract_alph, ncz, alph_shaders, build_alph, ziglang; print("kit: imports work")'], check=True,
                   env={'PYTHONPATH': str(app)} if LINUX else {'SYSTEMROOT': os.environ['SYSTEMROOT']}, cwd=out)
    for p in app.rglob('__pycache__'):
        shutil.rmtree(p)
    size = sum(p.stat().st_size for p in out.rglob('*') if p.is_file())
    print(f'{out}: {size / 1e6:.0f} MB')
    if args.no_zip:
        return
    if LINUX:
        package, squashfs = out.with_name(name + '.AppImage'), out.with_name(name + '.squashfs')
        subprocess.run(['mksquashfs', str(out), str(squashfs), '-root-owned', '-noappend', '-comp', 'zstd', '-quiet', '-no-progress'], check=True)
        package.write_bytes(fetch(*APPIMAGE).read_bytes() + squashfs.read_bytes())
        package.chmod(0o755)
        squashfs.unlink()
    else:
        package = out.with_name(name + '.zip')
        with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for p in sorted(out.rglob('*')):
                if p.is_file():
                    z.write(p, Path(name) / p.relative_to(out))
    print(f'{package}: {package.stat().st_size / 1e6:.0f} MB, sha256 {hashlib.sha256(package.read_bytes()).hexdigest()}')


if __name__ == '__main__':
    main()
