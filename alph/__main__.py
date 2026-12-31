"""python -m alph --prepare [--game=FILE|DIR] [--update=FILE] [--keys=FILE] [--data=DIR]   build the game, or find it built
python -m alph --play [--data=DIR] [options of alph.exe, such as --host or --join ADDRESS]     start it"""
import argparse
import sys
from pathlib import Path

from . import play, prepare


def main():
    ap = argparse.ArgumentParser(prog='alph', usage=__doc__, add_help=True, allow_abbrev=False)
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument('--prepare', action='store_true')
    mode.add_argument('--play', action='store_true')
    ap.add_argument('--game', type=Path)
    ap.add_argument('--update', type=Path)
    ap.add_argument('--keys', type=Path)
    ap.add_argument('--data', type=Path)
    a, rest = ap.parse_known_args()
    if a.play:
        return play.main(a.data, rest)
    if rest:
        ap.error(f'unknown: {" ".join(rest)}')
    return prepare.main(a.data, a.game, a.update, a.keys)


if __name__ == '__main__':
    for stream in (sys.stdout, sys.stderr):
        if stream:
            stream.reconfigure(encoding='utf-8', errors='replace')
    sys.exit(main())
