"""Alph on the player's PC: builds the game from their copy (prepare.py) and starts it (play.py).

Alph.exe (alph/launcher.c), or AppRun of the AppImage, runs this package with the Python that comes with a release. Everything it writes goes into one
folder, DATA: --data, RECOMPLAUNCHER_DATA when RecompLauncher starts it, or `data` next to Alph.exe; on Linux
~/.local/share/alph, since an AppImage cannot be written to.

    dump/      exefs and romfs, taken from the player's copy; dump.json, written last, says they are complete
    alph/      alph.exe (alph on Linux) and what it writes next to itself: alph.ini, photos, the shader cache
    saves/     the save
    logs/      the logs of the last starts and of the last build
    cache/     the generated C and the compiled objects, which make the next build short; may be deleted
"""
import os
from pathlib import Path

APP = Path(__file__).resolve().parents[1]                     # a release's app folder, or the repository
LINUX = os.name != 'nt'
EXE = '' if LINUX else '.exe'
RELEASE = (APP / 'python' / ('bin/python3' if LINUX else 'python.exe')).is_file()


def default_data():
    if not RELEASE:
        return APP / 'build' / 'data'
    if LINUX:
        return Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local' / 'share') / 'alph'
    return APP.parent / 'data'


class Folders:
    def __init__(self, data=None):
        data = data or os.environ.get('RECOMPLAUNCHER_DATA') or default_data()
        self.data = Path(data).resolve()
        self.dump, self.game, self.saves = self.data / 'dump', self.data / 'alph', self.data / 'saves'
        self.logs, self.cache = self.data / 'logs', self.data / 'cache'
        self.exe = self.game / f'alph{EXE}'
        self.built = self.game / 'build.json'                 # written last: what the game was built from
