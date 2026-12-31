"""Alph on the player's PC: builds the game from their copy (prepare.py) and starts it (play.py).

Alph.exe (alph/launcher.c) runs this package with the Python that comes with a release. Everything it writes goes into one
folder, DATA: RECOMPLAUNCHER_DATA when RecompLauncher starts it, --data, or `data` next to Alph.exe.

    dump/      exefs and romfs, taken from the player's copy; dump.json, written last, says they are complete
    alph/      alph.exe and what it writes next to itself: alph.ini, photos, the shader cache
    saves/     the save
    logs/      the logs of the last starts and of the last build
    cache/     the generated C and the compiled objects, which make the next build short; may be deleted
"""
import os
from pathlib import Path

APP = Path(__file__).resolve().parents[1]                     # a release's app folder, or the repository
RELEASE = (APP / 'python' / 'python.exe').is_file()


class Folders:
    def __init__(self, data=None):
        data = data or os.environ.get('RECOMPLAUNCHER_DATA') or (APP.parent if RELEASE else APP / 'build') / 'data'
        self.data = Path(data).resolve()
        self.dump, self.game, self.saves = self.data / 'dump', self.data / 'alph', self.data / 'saves'
        self.logs, self.cache = self.data / 'logs', self.data / 'cache'
        self.exe = self.game / 'alph.exe'
        self.built = self.game / 'build.json'                 # written last: what the game was built from
