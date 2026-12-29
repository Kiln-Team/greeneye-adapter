# What each Greeneye mod does, and what of it goes through Kiln

This page describes the released mods from their source code. Nothing here has been tried in the running game yet.
Edit the inputs to `tools/knowledge.py` to update this page.

The adapter asks Kiln to install hooks and wrap named calls. This lets several mods share a function. A mod still decides what to call, write and draw. Where Kiln cannot install a hook, the adapter can use a jump like Greeneye Loader's. “Noted with Kiln” means that Kiln's Gate records the place and the mod's name.

For each started mod the adapter uses a list of functions found in its source. It asks Kiln to prepare each of them in the mod's name on the appropriate tick (`prepare_call`), so Kiln knows who uses it. When the mod writes an instance field directly, the adapter declares that field to Kiln (`declare_in_place`). A declaration describes a possible write.

Kiln can send hidden chat lines that reach the server unchanged. The mod still handles the replies. See the [input and chat notes](how-it-works.md#keyboard-and-mouse) for the exceptions.

## All mods together

This table counts entries in the original audit. One entry may cover several places. The feature lists below also include calls and hooks found in later source checks. The adapter reports the places it found at startup in `kiln/state/greeneye-adapter.json`.

| What the mods do | What becomes of it | Entries |
|---|---|---|
| Run their code around a function of the game | See the places below. Kiln knows the function by name in 82 entries | 87 |
| Take over single calls of the game | See the places below | 78 |
| Change the game's code themselves | Stays, noted with Kiln | 10 |
| Call the game's functions themselves | Kiln has names for 113 entries | 117 |
| Write the game's data themselves, some of it for one moment only | 12 entries write values that Kiln's registries have too | 50 |

30 more entries are left out: not the game's own code or data in a released mod, but 12 between two mods or to Windows and Steam, 9 that say how others are done or do them a second way, 6 for developers' builds, 3 about the mod's own things.

These places were counted when the 12 mods with a part in the player's game started together over the game's own file, without the game running:

| What becomes of a place a mod hooks or redirects | Places |
|---|---|
| A Kiln hook on a function Kiln knows by name | 119 |
| A Kiln wrapper on one call that Kiln has a name for | 163 |
| A Kiln hook on an address Kiln has no name for | 9 |
| A Kiln hook in another DLL, such as the one for controllers | 16 |
| The call leads to the mod, as with Greeneye Loader, noted with Kiln | 0 |
| Greeneye's own jump where Kiln can't hook, noted with Kiln | 1 |

The adapter cannot track every Windows function a mod looks up at runtime. Code changes made through those functions may be missing from the report.

The tables omit routine settings, key bindings, startup and reload steps.

## What several mods share

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Its panel looks like the game's Settings screen (Air Time, Deshrouded, Radiance - Player Light Source) |  | Writes key hints. |
| Makes the game do what its menus would (send chat, move items, open screens) (Continue, Embervale Teleport, Greeneye's Autoloot, Hollow Halls Progression, Radiance - Player Light Source) |  | Uses 1 function of the game. |
| Its client and server parts talk over hidden chat lines, also with text chat off (Deshrouded, Radiance - Player Light Source) | Hook on `chat.chatLogAdd`, `net.serverReceive`. | Writes the text chat switch. Uses 1 function of the game. |

## Air Time 1.0.3

`air-time`, in the game

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| A shockwave knocks enemies back when you land like a hero |  | The mod's companion plays the effect and the explosion through Kiln's own service. |
| Jump again in the air, call an updraft twice and skip the roll after a braced landing | Takes over calls of `abilities.abilityTest`, `abilities.startSequence`, `abilities.triggerSequence`, `players.jumpStep`, `skills.isUnlocked`. 1 place without a name in Kiln. | Uses 1 function of the game. |
| Stamina and mana never run out while gliding or air jumping |  | Writes stamina and mana. Uses 1 function of the game. Kiln's registry shows it as `playerState.attributes.stamina`, `playerState.attributes.mana`. |
| The next flight starts with all your air jumps and updrafts again |  | Writes jump state. Kiln's registry shows it as `playerState.airJumpsUsed`, `playerState.updraftUsed`. |
| A longer countdown above the world border | Hook on `players.outsideZoneTick`. Takes over calls of `world.iterNext`. | Writes the countdown. Kiln's registry shows it as `playerState.outsideCountdown`. |
| Dive, steer tighter, glide slower, boost, loop and hover, with the speed reaching your character | Takes over calls of `combat.actorStateTest`, `content.itemRegistryFind`, `players.terminalFallSpeed`, `world.iterNext`. Hook on `creatureFlight.flyingStep`, `rules.glideStep`. | Writes velocity. Uses 5 functions of the game. Kiln's registry shows it as `playerState.velocity.x`, `playerState.velocity.y`, `playerState.velocity.z`. |
| No fall damage | Takes over calls of `world.iterNext`. | Writes pending fall damage. Kiln's registry shows it as `playerState.pendingFallDamage`. |
| The camera, the glider wing, your body and your gear move along with the tricks | Takes over calls of `camera.transform`, `render.sceneInstanceTransform`, `render.skeletonSubmit`. Hook on `players.equipmentVisibility`. | Writes camera position. Kiln's registry shows it as `localCamera.position.x`, `localCamera.position.y`, `localCamera.position.z`. |
| Knows where you are and when you land |  | Uses 1 function of the game. |
| Fast travel while gliding, hanging still in the air while the spell plays | Takes over calls of `combat.actorStateTest`. Hook on `players.travelRefusal`. | Writes velocity. Kiln's registry shows it as `playerState.velocity.x`, `playerState.velocity.y`, `playerState.velocity.z`. |
| Aim a dive at the ground, a building or an object and let it fly you there | Hook on `vfx.fxUpdate`. | Writes steering. Uses 2 functions of the game. Kiln has no field for the player's steering input. |
| Mining cursor and spray effects from the game, and the glide hotbar hidden | Hook on `ui.playStateUi`. | Uses 6 functions of the game. |
| A settings panel in the game's look, with key hints, previews and the controller | Takes over calls of `ui.hintRow`. | Uses 11 functions of the game. |

Without touching the game's code or data:

- Your hero shouts and the air roars
- Tells the map mod you are gliding and keeps the flight through a reload

## Continue 1.3.13

`continue`, in the game

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| CONTINUE on the main menu, with the server or world it resumes underneath | Takes over calls of `ui.mainMenuEntry`. | Uses 3 functions of the game. |
| A CONTINUE tile on the Play Selection screen | Takes over calls of `ui.focusGroupBegin`, `ui.frameSetSize`, `ui.uiScopeOpen`. | Uses 6 functions of the game. |
| Remembers the last server or world you played | Hook on `ui.pregameCommand`, `ui.startWorld`. |  |
| Joins your last server, typing its saved password for you |  | Writes the menu's commands. Uses 3 functions of the game. The game's menu takes them no other way. The password is never in the adapter's log or report. |
| Loads your last world, hosted for the same people as before |  | Writes the menu's commands and the game's Session Mode setting. Kiln's Client.Sessions starts a world too, but does not say who may join. |
| Its words in your language; it sees when the game's error window opens | Hook on `ui.errorWindow`. | Uses 2 functions of the game. |

Without touching the game's code or data:

- Asks a saved server for its name before joining

## Deshrouded 1.1.0

`deshrouded`, in the game and on the server

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Unlimited time in the Shroud |  | Changes the game's code in `rules.fogResistanceUpdate`. Kiln has its own way to do this: `playerState.rules.shroudFreeze`. |
| Fast travel and building inside the Shroud | Hook on `players.travelRefusal`, `world.shroudClear`. | Kiln has its own way to do this: `playerState.rules.ignoreShroud`. |
| Knows whether the world runs on this computer or on a server, and asks the host what it may do | Hook on `world.serverCursorSystem`. |  |
| The Shroud timer hides while it is full, and a full timer shows the infinity sign | Takes over calls of `ui.hudShroudTimer`. Hook on `ui.nativeTextLine`. |  |
| Thins the Shroud's fog, its white walls and the clouds round Shroud Roots | Takes over calls of `render.instanceStage`. | Writes fog. Uses 1 function of the game. Kiln's fog fields don't fade by distance from the camera as this does, and the clouds have no field. Kiln's registry shows it as `fog.barrier.dangerous`, `fog.barrier.deadly`. |
| The Shroud of a destroyed root stays gone, its own patch or the whole area round it | Takes over calls of `build.tilePoll`, `world.shroudSet`, `world.shroudUpdate`. Hook on `build.voxelWorldUpdate`, `saves.checkHeader`, `saves.start`. | Writes the Shroud. Uses 2 functions of the game. Kiln's ShroudPatches keeps one root's own patch clear, not the whole area round it. |
| The World Map and the minimap show the cleared areas without Shroud | Takes over calls of `ui.mapPictureCopy`, `ui.mapPicture`. |  |
| No Shroud at all also hides the text under the timer and silences the Shroud's sounds | Takes over calls of `ui.hudShroudMessage`, `ui.playSoundPaused`, `ui.playSound`. |  |
| A menu in the game's look, opened with a key, that keeps the mouse and keys | Hook on `ui.playStateUi`. | Writes key hints. Uses 18 functions of the game. |

Without touching the game's code or data:

- Shares its Shroud settings with the map mod

## Embervale Teleport 1.1.18

`map-teleport`, in the game and on the server

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Hold on the world map to teleport where you point, at a pin or your grave, also with a controller | Hook on `ui.mapInput`. |  |
| The map stays still while you hold |  | Writes the map's hold. Uses 1 function of the game. Kiln has no field for the map's hold. |
| A hold ring, countdown and arrival notices in the game's look, with a portrait, in your language | Hook on `ui.commandLoop`, `ui.playStateUi`. | Uses 14 functions of the game. |
| Asks the host to teleport you on someone else's server, also with text chat off |  | Writes the text chat switch. Uses 1 function of the game. |
| The game's own teleport cast, also where the game forbids travel, in the air and under water | Hook on `players.travelRefusal`. Takes over calls inside `world.playerSystem`. | Writes the teleport cast. Kiln has no call that starts a player's teleport. |
| You arrive on solid ground | Hook on `chat.chatLogAdd`, `net.serverReceive`, `queries.resetBoundsSet`. Takes over calls inside `world.guardedTeleportUpdate`. | Writes the teleport target. Uses 5 functions of the game. Kiln's teleport moves a player at once, this waits for the ground and can bring you back. |
| Stays under the world's ceiling and knows the ground far away | Hook on `world.groundQuery`. |  |
| No fall damage and a slower fall while you travel, and your glider afterwards | Takes over calls inside `players.fallDamage`, `players.fallDetection`, `players.glider`, `players.gravity`, `players.motion`. | Writes fall damage, falling speed and the glider. Kiln's registry shows it as `playerState.pendingFallDamage`, `playerState.gliderBlocked`, `playerState.velocity.y`. |

Without touching the game's code or data:

- Works with the map mod's pins, levels and live view

## Quick Deposit 1.3.36

`quick-deposit`, in the game and on the server

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Knows the chests and items of the game | Hook on `content.itemRegistryFind`. Takes over calls of `world.iterBegin`. |  |
| Sort twice to deposit your stacks into every chest of the base, keeping what you marked | Hook on `items.areaDeposit`, `items.quickStack`, `ui.commandLoop`, `ui.dispatchCommand`, `ui.itemSlotDraw`. Takes over calls of `world.collectEvents`, `world.entityRecord`. | Writes item counts. Uses 6 functions of the game. The marked amounts are hidden from the game's own deposit for that one step. Kiln's registry shows it as `inventoryState.slots`. |
| Works on other people's servers over hidden chat lines, also with text chat off | Hook on `chat.chatLogAdd`, `net.serverReceive`. Takes over calls of `gameplay.emitEvent`. | Writes the text chat switch. Uses 1 function of the game. |
| Knows which player you are, your base and its chests and item names |  | Uses 1 function of the game. |
| Lock items with a key so they are never deposited, with a teal frame on them | Hook on `ui.drawImageColour`. | Uses 1 function of the game. |
| A deposit report in your chat |  | Uses 1 function of the game. |
| Chests that got items glow green, even through walls | Takes over calls of `render.outlineColour`, `world.iterNext`. Hook on `ui.spatialHud`. | Uses 4 functions of the game. |
| Key hints in the game's hint bar | Hook on `ui.actionHint`, `ui.actionHints`. |  |

Without touching the game's code or data:

- Kept items are saved per character
- A voice line when you lock an item, and hot reload keeps what was learned

## Find - Base Storage Search 1.2.30

`find`, in the game

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Knows the game's items, their pictures and the recipes you have | Hook on `content.itemRegistryFind`, `ui.commandLoop`, `ui.image`. Takes over calls of `world.iterBegin`. |  |
| Shift+F opens a search box with suggestions, in your language | Takes over calls of `chat.textInputState`, `ui.nativeTextLine`. Hook on `ui.playStateUi`. 1 place without a name in Kiln. | Uses 13 functions of the game. |
| Typing and the mouse go to the search box, not the game |  | Writes typing state and mouse speed. Kiln has no field for the text box's state or the mouse speed. |
| Also searches from the Skills page | Hook on `skills.treePage`. Takes over calls of `ui.actionHint`, `ui.actionHints`. | Uses 3 functions of the game. |
| Found chests glow, show through walls and on a compass strip | Takes over calls of `render.instanceStage`, `world.iterNext`. Hook on `render.outlineColour`, `ui.spatialHud`. 1 place without a name in Kiln. | Uses 8 functions of the game. |
| Found items light up in chests, windows, crafting and on their icons | Hook on `ui.chestWindow`, `ui.drawImageColour`, `ui.itemIcon`, `ui.itemSlotDraw`. | Uses 4 functions of the game. |
| Marks sit under the map mod's minimap, and the map mod can pin and borrow the search |  | Writes draw order. |
| Knows your base, what is in every chest and what you have unlocked |  | Uses 3 functions of the game. |
| In a fight and outside your bases the shortcut stays the game's, with a short line on screen |  | Uses 1 function of the game. |

## Greeneye's Autoloot 1.5.1

`auto-loot`, in the game and on the server

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Loots corpses, chests, plants and objects around you by itself | Hook on `items.areaLootSystem`. | Uses 6 functions of the game. |
| Reaches further and picks items up at once |  | Changes the game's code. The game has no setting for reach or instant pickup. |
| Checks your pickup key and auto-collect setting before filtering loose loot and corpses | Takes over calls of `items.lootSourceInventory`, `world.spatialQuery`. | Uses 1 function of the game. |
| Salvages looted gear by itself | 1 place without a name in Kiln. | Writes salvage requests. Kiln has no call that asks the game to salvage for a player. |
| Exchanges commands, answers and per-player lists over chat on other people's servers | Hook on `chat.chatLogAdd`, `net.serverReceive`. | Uses 2 functions of the game. |
| Knows every item's name, category, rarity and level | Hook on `content.itemRegistryFind`. |  |
| A window in the game's look (Shift+L) with news of what was salvaged or left | Takes over calls of `chat.textInputState`. Hook on `ui.commandLoop`, `ui.playStateUi`. | Writes typing state and key hints. Uses 24 functions of the game. |
| Marks items and shows the shortcut to change the list | Hook on `ui.actionHint`, `ui.actionHints`, `ui.drawImageColour`, `ui.itemSlotDraw`. |  |
| The mouse does not turn the camera while the window is open |  | Writes mouse speed. Kiln has no field for the mouse speed. |
| A ring shows the pickup radius on the ground |  | Uses 6 functions of the game. |
| The loot window says why something was left | Takes over calls of `ui.frameEnd`, `ui.itemView`. | Uses 1 function of the game. |

## HD Map and Minimap 1.4.1

`hd-map`, in the game

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Draws the World Map with The Worst Map Mod's own code, so without that mod it uses the same places in the game | Hook on `chat.chatLogAdd`, `markers.mapIconDraw`, `markers.mapName`, `markers.mapPinDraw`, `markers.mapPlateDraw`, `markers.mapPlayers`, `markers.typeRecord`, `pins.create`, `pins.remove`, `render.brickFocus`, `render.passRecord`, `render.pipelineShaderCreate`, `render.sceneMesher`, `render.sceneTick`, `render.shaderModuleCreate`, `render.veinProcess`, `render.viewDestroy`, `rules.fogDiscover`, `ui.actionHint`, `ui.actionHints`, `ui.mapFilterMenu`, `ui.mapInput`, `ui.mapMarkerMenu`, `ui.mapRebuildMarkers`, `ui.menuButton`, `ui.menuWindow`, `ui.playStateUi`, `ui.registryDestroy`. |  |

Without touching the game's code or data:

- Sharper map pictures, switched in Kiln
- Steps aside when The Worst Map Mod is installed and shares its settings

## Hollow Halls Progression 1.0.11

`hollow-halls-progression`, in the game and on the server

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Travel to a Return Beacon you reached, from the world map | Hook on `ui.mapMarkerMenu`, `ui.menuButton`. | Uses 1 function of the game. |
| A loading screen and notices in the game's look, with a picture of the hall, in your language | Hook on `ui.commandLoop`, `ui.playStateUi`. | Uses 14 functions of the game. |
| Asks the host and travels over hidden chat lines, also with text chat off | Hook on `chat.chatLogAdd`. | Writes the text chat switch. Uses 1 function of the game. |
| The host records reached beacons and finished halls per account | Hook on `net.serverReceive`. Takes over calls inside `world.playerSystem`. | Uses 3 functions of the game. |
| Moves you there with the game's own teleport once the ground has loaded | Takes over calls inside `world.guardedTeleportUpdate`. | Writes the teleport target. Uses 4 functions of the game. Kiln's teleport moves a player at once, this waits for the ground. |

Without touching the game's code or data:

- A warning before the game's hit pool fills up

## Radiance - Player Light Source 1.3.2

`radiance`, in the game

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| A light on your character and on other players | Takes over calls of `players.isLocalPlayer`, `render.instanceStage`, `world.iterNext`. | Uses 4 functions of the game. |
| A settings panel in the game's look that keeps the mouse and keys | Hook on `ui.playStateUi`. | Writes key hints. Uses 18 functions of the game. |

Without touching the game's code or data:

- The wide light rests while you glide, and turns on at dusk
- Uses the game's light-only effects without crashing on one that isn't loaded
- The map mod's live view can ask for fill lights and a spark
- Players with the mod see each other's light, without a server mod

## Town Portals 2.0.15

`town-portal`, in the game and on the server

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| T opens a portal home. You travel when the other side has loaded | Takes over calls inside `world.guardedTeleportUpdate`, `world.playerSystem`. | Writes the teleport target. Uses 8 functions of the game. Kiln's teleport moves a player at once, this waits for the far side. |
| Portals and travel are shared between players, also with text chat off | Hook on `chat.chatLogAdd`, `world.observerList`. | Uses 1 function of the game. |
| The area round a portal end stays loaded and alive | Hook on `net.serverReceive`, `world.despawnGather`, `world.groundQuery`, `world.sceneCellUnload`. | Writes streaming around portals. Kiln has no field for what a player's surroundings are. |
| Water flows through a portal | Hook on `queries.waterServerUpdate`. | Uses 3 functions of the game. |
| You cast with your own animation | 2 places without a name in Kiln. | Uses 1 function of the game and some without a name in Kiln. |
| Prompts and names in the game's look and words, with the keys and volume you set in the game | Hook on `ui.commandLoop`, `ui.playStateUi`. | Uses 18 functions of the game. |
| Sounds and voice lines near portals |  | Uses 3 functions of the game. |
| Look through a portal at the live far side | Hook on `render.mipSolver`, `render.pipelineShaderCreate`, `render.projectionDescription`, `render.projectionMatrix`, `render.renderScale`, `render.sceneBind`, `render.sceneCreate`, `render.sceneTick`, `render.viewCreate`, `render.viewDestroy`, `render.view`. 5 places without a name in Kiln. | Uses 38 functions of the game and some without a name in Kiln. |
| The portal surface, its light and stored pictures drawn with the mod's own shaders |  | Uses 4 functions of the game. |

Without touching the game's code or data:

- The view from home is kept on disk; other mods can show the portals; settings in Kiln

## The Worst Map Mod 1.5.5

`unlock-map-markers`, in the game

| What it does | Its code in the game | What it does to the game itself |
|---|---|---|
| Hidden markers on the map, real places keep their icons, chest and locked-travel marker types | Hook on `markers.mapIconDraw`, `markers.mapName`, `markers.mapPinDraw`, `markers.mapPlateDraw`, `markers.typeRecord`, `ui.mapRebuildMarkers`. 1 place without a name in Kiln. | Changes the game's code in `markers.replicateHiddenTest`. Writes map markers. Kiln's map markers can do only some of this. |
| A Map Key and filter panel, a marker menu and key hints on the World Map | Hook on `ui.actionHint`, `ui.actionHints`, `ui.mapFilterMenu`, `ui.mapInput`, `ui.mapMarkerMenu`, `ui.menuButton`, `ui.menuWindow`. | Uses 10 functions of the game. |
| Fog of war colour and opacity on the map |  | Changes the game's code in `ui.mapCanvasDraw`. Kiln has no field for the World Map's fog colour. |
| How much of the map you clear as you walk | Hook on `rules.fogDiscover`. | Kiln has its own way to do this: `movement.discoveryRange`. |
| Dungeon maps with floors, held to the hall |  | Changes the game's code. |
| A minimap with clock, weather and contour lines | Hook on `render.pipelineShaderCreate`, `render.shaderModuleCreate`, `ui.playStateUi`. | Writes map view. Uses 2 functions of the game. Kiln's registry shows it as `localMap.zoom`. |
| Player arrows, pings and shared pins with others who have the mod | Hook on `markers.mapPlayers`, `pins.create`, `pins.remove`, `world.playerSystem`. | Writes arrow colours. Uses 1 function of the game. |
| Chat lines of the mod's own protocol stay out of the chat | Hook on `chat.chatLogAdd`. |  |
| Outlines show chests and veins through walls | Takes over calls of `render.instanceStage`, `world.iterNext`. 2 places without a name in Kiln. | Uses 8 functions of the game. |
| Wells and barrels you build show as water | Takes over calls of `world.iterBegin`. |  |
| A live 3D view and base photos at noon and midnight | Takes over calls of `camera.transform`, `render.projectionMatrix`. Hook on `render.brickFocus`, `render.sceneMesher`. | Writes camera and time of day, light reach, haze and dust and mouse and key input. Only while the view or a photo runs. Kiln's registry shows it as `localCamera.position.x`, `localCamera.position.y`, `localCamera.position.z`, `localCamera.fov`. |
| Sharper HD map pictures and vein surfaces | 2 places without a name in Kiln. | Changes the game's code. Uses 19 functions of the game and some without a name in Kiln. |
| The minimap takes the mouse and the controller when you want it |  | Writes mouse speed. Kiln has no field for the mouse speed. |
| Draws its panels with the game's UI toolkit |  | Writes draw order and the map's edge. Uses 25 functions of the game. |
| Asks the server, measures the ground and reads quests, lore and your explored map |  | Uses 3 functions of the game. |

Without touching the game's code or data:

- Works with Teleport, Find, Radiance and others

It finds some of the places it patches by searching the game's code in memory. Where Kiln or the adapter has changed those bytes, it does not find the place and switches that feature off.
