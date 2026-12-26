# Building and testing

On Linux, with clang, CMake, Ninja and the Windows SDK from [xwin](https://github.com/Jake-Shadle/xwin):

    bash tools/build.sh           # the mod folder is in build/mod/greeneye-adapter/

## Tests

Each script runs on its own. None of them starts the game.

| Test | What it runs | Needs |
|---|---|---|
| `tests/e2e.sh` | The built DLL from start to end, with a stand-in game, Kiln and mod | Wine, xwin |
| `tests/hooks.sh` | Where hooks go, `find` and `read`, hot reload | Wine, xwin, clang |
| `tests/keys.sh` | Key presses, clicks, typing and window messages | Wine, xwin |
| `tests/pad.sh` | Controller input with stand-in devices | Wine, xwin |
| `tests/lines.sh` | Hidden chat routing, unchanged messages and fallback | Wine, xwin, clang with ASan and UBSan |
| `tests/uses.sh` | Used-function binding (`src/kiln/uses.*`) with a stand-in function service | Wine, xwin |
| `tests/record_win.sh` | A mod's imports, its code changes and the report file | Wine, xwin |
| `tests/record.sh` | The record, the report, the bridge, `tools/knowledge.py` | clang, Python |

Frostdev's machines run them through a job runner; the line for it stands at the top of each script.

**The rehearsal.** `bash tools/rehearsal_run.sh` starts the real releases of all client mods over the real `enshrouded.exe`, with a stand-in Kiln and without running any game code. It counts where every hook and call ends up and compares that with `tests/rehearsal_expected.json`. It needs the mods' downloads, the game's file and our job runner, so it only runs at Frostdev. `ONLY=continue`, or a comma-separated list of mod ids, makes the job smaller.

## A new Kiln or a new version of a mod

- `tools/sync-kiln.sh <kiln checkout>` takes Kiln's native headers into `sdk/`. The adapter targets Kiln 1.0, whose SDK package isn't out yet.
- `tools/knowledge.py` makes `knowledge/*.json` and `docs/TRANSLATION.md` from our notes on the mods' sources. Change the script and `tools/knowledge_features.py`, not the files it writes. The notes themselves aren't in this repository.

## Where things are

- `src/main.cpp`: finds and starts the mods, logs and state files.
- `src/host/`: the loader's API, hooks, hot reload. From Kiln's kiln-greeneye and Greeneye Loader (both MIT).
- `src/kiln/`: Kiln's names for the game's functions, where hooks go, and telling Kiln which functions each mod calls (`uses.*`).
- `src/input/` handles keyboard, mouse and controller input. `src/chat/` routes hidden lines.
- `src/imports/`: a mod's imports and its own changes of the game's code. `src/record.*`, `src/report/`: the report.
- `src/compat/`: Kiln's shared helpers for hosted loaders. `sdk/`: Kiln's native SDK and the list of its registry fields.
- `knowledge/`: what is known about each mod; it goes into the DLL.
- `art/`: the pictures, and the script that puts them together.
