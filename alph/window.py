"""The setup window for Linux: asks for the player's copy, shows the build and starts the game. On Windows Alph.exe does this
(alph/launcher.c).

A start with the game built opens no window: prepare.py says so at once."""
import os
import queue
import shutil
import subprocess
import sys
import threading
import time

from . import Folders, play, update

TITLE = 'Alph'
CHOOSE = ('Alph builds Pikmin 3 Deluxe for this PC from your own copy: the game with its update 1.1.3. This is done once. '
          'It needs 18 GB of free space.')


class Build:
    """prepare.py, or another mode, in a process of its own; its lines come out of a queue, and None at the end."""
    def __init__(self, data, chosen, mode='--prepare'):
        self.lines = queue.Queue()
        command = [sys.executable, '-P', '-m', 'alph', mode, f'--data={data}', *(f'--{k}={v}' for k, v in chosen.items())]
        self.process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                        encoding='utf-8', errors='replace', start_new_session=True)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.process.stdout:
            self.lines.put(line.rstrip('\n'))
        self.process.wait()
        self.lines.put(None)

    def stop(self):                                         # with the compilers it started
        try:
            os.killpg(self.process.pid, 9)
        except ProcessLookupError:
            pass


class Window:
    def __init__(self, data):
        import tkinter
        from tkinter import filedialog, ttk
        self.tk, self.ttk, self.dialog, self.data = tkinter, ttk, filedialog, data
        self.root = tkinter.Tk(className=TITLE)
        self.root.title(TITLE)
        self.root.resizable(False, False)
        style = ttk.Style(self.root)
        style.theme_use('clam')
        style.configure('Horizontal.TProgressbar', background='#5a9e3c')
        self.frame, self.build, self.result, self.after, self.left = None, None, None, self.ended, False
        self.root.protocol('WM_DELETE_WINDOW', self.close)

    def close(self):
        if self.build:
            self.build.stop()
        self.left = True
        self.root.destroy()

    def page(self, heading, text):
        if self.frame:
            self.frame.destroy()
        self.frame = self.ttk.Frame(self.root, padding=24)
        self.frame.pack(fill='both')
        self.ttk.Label(self.frame, text=heading, font=('TkDefaultFont', 15, 'bold')).pack(anchor='w', pady=(0, 10))
        label = self.ttk.Label(self.frame, text=text, wraplength=520, justify='left')
        label.pack(anchor='w', pady=(0, 14))
        return label

    def button(self, text, command):
        self.ttk.Button(self.frame, text=text, command=command).pack(fill='x', pady=3)

    # ---- the player's copy
    def ask(self, problem=''):
        self.page('Choose your copy of the game', (problem + '\n\n' if problem else '') + CHOOSE)
        self.button('A file: .nup, or .nsp, .xci, .nsz or .xcz with your prod.keys', self.ask_file)
        self.button('A folder with exefs and romfs, the update included', self.ask_folder)
        self.button('Cancel', self.close)

    def pick(self, title, *kinds):                          # Tk tells upper and lower case apart
        both = [p for k in kinds for p in (f'*.{k}', f'*.{k.upper()}')]
        return self.dialog.askopenfilename(parent=self.root, title=title, filetypes=[(title, both), ('All files', '*')])

    def ask_folder(self):
        folder = self.dialog.askdirectory(parent=self.root, title='The folder with exefs and romfs', mustexist=True)
        if folder:
            self.start({'game': folder})

    def ask_file(self):
        game = self.pick('The game', 'nup', 'nsp', 'xci', 'nsz', 'xcz')
        if not game:
            return
        chosen = {'game': game}
        if game.lower().endswith('.nup'):
            return self.start(chosen)

        def update():
            path = self.pick('Update 1.1.3', 'nsp', 'nsz')
            if path:
                chosen['update'] = path
                keys()

        def keys():
            path = self.pick("Your console's prod.keys", 'keys')
            if path:
                self.start({**chosen, 'keys': path})
        self.page('Now the update and your keys', 'Choose the file of update 1.1.3, then the prod.keys of your console.')
        self.button('Choose the update', update)
        self.button("The game's file holds the update too", keys)
        self.button('Back', self.ask)

    # ---- a newer version
    def offer(self, own, new):
        self.updated = False
        self.page(f'Alph v{new} is out', f'You have v{own}. The update keeps your save and settings, and then builds the game again, which '
                  'takes several minutes. Online, both players need the same version.')
        self.button('Update now', self.fetch)
        self.button('Not now', self.root.quit)

    def fetch(self):
        self.build, self.tail, self.wrong = Build(self.data, {}, '--fetch-update'), [], None
        self.status = self.page('Updating Alph', 'Starting')
        self.bar = self.ttk.Progressbar(self.frame, length=520, maximum=1)
        self.bar.pack(pady=(0, 10))
        self.after = self.fetched
        self.poll()

    def fetched(self):
        code, self.build, self.after = self.build.process.returncode, None, self.ended
        self.updated = not code
        if self.updated:
            return self.root.quit()
        self.page('The update did not work', '\n'.join(self.tail))
        self.button('Go on without it', self.root.quit)

    # ---- the build
    def start(self, chosen):
        self.build, self.tail, self.wrong, self.chosen = Build(self.data, chosen), [], None, chosen
        self.show_build()

    def show_build(self):
        self.status = self.page('Building the game', 'Checking')
        self.bar = self.ttk.Progressbar(self.frame, length=520, maximum=1)
        self.bar.pack(pady=(0, 10))
        self.ttk.Label(self.frame, text='This takes several minutes the first time. The game starts when it is done.').pack(anchor='w')
        self.button('Cancel', self.close)
        self.poll()

    def poll(self):
        while True:
            try:
                line = self.build.lines.get_nowait()
            except queue.Empty:
                self.root.after(100, self.poll)
                return
            if line is None:
                return self.after()
            self.take(line)

    def take(self, line):
        words = line.split(' ', 2)
        if words[0] == 'progress' and len(words) == 3:
            self.bar['value'] = float(words[1])
            self.status['text'] = f'{words[2]} ({float(words[1]) * 100:.0f} %)'
        elif words[0] == 'wrong-input' and len(words) == 3:
            self.wrong = words[2]
        elif line.strip():
            self.tail = self.tail[-5:] + [line]

    def ended(self):
        code, self.build = self.build.process.returncode, None
        if not code:
            self.result = True
            self.root.destroy()
        elif self.wrong:
            self.ask(self.wrong)
        else:
            self.page('The game could not be built', '\n'.join(self.tail))
            self.button('Open the log', lambda: open_file(Folders(self.data).logs / 'build.log'))
            self.button('Try again', lambda: self.start(self.chosen))
            self.button('Close', self.close)

    def stopped(self):                                      # the game, soon after its start
        self.page('The game stopped', 'It ended with an error soon after its start. The log says why. It needs a graphics card with '
                  'Vulkan 1.3 and a current driver.')
        self.button('Open the log', lambda: open_file(Folders(self.data).logs / 'alph.log'))
        self.button('Close', self.close)
        self.root.mainloop()


