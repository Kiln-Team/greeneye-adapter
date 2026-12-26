# Greeneye Adapter

![Greeneye Adapter: Greeneye's mods, on Kiln. An old stone arch with glowing seams holds a large green eye.](art/banner_1920x480.png)

**Runs [Greeneye's mods](https://github.com/Greeneye0) for Enshrouded on [Kiln](https://github.com/frostdev-ops/kiln), exactly as they are.** The same downloads and the same DLLs. The adapter connects them to Kiln's hooks and registries, so they and your Kiln mods can change the same part of the game side by side.

[How it works](docs/how-it-works.md) · [What each mod does](docs/TRANSLATION.md) · [Building](docs/building.md) · [Changes](CHANGELOG.md) · [Get Kiln](https://frostdev.io/kiln) · [Kiln Discord](https://discord.gg/7pjr8SMTfU)

> **In development, nothing to download yet.** It needs Kiln 1.0, which isn't out. The start of all 11 mods with a part in the player's game is tested against the game's own file, and 7 of them on a real dedicated server. Nobody has played with it yet.

## What it does

- **Loads the mods unchanged.** It speaks the interface of Greeneye Loader 1.2.4, so they need no changes and no new download.
- **Puts their hooks into Kiln's.** When a Kiln mod and a Greeneye mod want the same function of the game, both get their turn in a known order.
- **Gives Kiln the names.** Kiln can tell which mod changed which place, and `kiln/state/greeneye-adapter.json` lists it for each mod.
- **Keeps the input apart.** While a Kiln screen is open, the mods don't see your keys, clicks or controller.
- **Contains a crash at start.** A mod that takes the game down while it starts is skipped the next time, until its DLL changes or you press **Try again**.

Kiln already runs Greeneye's mods through its built-in host, kiln-greeneye. The adapter is an optional replacement for that host and for Greeneye Loader. kiln-greeneye steps aside for it by itself. If Greeneye Loader is in the game folder and has the mods already, the adapter leaves them to it.

## The mods

| Mod | What it is for |
|---|---|
| [Air Time](https://github.com/Greeneye0/air-time-enshrouded) | Unlimited gliding and double jumps, tricks and landings |
| [Continue](https://github.com/Greeneye0/continue-enshrouded) | Back into your last world or server from the main menu |
| [Deshrouded](https://github.com/Greeneye0/deshrouded-enshrouded) | Shroud fog, time limits and fast travel as you like them |
| [Embervale Teleport](https://github.com/Greeneye0/embervale-teleport-enshrouded) | Teleport to a point on the world map |
| [Find](https://github.com/Greeneye0/find-enshrouded) | Search the chests of your base |
| [Greeneye's Autoloot](https://github.com/Greeneye0/greeneyes-autoloot-enshrouded) | Picks up only what you want |
| [HD Map and Minimap](https://github.com/Greeneye0/hd-map-addon-enshrouded) | Aerial pictures on the map |
| [Hollow Halls Progression](https://github.com/Greeneye0/hollow-halls-progression-enshrouded) | Return to the beacons you reached |
| [Quick Deposit](https://github.com/Greeneye0/enshrouded-quick-deposit) | Sorts your backpack into matching chests |
| [Radiance](https://github.com/Greeneye0/radiance-enshrouded) | A light that needs no hands |
| [The Worst Map Mod](https://github.com/Greeneye0/worst-map-mod-enshrouded) | Map markers, filters and a minimap |
| [Town Portals](https://github.com/Greeneye0/town-portals-enshrouded) | A portal home and back |

Which versions were checked, and what every feature does in the game: [docs/TRANSLATION.md](docs/TRANSLATION.md).

## What it doesn't do

- It doesn't change what a mod does. What a mod calls, writes or draws in the game by itself, it still does by itself.
- It doesn't keep what mods read from the game, what they pass to its functions, or anything you type.
- It doesn't fix a mod after a game update. The mods find their places in the game with their own patterns, so they still need their own updates.
- It doesn't see a code change a mod makes through a Windows function it looked up while running (`GetProcAddress`).

## Something doesn't work?

Please [tell us here](https://github.com/frostdev-ops/greeneye-adapter/issues) first, not Greeneye. If the same mod works with Greeneye Loader, the fault is ours.

## Credits

The mods and Greeneye Loader are made by **[Greeneye](https://github.com/Greeneye0)**. The part of the adapter that speaks the loader's interface is ported from [Greeneye Loader](https://github.com/Greeneye0/greeneye-loader-enshrouded) (MIT, [license](licenses/GreeneyeLoader-LICENSE.txt)). The rest comes from [Kiln](https://github.com/frostdev-ops/kiln) and is [MIT](LICENSE) too. Other software in it: [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
