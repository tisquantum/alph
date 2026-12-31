# Contributing

## The one hard rule

Nothing that came out of the game goes into the repository: no game files, keys, extracted data, translated C, compiled binaries, shaders, shader caches, fonts, audio or movies. Not in commits, not in issues, not in pull requests. Only information about the game goes in: addresses, hashes, single instruction words that a hook checks, and text about how it works.

CI runs `tools/check_content.py` on every push and pull request. Enable the same check before each local commit with `git config core.hooksPath .githooks`, and never bypass it with `--no-verify`. If it flags a file by mistake, change the check in a separate pull request and say why.

Issues and pull requests that link to game files, keys or firmware are closed.

## Code from other projects

Code may be copied only from projects under MIT, BSD, ISC, zlib or Apache-2.0. Each copy keeps its header and gets a row in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) with the source commit. GPL projects can be read to understand behaviour, but their code is not copied.

## Reporting a problem

Use the issue form, with `data\logs\alph.log`. Copy the log before you start the game again; the four before it are kept as `alph-1.log` and so on. A build that failed is in `data\logs\build.log`. On Linux the logs are in `~/.local/share/alph/logs`.

## Pull requests

Open them against `main`, one topic each. Say what was wrong, what the change does, how you saw that it works, and what you could not run.

- What nobody asked to change stays as it was. New behaviour that some players may not want gets a setting, described in the text `runtime/a32/settings32.c` writes and in [docs/settings.md](docs/settings.md).
- Real frames only: nothing is interpolated or generated between two steps of the game ([docs/alph.md](docs/alph.md#frame-rate)).
- Online play needs the same game on both PCs. A change to what the game computes is off online, or the same on both.
- Code shared with the TotK port stays as it is for that port: what only Alph needs is under `#ifdef ALPH`.
- Generated C is never edited: change the generator (`recomp/a32`).

| You changed | Run |
|---|---|
| anything | `python tools\check_content.py --staged` |
| `recomp/a32`, `runtime/a32/cpu32.h` | `tests\a32\insn.py`, `tests\a32\boot.py`: 0 failures |
| the kernel | `alph.exe --kernel-test` |
| `runtime/input_map.*` | `tests\a32\bindings.py` |
| settings | `tests\settings_doc_check.py` |
| anything that changes the game's state | two copies online with `ALPH_NET_STRICT=1`, until a level is played |
| `alph/`, `tools/extract_alph.py` | `tests\a32\extract.py`, and a build by `tools\release_alph.py` started on an empty `data` folder |

Commit messages are plain English sentences, without `feat:` or other prefixes. AI-assisted code is welcome: you are responsible for having read and run it. [AGENTS.md](AGENTS.md) holds the rules for agents.
