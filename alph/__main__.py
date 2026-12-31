"""python -m alph --prepare [--game=FILE|DIR] [--update=FILE] [--keys=FILE] [--data=DIR]   build the game, or find it built
python -m alph --play [--data=DIR] [options of alph.exe, such as --host or --join ADDRESS]     start it
python -m alph --check-update | --fetch-update [--data=DIR]     a newer release (update.py)
python -m alph [--data=DIR] [options of alph.exe]     on Linux: the setup window if there is anything to set up, then the game"""
import argparse
import sys
from pathlib import Path

from . import LINUX, play, prepare, update


def main():
    ap = argparse.ArgumentParser(prog='alph', usage=__doc__, add_help=True, allow_abbrev=False)
    mode = ap.add_mutually_exclusive_group(required=not LINUX)
    mode.add_argument('--prepare', action='store_true')
    mode.add_argument('--play', action='store_true')
    mode.add_argument('--check-update', action='store_true')
    mode.add_argument('--fetch-update', action='store_true')
    ap.add_argument('--game', type=Path)
    ap.add_argument('--update', type=Path)
    ap.add_argument('--keys', type=Path)
    ap.add_argument('--data', type=Path)
    a, rest = ap.parse_known_args()
    if a.play:
        return play.main(a.data, rest)
    if a.check_update:
        return update.check(a.data)
    if a.fetch_update:
        return update.fetch()
    if not a.prepare:
        from . import window
        return window.main(a.data, rest)
    if rest:
        ap.error(f'unknown: {" ".join(rest)}')
    return prepare.main(a.data, a.game, a.update, a.keys)


if __name__ == '__main__':
    for stream in (sys.stdout, sys.stderr):
        if stream:
            stream.reconfigure(encoding='utf-8', errors='replace')
    sys.exit(main())