def open_file(path):
    if shutil.which('xdg-open'):
        subprocess.Popen(['xdg-open', str(path)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def window(data):
    try:
        return Window(data)
    except Exception as e:                                  # no display, or no Tk
        print(f'The setup window cannot open ({e}). In a terminal: {TITLE} --prepare --game=FILE [--update=FILE --keys=FILE], '
              'then start it again.', file=sys.stderr)
        return None


def newer(data):
    """The two versions, if there is a newer one."""
    if not update.wanted(data):
        return None
    try:
        said = subprocess.run([sys.executable, '-P', '-m', 'alph', '--check-update', f'--data={data}'], stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL, encoding='utf-8', timeout=5).stdout.split()
    except subprocess.TimeoutExpired:
        return None
    return said[1:] if len(said) == 3 and said[0] == 'update' else None


def main(data, args):
    given, data = data, Folders(data).data
    if (found := newer(data)) and (w := window(data)):
        w.offer(*found)
        w.root.mainloop()
        if w.left:
            return 1
        w.root.destroy()
        if w.updated:
            image = os.environ['APPIMAGE']
            os.execv(image, [image, *([f'--data={given}'] if given else []), *args])
    check = Build(data, {})                                 # nothing to do, an update to build, or no copy yet
    seen, w = [], None
    while (line := check.lines.get()) is not None:
        seen.append(line)
        if line.startswith('progress') and line.split()[1] not in ('0.010', '1.000'):
            break
    if line is not None or check.process.returncode:
        w = window(data)
        if not w:
            check.stop()
            return 1
        w.tail, w.wrong, w.chosen = [], None, {}
        if line is not None:                                # it builds already
            w.build = check
            w.show_build()
        elif any(s.startswith('wrong-input') for s in seen):
            w.ask()
        else:
            w.build = check
            w.tail = [s for s in seen if not s.startswith('progress')][-6:]
            w.ended()
        w.root.mainloop()
        if not w.result:
            return 1
    began = time.monotonic()
    code = play.main(data, args)
    if code and time.monotonic() - began < 60 and (w := window(data)):
        w.stopped()
    return code
