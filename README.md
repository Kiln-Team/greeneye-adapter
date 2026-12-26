# Greeneye Adapter

A Kiln mod that runs Greeneye's mods for Enshrouded as they are, in the game and on a dedicated server. It takes the place of
Greeneye Loader and of kiln-greeneye, the host Kiln brings along for these mods.

**In development.** It needs Kiln 1.0. Nothing here has been tried in the running game yet.

## What it does

- Starts the mods in `<game>/greeneye/<mod>/` and those in Kiln's profile, by the same rules as kiln-greeneye.
- Puts their hooks into Kiln's own wherever Kiln can hook the place, so Kiln mods and Greeneye mods can work on the same
  function of the game. Where it can't, the mod gets the jump Greeneye Loader would have written.
- Takes a single call a mod redirects through Kiln's wrapper on that call, where Kiln has a name for it.
- Uses the source audit to tell Kiln which game functions a started mod calls. It asks Kiln to prepare the
  advanced and service functions on the right tick. The report lists internal functions without asking Kiln to log them.
- Declares the fields a mod writes directly when Kiln has an instance field for them. These include stamina, mana,
  velocity, jump and updraft state, the world border countdown, pending fall damage and the glider block.
  The list also covers inventory slots, map zoom, camera position and field of view.
- Tells Kiln which mod changed which place in the game's code, also when the mod did it by itself.
- Writes each mod's start down for Kiln's crash guard, as kiln-greeneye does: a mod that took the game down while it
  started is skipped until its DLL changes or "Try again" on the Mods page.
- Writes down what each mod does (see "The report").

### Keyboard and mouse

When a Kiln screen takes input, the adapter hides typing, new key presses, clicks, scrolling and mouse movement from
Greeneye mods. A mod can still read the pointer position. If the mod saw a press, it also gets the release.
When chat, the wheel or a Kiln text field takes just the keyboard, the mouse still works in mods.
A shared panel that takes only the mouse or controller can still pass that input to mods.

### Controllers

While Kiln takes input, mods see a connected controller at rest. Kiln can still read the real buttons and sticks.
Buttons held through the menu stay hidden from mods until you release them. This also applies to XInput triggers.
Mods keep their own shortcuts and decide which buttons to hide from the game during play.

### Hidden chat lines

Some mods use invisible chat messages to talk to the server. The adapter asks Kiln to send an outgoing line
when Kiln can carry it unchanged. If Kiln refuses it or the queue stalls, the mod keeps its own way of sending.
The Worst Map Mod sends shared pins itself to keep them in order. Mods still read their own replies.
Ordinary chat passes through unchanged.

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
| `state/greeneye-adapter.json` | Hooks, redirected calls, code changes and failed lookups per mod. It also lists the audited calls that Kiln accepted, refused or skipped and gives the reason for a refusal or skip |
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
| `tests/keys.sh` | Key presses, clicks, typing and window messages | Wine, xwin |
| `tests/pad.sh` | Controller input with stand-in devices | Wine, xwin |
| `tests/lines.sh` | Hidden chat routing, unchanged messages and fallback | Wine, xwin, clang with ASan and UBSan |
| `tests/uses.sh` | Used-function binding (`src/kiln/uses.*`) with a stand-in function service | Wine, xwin |
| `tests/record_win.sh` | A mod's imports, its code changes and the report file | Wine, xwin |
| `tests/record.sh` | The record, the report, the bridge, `tools/knowledge.py` | clang, Python |

On the Kiln machines run these through `tools/run exec`. For the startup rehearsal, `bash tools/rehearsal_run.sh`
packages the client releases and starts a Wine job through the same runner. Use `ONLY=continue` or a comma-separated
list of mod IDs for a smaller job. It checks startup and reload against the client file without running game code.

Kiln hands the mods to the adapter because its `native.json` says `"hosts": ["greeneye"]`; that needs Kiln 1.0.
`greeneye/hotreload.enable` in the game folder turns hot reload on; a file named `reload` in a mod's folder reloads it.
After a hot reload Greeneye's Autoloot 1.4.2 collects nothing until the game is restarted: it takes its own earlier code change
for a changed game. Greeneye Loader's source says the same happens there.

## Where things are

- `src/main.cpp`: finds and starts the mods, logs and state files.
- `src/host/`: the loader's API, hooks, hot reload. From Kiln's kiln-greeneye and Greeneye Loader (both MIT).
- `src/kiln/`: Kiln's names for the game's functions, where hooks go, and telling Kiln which functions each mod calls (`uses.*`).
- `src/input/` handles keyboard, mouse and controller input. `src/chat/` routes hidden lines.
- `src/imports/`: a mod's imports and its own changes of the game's code. `src/record.*`, `src/report/`: the report.
- `src/compat/`: Kiln's shared helpers for hosted loaders. `sdk/`: Kiln's native SDK and instance registry field list (`tools/sync-kiln.sh`).
- `knowledge/`, `docs/TRANSLATION.md`: made by `tools/knowledge.py` from the audit. Change the script, not these files.
