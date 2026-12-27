# How it works

A Greeneye mod is a DLL with one entry point, `GreeneyeModStart(host)`. The loader hands it a table of functions: find a place in the game's code, hook a function, redirect one call, write a log line. Greeneye Loader answers those by changing the game's code itself. The adapter answers the same table by asking Kiln.

```mermaid
flowchart LR
    M["Greeneye mod<br>(unchanged DLL)"] -->|"find, hook, redirectCall"| A["Greeneye Adapter"]
    A -->|"named functions and calls"| K["Kiln<br>hooks, registries, gate"]
    C["Kiln mods"] --> K
    K --> G["Enshrouded"]
```

## From an address to a name

A mod finds its place with a byte pattern and gets an address. The adapter looks that address up in Kiln's list of the game's functions, and from there on the place has a name:

| The mod asks for | The adapter does |
|---|---|
| `hook` on a function Kiln lists, such as `ui.playStateUi` | Wraps that function in Kiln (`kiln.gate.functions` `wrap`) |
| `redirectCall` on a call Kiln has a name for, such as `players.useInteraction#useEvent` | Wraps that one call (`wrap_call`) |
| `hook` on an address Kiln has no name for | A plain Kiln hook on the address (`kiln.hooks` `raw_detour`) |
| `hook` in another DLL, such as the one for controllers | A Kiln hook there (`open_module`, then `raw_detour`) |
| Something Kiln can't take | The jump Greeneye Loader would have written, and a note to Kiln about it |

[How many places go which way](TRANSLATION.md#all-mods-together) is counted by a test that starts the real mods.

All hooks on one function form a chain, whoever made them. A detour still gets its "original" to call on, as with Greeneye Loader. It leads to the next mod in the chain and in the end to the game.

## What Kiln hears about

- **Functions a mod calls.** The adapter has a list per mod, made from its source. Kiln prepares each of them in the mod's name on the right tick (`prepare_call`), so `kiln/state/hooks.json` lists the mod as a user of it. Kiln's log names the first eight per mod and counts the rest.
- **Values a mod writes.** Where a mod writes something Kiln has a field for, such as stamina, velocity, the map's zoom or an inventory slot, the adapter declares that field (`declare_in_place`). The write stays the mod's own.
- **Code a mod changes by itself.** The adapter sits in the mod's import table (`VirtualProtect`, `WriteProcessMemory` and others) and writes down who changed what.
- **The start.** Each start is noted for Kiln's crash guard, as kiln-greeneye does it.

## Keyboard and mouse

When a Kiln screen takes input, the adapter hides typing, new key presses, clicks, scrolling and mouse movement from the mods. A mod can still read the pointer position. If the mod saw a press, it also gets the release. When chat, the wheel or a Kiln text field takes just the keyboard, the mouse still works in mods. A shared panel that takes only the mouse or controller can still pass that input to mods.

## Controllers

While Kiln takes input, mods see a connected controller at rest. Kiln can still read the real buttons and sticks. Buttons held through the menu stay hidden from mods until you release them. This also applies to XInput triggers. Mods keep their own shortcuts and decide which buttons to hide from the game during play.

## Hidden chat lines

Some mods use invisible chat messages to talk to the server. The adapter asks Kiln to send an outgoing line when Kiln can carry it unchanged. If Kiln refuses it or the queue stalls, the mod keeps its own way of sending. The Worst Map Mod sends shared pins itself to keep them in order. Mods still read their own replies. Ordinary chat passes through unchanged.

## Where mods lie and who loads them

The adapter starts the mods in `<game>/greeneye/<mod>/` and those in Kiln's profile, by the same rules as kiln-greeneye. Its `native.json` says `"hosts": ["greeneye"]`, and Kiln 1.0 hands the mods to it for that. If Greeneye Loader has the mods already, the adapter says so and does nothing.

`greeneye/hotreload.enable` in the game folder turns hot reload on; a file named `reload` in a mod's folder reloads it. After a hot reload Greeneye's Autoloot 1.5.0 collects nothing until the game is restarted: it takes its own earlier code change for a changed game. Going by its source, the same happens with Greeneye Loader.

## The report

| File in `<game>/kiln/` | What is in it |
|---|---|
| `state/greeneye-adapter.json` | Hooks, redirected calls, code changes and failed lookups per mod, and the calls Kiln accepted, refused or skipped, with the reason |
| `state/greeneye.json` | Which mods run, and why one doesn't. The same file kiln-greeneye writes, for the launcher and the Mods page |
| `logs/greeneye-loader.log` | The adapter's and the mods' lines, also in Kiln's own log |

`<game>/greeneye/hooks.txt` is Greeneye Loader's list of the places patched for the mods, and what was there before. The adapter writes it too. A line a mod writes to its log goes into the log as it is.
