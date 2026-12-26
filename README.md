# Greeneye Adapter

A Kiln mod that runs Greeneye's mods for Enshrouded as they are, in the game and on a dedicated server. It takes the place of
Greeneye Loader and of kiln-greeneye, the host Kiln brings along for these mods.

**In development.** It needs Kiln 1.0. The tests below pass. Nothing here has been tried in the running game yet.

## What it does

- Starts the mods in `<game>/greeneye/<mod>/` and those in Kiln's profile, by the same rules as kiln-greeneye.
- Puts their hooks into Kiln's own wherever Kiln can hook the place, so Kiln mods and Greeneye mods can work on the same
  function of the game. Where it can't, the mod gets the jump Greeneye Loader would have written.
- Takes a single call a mod redirects through Kiln's wrapper on that call, where Kiln has a name for it.
- Tells Kiln which game functions each started mod calls by itself (from `knowledge/`, via `kiln.gate.functions`
  `prepare_call` on the right thread once per mod and function), so Kiln's lists name the mod as a user of its
  `advanced` and `service` functions; `internal` functions are kept in the report rather than `kiln.log` so the log
  stays readable.
- Tells Kiln which fields of the game a mod writes by itself, wherever Kiln's instance registries have them (from
  `knowledge/`, via `declare_in_place`, including stamina, mana, velocity, countdown, jump/updraft state, fall damage,
  glider block, inventory slots, map zoom and camera FOV).
- Tells Kiln which mod changed which place in the game's code, also when the mod did it by itself.
- Writes each mod's start down for Kiln's crash guard, as kiln-greeneye does: a mod that took the game down while it
  started is skipped until its DLL changes or "Try again" on the Mods page.
- Writes down what each mod does (see "The report").

### Keyboard and mouse

### Controllers

### Hidden chat lines

## What it doesn't do

- It doesn't change what a mod does. What a mod calls, writes or draws in the game by itself, it still does by itself.
- It doesn't keep what mods read from the game's data, what they pass to its functions, or anything a player types. A line a
  mod writes to its log goes into the log as it is.
- It doesn't see a code change a mod makes through a Windows function it looked up while running (`GetProcAddress`).
- It doesn't run beside Greeneye Loader. If that has the mods already, the adapter says so and does nothing. kiln-greeneye
  stands aside for the adapter by itself.

## The report

| File in `<game>/kiln/` | What is in it |
|---|---|
| `state/greeneye-adapter.json` | Per mod: each hook, redirected call, code change and called game function (bound, refused or skipped, and why), with Kiln's name where it has one, plus what the mod looked for and didn't find |
| `state/greeneye.json` | Which mods run, and why one doesn't. The same file kiln-greeneye writes, for the launcher and the Mods page |
| `logs/greeneye-loader.log` | The adapter's and the mods' lines, also in Kiln's own log |

`<game>/greeneye/hooks.txt` is Greeneye Loader's list of the places patched for the mods, and what was there before.

[docs/TRANSLATION.md](docs/TRANSLATION.md) says for the 12 released mods what each feature does in the game and what of it goes
through Kiln. It comes from reading their sources.

## Building and testing

On Linux, with clang, CMake, Ninja and the Windows SDK from xwin:

    bash tools/build.sh           # the mod folder is in build/mod/greeneye-adapter/

| Test | What it runs | Needs |
|---|---|---|
| `tests/e2e.sh` | The built DLL from start to end, with a stand-in game, Kiln and mod | Wine, xwin |
| `tests/hooks.sh` | Where hooks go, `find` and `read`, hot reload | Wine, xwin, clang |
| `tests/uses.sh` | Used-function binding (`src/kiln/uses.*`) with a stand-in function service | Wine, xwin |
| `tests/record_win.sh` | A mod's imports, its code changes and the report file | Wine, xwin |
| `tests/record.sh` | The record, the report, the bridge, `tools/knowledge.py` | clang, Python |

On the Kiln machines these go through `tools/run exec`; the line for it is at the top of each script.

Kiln hands the mods to the adapter because its `native.json` says `"hosts": ["greeneye"]`; that needs Kiln 1.0.
`greeneye/hotreload.enable` in the game folder turns hot reload on; a file named `reload` in a mod's folder reloads it.

## Where things are

- `src/main.cpp`: finds and starts the mods, logs and state files.
- `src/host/`: the loader's API, hooks, hot reload. From Kiln's kiln-greeneye and Greeneye Loader (both MIT).
- `src/kiln/`: Kiln's names for the game's functions, where hooks go, and telling Kiln which functions each mod calls (`uses.*`).
- `src/imports/`: a mod's imports and its own changes of the game's code. `src/record.*`, `src/report/`: the report.
- `src/compat/`: Kiln's shared helpers for hosted loaders. `sdk/`: Kiln's native SDK and instance registry field list (`tools/sync-kiln.sh`).
- `knowledge/`, `docs/TRANSLATION.md`: made by `tools/knowledge.py` from the audit. Change the script, not these files.
