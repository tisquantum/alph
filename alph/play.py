"""Starts the built game and waits for it. Its output is the log: logs/alph.log, and the four before it."""
import os
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

from . import Folders, update

KEPT = 5
NOT_BUILT = 20                          # exit code, explained in recomplauncher.json


def fresh_log(logs):
    logs.mkdir(parents=True, exist_ok=True)
    names = [logs / ('alph.log' if i == 0 else f'alph-{i}.log') for i in range(KEPT)]
    for older, newer in zip(names[:0:-1], names[-2::-1]):
        try:
            newer.replace(older)
        except OSError:                 # not there, or a second copy of the game writes it (online play on one PC)
            pass
    try:
        return names[0].open('wb')
    except OSError:
        return (logs / f'alph-{time.time_ns()}.log').open('wb')


def main(data, args):
    f = Folders(data)
    if not f.exe.is_file() or not f.built.is_file():
        print('The game is not set up yet.', file=sys.stderr)
        return NOT_BUILT
    f.saves.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    ini = f.game / 'alph.ini'
    chosen = ini.is_file() and re.search(r'(?mi)^\s*fullscreen\s*=', ini.read_text(encoding='utf-8', errors='replace'))
    if env.get('RECOMPLAUNCHER_MODE') == 'bigpicture' and not chosen:
        env.setdefault('TOTK_FULLSCREEN', '1')
    version = (Path(__file__).resolve().parents[1] / 'VERSION').read_text(encoding='utf-8').strip()
    threading.Thread(target=update.clean, daemon=True).start()
    with fresh_log(f.logs) as log:
        return subprocess.run([str(f.exe), '--romfs', str(f.dump / 'romfs'), '--save', str(f.saves), str(f.game / 'code'),
                               '--start-screen', '--alph-version', version, *args],
                              cwd=f.game, env=env, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL).returncode
