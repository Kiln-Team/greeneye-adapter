# What each Greeneye mod does, in Kiln's words

Made by `tools/knowledge.py` from the audit of the mods' sources. Do not edit by hand.

**A mod's direct call of a game function by address is the mod calling the game itself (Kiln knows the function's name, it does not run the call). An in-place write of a field is the mod's own write even when the field is in a Kiln registry.**

The adapter changes which way a mod's code reaches the game where Kiln has a way, and nothing about what the mod does. A function the mod gets through `GetProcAddress` itself (for example `VirtualProtect`) is not seen.

## The sum

Counted by the places in the audit's rows (the shared files' rows once); what a running game does per mod is in `state/greeneye-adapter.json`.

| What the adapter does with it | Places |
|---|---|
| Hooks on functions Kiln lists: a wrapper on the function (a link in Kiln's hook chain on a Kiln without wrap) | 108 |
| Single calls that become a hook on the whole function (only where that call is the only one) | 9 |
| Hooks on places Kiln has no name for: Kiln's hook chain, or the mod's own jump inside a function | 24 |
| Single calls that stay one redirected call in the game's code, recorded in Kiln's Gate | 83 |
| Code the mod changes itself: stays a patch, recorded in Kiln's Gate | 20 |
| The mod's own calls of the game's functions (Kiln names 187 of them) | 204 |
| Fields the mod writes itself, in a Kiln registry | 2 |
| Fields the mod writes itself that no Kiln registry has | 51 |

Writes stay in place because a mod writes inside the step that needs them; Kiln does not take a mod's own write over.

## Air Time 1.0.3 (`air-time`, client)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Finds the places in the game it works on and checks them after a game update | — | — |
| Settings, keys and an on/off switch in the mod's file and in Kiln | — | — |
| A shockwave knocks enemies back when you land like a hero | — | its own calls of the game; 1 place Kiln has no name for; the mod's companion plays the effect and the explosion through Kiln's own service |
| Jump again in the air, call an updraft twice and skip the roll after a braced landing | redirects one call of `abilities.abilityTest`, `abilities.startSequence`, `abilities.triggerSequence`, `players.jumpStep`, `skills.isUnlocked` | 1 place Kiln has no name for |
| Stamina and mana never run out while gliding or air jumping | field `playerState.attributes.stamina`; field `playerState.attributes.mana` | writes stamina and mana itself |
| The next flight starts with all your air jumps and updrafts again | — | writes jump state itself; Kiln has no field for the jump counter and the updraft flag |
| A longer countdown above the world border and one look at every player per tick | one call turned into a hook on the function `players.outsideZoneTick`; redirects one call of `world.iterNext`; uses `world.playerSystem` | — |
| Dive, steer tighter, glide slower, boost, loop and hover, with the speed reaching your character | redirects one call of `combat.actorStateTest`, `content.itemRegistryFind`, `players.terminalFallSpeed`, `world.iterNext`; one call turned into a hook on the function `creatureFlight.flyingStep`, `rules.glideStep`; uses `combat.addToAttribute`, `creatureFlight.writeVelocity`, `players.buttonHeld`, `players.gravity`, `players.motion`, `players.writeAttributes`, `players.writeMotion` | writes velocity itself; Kiln has no field for a character's flight speed |
| No fall damage | redirects one call of `world.iterNext`; uses `players.fallDamage` | — |
| The camera, the glider wing, your body and your gear move along with the tricks | redirects one call of `camera.transform`, `render.skeletonSubmit`; one call turned into a hook on the function `players.equipmentVisibility` | 1 place Kiln has no name for |
| Knows where you are and when you land | reads what `localPlayer.entity` holds | — |
| Fast travel while gliding, hanging still in the air while the spell plays | redirects one call of `combat.actorStateTest`, `players.travelRefusal` | writes velocity itself |
| Aim a dive at the ground, a building or an object and let it fly you there | calls `queries.voxelRay`, `world.physicsRay`; one call turned into a hook on the function `vfx.fxUpdate` | its own calls of the game; writes steering itself; Kiln has no field for the player's steering input |
| Mining cursor and spray effects from the game, and the glide hotbar hidden | wraps `ui.playStateUi`; calls `vfx.fxLookup`, `vfx.fxPlay`; uses `vfx.destroyInstance`, `vfx.fxMove`, `vfx.setSettings` | its own calls of the game |
| A settings panel in the game's look, with key hints, previews and the controller | reads what `localUi.detailsOpen` holds; redirects one call of `ui.hintRow`; uses `ui.bindingRow`, `ui.button`, `ui.createDynamicTexture`, `ui.fancyBox`, `ui.fillWidget`, `ui.hintDivider`, `ui.hintStyleInit`, `ui.image`, `ui.locaText`, `ui.nineSlice`, `ui.slider` | draws its own panels and marks; its own graphics work |
| Your hero shouts and the air roars | — | — |
| Tells the map mod you are gliding and keeps the flight through a reload | — | its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Its panel looks like the game's Settings screen; Follows the keys and buttons you set in the game; Button tips drawn like the game's own.

## Continue 1.3.12 (`continue`, client)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Starts once, alone or under a loader | — | its own files |
| Settings and switch in Kiln's launcher and pause menu | — | — |
| Finds the places in the game it needs | — | — |
| CONTINUE on the main menu, with the server or world it resumes underneath | calls `ui.mainMenuEntry`, `ui.nativeTextDraw`, `ui.nativeTextLine`; redirects one call of `ui.mainMenuEntry` | its own calls of the game; writes the game's data itself |
| A CONTINUE tile on the Play Selection screen | redirects one call of `ui.focusGroupBegin`, `ui.frameSetSize`, `ui.uiScopeOpen`; calls `ui.frameEnd`, `ui.frameSetSize`, `ui.playSelectTile`, `ui.playSelectTileTexts`, `ui.uiScopeClose`, `ui.uiScopeOpen` | its own calls of the game |
| Remembers the last server or world you played | wraps `ui.pregameCommand`, `ui.startWorld` | its own files |
| Joins your last server, typing its saved password for you | calls `ui.closeServerBrowser`, `ui.joinServer`, `ui.pushTextCommand` | its own calls of the game; writes the menu's commands itself; the game's menu takes these commands only this way; the password never goes through the adapter's log or report |
| Loads your last world | — | writes the menu's commands itself; Kiln has no name for starting a world from the menu |
| Its words in your language, and the game's error window answered for a local test bridge | calls `ui.errorRespond`, `ui.locaText`; wraps `ui.errorWindow` | its own calls of the game; 1 place Kiln has no name for |
| Asks a saved server for its name before joining | — | its own messages; its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Makes the game do what its menus would (send chat, move items, open screens).

## Deshrouded 1.0.7 (`deshrouded`, both)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Starts on the game and on a server and can reload while the game runs | — | its own threads |
| Settings, keys and an on/off switch in the mod's file and in Kiln | — | — |
| Unlimited time in the Shroud | Kiln has the same: `playerState.rules.shroudFreeze`; changes code of `rules.fogResistanceUpdate` | changes the game's code itself |
| Fast travel and building inside the Shroud | Kiln has the same: `playerState.rules.ignoreShroud`; redirects one call of `players.travelRefusal`; one call turned into a hook on the function `world.shroudClear` | — |
| Knows whether the world runs on this computer or on a server, and asks the host what it may do | wraps `world.serverCursorSystem` | its own messages |
| The Shroud timer hides while it is full, and a full timer shows the infinity sign | redirects one call of `ui.hudShroudTimer`; wraps `ui.nativeTextLine` | — |
| Thins the Shroud's fog, its white walls and the clouds round Shroud Roots | field `fog.barrier.dangerous`; field `fog.barrier.deadly`; redirects one call of `render.instanceStage`; uses `vfx.destroyInstance` | writes fog itself; Kiln's fog fields don't fade by distance from the camera as this does; the clouds have no field |
| Stays out of the map mod's way | — | its own messages |
| A menu in the game's look, opened with a key, that keeps the mouse and keys | calls `skills.uiLayerBegin`, `skills.uiLayerEnd`, `ui.button`, `ui.childFrame`, `ui.drawImageRef`, `ui.fancyBox`, `ui.fillWidget`, `ui.frameEnd`, `ui.frameSetSize`, `ui.locaText`, `ui.nativeTextDraw`, `ui.nativeTextLine`, `ui.nineSlice`, `ui.slider`, `ui.uiScopeClose`, `ui.uiScopeOpen`; wraps `ui.playStateUi`; uses `ui.image` | its own calls of the game; writes key hints itself |
| A hidden song | — | — |
| Developer tools in test builds | — | draws its own panels and marks |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Its client and server parts talk over hidden chat lines, also with text chat off; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Its panel looks like the game's Settings screen.

## Embervale Teleport 1.1.18 (`map-teleport`, both)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Starts on the game and on a server, once, and can reload while the game runs | — | — |
| Settings, keys and an on/off switch in the mod's file and in Kiln | — | — |
| Hold on the world map to teleport where you point, at a pin or your grave, also with a controller | wraps `ui.mapInput` | — |
| The map stays still while you hold | calls `ui.mapViewportUpdate` | its own calls of the game; writes the map's hold itself; Kiln has no field for the map's hold |
| A hold ring, countdown and arrival notices in the game's look, with a portrait, in your language | calls `skills.uiLayerBegin`, `skills.uiLayerEnd`, `ui.childFrame`, `ui.createDynamicTexture`, `ui.drawImageRef`, `ui.drawImageSubUv`, `ui.fillWidget`, `ui.frameEnd`, `ui.frameSetSize`, `ui.locaText`, `ui.nativeTextDraw`, `ui.nativeTextLine`, `ui.uiScopeClose`, `ui.uiScopeOpen`; wraps `ui.commandLoop`, `ui.playStateUi` | its own calls of the game; its own threads |
| Asks the host to teleport you on someone else's server, also with text chat off | calls `ui.dispatchCommand` | its own calls of the game; writes the text chat switch itself; Kiln cannot send a hidden chat line for a mod; its own messages |
| Works with the map mod's pins, levels and live view | — | its own calls of the game; 2 places Kiln has no name for |
| The game's own teleport cast, also where the game forbids travel, in the air and under water | redirects one call of `players.travelRefusal`, `world.playerSystem` | its own calls of the game; writes the teleport cast itself; 1 place Kiln has no name for; Kiln has no call that starts a player's teleport |
| You arrive on solid ground, and the first trip plays a prank | wraps `chat.chatLogAdd`, `net.serverReceive`, `queries.resetBoundsSet`; calls `queries.voxelRay`, `world.currentEntityId`, `world.markWritten`, `world.notifyTeleport`, `world.queuePush`; redirects one call of `world.guardedTeleportUpdate` | its own calls of the game; writes the teleport target itself; Kiln's teleport moves a player at once; this waits for the ground and can bring you back; its own files |
| Stays under the world's ceiling and knows the ground far away | wraps `world.groundQuery` | — |
| No fall damage and a slower fall while you travel, and your glider afterwards | redirects one call of `players.fallDamage`, `players.fallDetection`, `players.glider`, `players.gravity`, `players.motion` | writes fall damage and the glider itself; Kiln has no field for a pending fall or a player's glider block |
| Developer tools in test builds | — | draws its own panels and marks |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Makes the game do what its menus would (send chat, move items, open screens).

## Quick Deposit 1.3.36 (`quick-deposit`, both)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Finds the places, fields and item data in the game it needs | wraps `content.itemRegistryFind`; redirects one call of `world.iterBegin` | — |
| Sort twice to deposit your stacks into every chest of the base, keeping what you marked | one call turned into a hook on the function `items.areaDeposit`; calls `items.quickStack`, `ui.dispatchCommand`, `world.readOther`; wraps `items.quickStack`, `ui.commandLoop`, `ui.dispatchCommand`, `ui.itemSlotDraw`; redirects one call of `world.collectEvents`, `world.entityRecord`; uses `items.areaLootSystem`, `world.entityComponent`, `world.knowledgeOps`, `world.spatialQuery` | its own calls of the game; writes item counts itself; the marked amounts are hidden from the game's own deposit for that one step |
| Works on other people's servers over hidden chat lines, also with text chat off | wraps `chat.chatLogAdd`, `net.serverReceive`; redirects one call of `gameplay.emitEvent`; calls `ui.dispatchCommand` | its own calls of the game; writes the text chat switch itself; Kiln cannot send a hidden chat line for a mod |
| Knows which player you are, your base and its chests and item names | reads what `localPlayer.entity` holds; calls `ui.locaText` | its own calls of the game |
| Lock items with a key so they are never deposited, with a teal frame on them | wraps `ui.drawImageColour`; uses `ui.nineSlice` | — |
| Kept items are saved per character | — | its own files |
| A deposit report in your chat | calls `chat.chatLogAdd` | its own calls of the game |
| Chests that got items glow green, even through walls | redirects one call of `render.outlineColour`, `world.iterNext`; calls `render.outlineSetGroups`; wraps `ui.spatialHud` | its own calls of the game; its own graphics work |
| Key hints in the game's hint bar | wraps `ui.actionHint`, `ui.actionHints` | — |
| Settings, keys and an on/off switch in the mod's file and in Kiln | — | — |
| A voice line when you lock an item, and hot reload keeps what was learned | — | its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Its older hook helpers: hooks, calls and finding code and data by name; Button tips drawn like the game's own.

## Find - Base Storage Search 1.2.27 (`find`, client)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Finds the places, fields and item data in the game it needs | wraps `content.itemRegistryFind`, `ui.commandLoop`, `ui.image`; redirects one call of `world.iterBegin` | — |
| Shift+F opens a search box with suggestions, in your language | redirects one call of `chat.textInputState`; calls `ui.dispatchCommand`, `ui.locaText`; wraps `ui.playStateUi`; uses `ui.closeKeyboard`, `ui.editTextSet`, `ui.frameSetSize`, `ui.nineSlice` | its own calls of the game; 1 place Kiln has no name for; draws its own panels and marks |
| Typing and the mouse go to the search box, not the game | — | writes typing state and mouse speed itself; Kiln has no field for the text box's state or the mouse speed |
| Also searches from the Skills page | wraps `skills.treePage`; redirects one call of `ui.actionHint`, `ui.actionHints`; calls `ui.chestFooter` | its own calls of the game |
| Found chests glow, show through walls and on a compass strip | calls `render.instanceCreate`, `render.outlineSetGroups`; wraps `render.outlineColour`, `ui.spatialHud`; redirects one call of `world.iterNext`; uses `render.instanceBind`, `render.instanceDelete`, `render.instanceStage`, `render.instanceTransform`, `render.sdfDelete`, `ui.projectToScreen` | its own calls of the game; 2 places Kiln has no name for |
| Found items light up in chests, windows, crafting and on their icons | wraps `ui.chestWindow`, `ui.drawImageColour`, `ui.itemIcon`, `ui.itemSlotDraw`; uses `ui.dialogInit`, `ui.drawImageRef`, `ui.drawListImage`, `ui.drawListNineSlice` | — |
| Marks sit under the map mod's minimap, and the map mod can pin and borrow the search | — | its own calls of the game; writes draw order itself; 1 place Kiln has no name for |
| Knows your base, what is in every chest and what you have unlocked | calls `world.readOther`; uses `world.entityComponent`, `world.entityRecord` | its own calls of the game |
| Keys and controller chord, changeable in Kiln | — | its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Its older hook helpers: hooks, calls and finding code and data by name; Button tips drawn like the game's own.

## Greeneye's Autoloot 1.3.0 (`auto-loot`, both)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Finds the places, fields and tables in the game it needs | — | — |
| Loots corpses, chests, plants and objects around you by itself | calls `gameplay.emitEvent`, `world.currentEntityId`, `world.knowledgeOps`, `world.spatialQuery`; wraps `items.areaLootSystem`; uses `items.lootAction`, `world.entityComponent`, `world.entityRecord` | its own calls of the game; writes loot lists itself; what a chest or corpse hands out is filtered before the game gives it |
| Reaches further and picks items up at once | — | changes the game's code itself; 3 places Kiln has no name for; the game has no setting for reach or instant pickup |
| Leaves what you don't want on the ground or in the corpse | redirects one call of `world.spatialQuery` | 1 place Kiln has no name for |
| Salvages looted gear by itself | — | writes salvage requests itself; 1 place Kiln has no name for; Kiln has no call that asks the game to salvage for a player |
| Works on other people's servers: commands, answers and per-player lists over chat | calls `chat.chatLogAdd`, `ui.dispatchCommand`; wraps `chat.chatLogAdd` | its own calls of the game; 1 place Kiln has no name for |
| Knows every item's name, category, rarity and level | wraps `content.itemRegistryFind` | — |
| A window in the game's look (Shift+L) with news of what was salvaged or left | redirects one call of `chat.textInputState`; wraps `ui.commandLoop`, `ui.playStateUi`; calls `ui.dispatchCommand`; uses `ui.bindingRow`, `ui.button`, `ui.closeKeyboard`, `ui.dialogInit`, `ui.fancyBox`, `ui.fillWidget`, `ui.hintStyleInit`, `ui.image`, `ui.imageAspect`, `ui.itemIcon`, `ui.locaText`, `ui.nineSlice`, `ui.projectToScreen`, `ui.slider` | its own calls of the game; writes typing state and key hints itself; draws its own panels and marks |
| The mouse does not turn the camera while the window is open | — | writes mouse speed itself; Kiln has no field for the mouse speed |
| A ring shows the pickup radius on the ground | calls `queries.voxelRay`, `vfx.createInstance`; uses `vfx.destroyInstance`, `vfx.setSettings`, `world.physicsRay` | its own calls of the game |
| Settings, lists and keys in the mod's file and in Kiln | — | its own calls of the game; 1 place Kiln has no name for |
| Hot reload keeps the changed numbers and hooks straight | — | its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Makes the game do what its menus would (send chat, move items, open screens); Button tips drawn like the game's own.

## HD Map and Minimap 1.3.2 (`hd-map`, client)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Sharper map pictures, switched in Kiln | — | its own files |
| Steps aside when The Worst Map Mod is installed and shares its settings | — | its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Finds what it needs in the running game build and switches off what an update broke.

## Hollow Halls Progression 1.0.11 (`hollow-halls-progression`, both)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Starts on the game and on a server, once, and can reload while the game runs | — | — |
| Settings and an on/off switch in the mod's file and in Kiln | — | — |
| Travel to a Return Beacon you reached, from the world map | one call turned into a hook on the function `ui.mapMarkerMenu`; redirects one call of `ui.menuButton`; calls `ui.menuEntryMake`; uses `ui.menuWindow` | its own calls of the game |
| A loading screen and notices in the game's look, with a picture of the hall, in your language | calls `skills.uiLayerBegin`, `skills.uiLayerEnd`, `ui.childFrame`, `ui.createDynamicTexture`, `ui.drawImageRef`, `ui.drawImageSubUv`, `ui.fillWidget`, `ui.frameEnd`, `ui.frameSetSize`, `ui.locaText`, `ui.nativeTextDraw`, `ui.nativeTextLine`, `ui.uiScopeClose`, `ui.uiScopeOpen`; wraps `ui.commandLoop`, `ui.playStateUi` | its own calls of the game; its own threads |
| Asks the host and travels over hidden chat lines, also with text chat off | wraps `chat.chatLogAdd`; calls `ui.dispatchCommand` | its own calls of the game; writes the text chat switch itself; Kiln cannot send a hidden chat line for a mod; its own messages |
| The host records reached beacons and finished halls per account | wraps `net.serverReceive`; calls `world.currentEntityId`, `world.readOther`; redirects one call of `world.playerSystem`; uses `world.entityComponent` | its own calls of the game |
| Moves you there with the game's own teleport once the ground has loaded | calls `queries.voxelRay`, `world.markWritten`, `world.notifyTeleport`, `world.queuePush`; redirects one call of `world.guardedTeleportUpdate` | its own calls of the game; writes the teleport target itself; Kiln's teleport moves a player at once; this waits for the ground |
| A warning before the game's hit pool fills up | — | — |
| Developer tools in test builds | — | 1 place Kiln has no name for |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Makes the game do what its menus would (send chat, move items, open screens).

## Radiance - Player Light Source 1.3.2 (`radiance`, client)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Starts in the game, switches off what a game update broke and can reload | — | — |
| Settings, keys and an on/off switch in the mod's file and in Kiln | — | — |
| A light on your character and on other players | redirects one call of `render.instanceStage`, `world.iterNext`; calls `vfx.createInstance`, `vfx.destroyInstance`, `vfx.setSettings`, `vfx.setTransform` | its own calls of the game; 1 place Kiln has no name for |
| The wide light rests while you glide, and turns on at dusk | — | — |
| Uses the game's light-only effects without crashing on one that isn't loaded | — | — |
| The map mod's live view can ask for fill lights and a spark | — | its own messages |
| A settings panel in the game's look that keeps the mouse and keys | calls `skills.uiLayerBegin`, `skills.uiLayerEnd`, `ui.button`, `ui.childFrame`, `ui.drawImageRef`, `ui.fancyBox`, `ui.fillWidget`, `ui.frameEnd`, `ui.frameSetSize`, `ui.image`, `ui.locaText`, `ui.nativeTextDraw`, `ui.nativeTextLine`, `ui.nineSlice`, `ui.slider`, `ui.uiScopeClose`, `ui.uiScopeOpen`; wraps `ui.playStateUi` | its own calls of the game; writes key hints itself |
| Players with the mod see each other's light, without a server mod | — | its own messages |
| Editing the settings file takes effect at once; developer tools in test builds | — | draws its own panels and marks; its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Its client and server parts talk over hidden chat lines, also with text chat off; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Its panel looks like the game's Settings screen; Makes the game do what its menus would (send chat, move items, open screens).

## Town Portals 2.0.14 (`town-portal`, both)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Finds the places in the game it needs | — | — |
| T opens a portal home; walking through moves you once the far side has loaded | calls `queries.voxelRay`, `world.currentEntityId`, `world.notifyTeleport`, `world.physicsRay`, `world.queuePush`; redirects one call of `world.guardedTeleportUpdate`, `world.playerSystem`; uses `world.entityComponent` | its own calls of the game; writes the teleport target itself; the game's teleport component is filled by the mod; Kiln's teleport moves at once |
| Portals and travel are shared between players, also with text chat off | wraps `chat.chatLogAdd`, `world.observerList`; calls `ui.dispatchCommand` | its own calls of the game; its own messages |
| The area round a portal end stays loaded and alive | wraps `net.serverReceive`, `spawn.destroyEntity`, `world.despawnGather`, `world.groundQuery`, `world.sceneCellUnload`; uses `world.despawnCheck` | writes streaming around portals itself; Kiln has no field for what a player's surroundings are |
| Water flows through a portal | calls `queries.waterInside`, `world.waterDispenserAdd`; wraps `queries.waterServerUpdate`; uses `world.waterDispenserToggle` | its own calls of the game |
| You cast with your own animation | — | its own calls of the game; 3 places Kiln has no name for |
| Prompts and names in the game's look and words, with the keys and volume you set in the game | wraps `ui.commandLoop`, `ui.playStateUi`; calls `ui.locaText`; uses `ui.bindingRow`, `ui.createDynamicTexture`, `ui.drawImageColour`, `ui.drawImageRef`, `ui.fillWidget`, `ui.frameSetSize`, `ui.hintRow`, `ui.hintStyleInit`, `ui.image`, `ui.nineSlice` | its own calls of the game; draws its own panels and marks; its own graphics work |
| Sounds and voice lines near portals | uses `vfx.destroyInstance`, `vfx.setSettings` | — |
| Look through a portal at the live far side | wraps `render.mipSolver`, `render.pipelineShaderCreate`, `render.projectionDescription`, `render.projectionMatrix`, `render.renderScale`, `render.sceneBind`, `render.sceneCreate`, `render.sceneTick`, `render.view`, `render.viewCreate`, `render.viewDestroy`; uses `build.tlsfAllocate`, `core.taskSystemCreate`, `players.equipmentVisibility`, `render.bindingLayoutCreate`, `render.bindingLayoutRelease`, `render.brickTreeCreate`, `render.brickTreeDestroy`, `render.copyImage`, `render.depthPassBegin`, `render.descriptorSet`, `render.downloadCreate`, `render.downloadImage`, `render.downloadPop`, `render.fogTilesCreate`, `render.groupCreate`, `render.groupDestroy`, `render.groupPose`, `render.importImage`, `render.instanceBind`, `render.instanceCreate`, `render.instanceDelete`, `render.instanceFlag`, `render.instanceTransform`, `render.mapVertices`, `render.markerBegin`, `render.markerEnd`, `render.memoryAllocate`, `render.passBegin`, `render.passEnd`, `render.sceneEnvironment`, `render.sceneReady`, `render.scopeBegin`, `render.scopeCommit`, `render.scopeEnd`, `render.scopePlan`, `render.scopePlanImage`, `render.terrainRequest`, `render.ticketRelease`, `render.vertexLayoutCreate`, `render.viewUpdate` | its own calls of the game; 7 places Kiln has no name for |
| The portal surface, its light and stored pictures drawn with the mod's own shaders | — | its own graphics work |
| The view from home is kept on disk; other mods can show the portals; settings in Kiln | — | changes the game's code itself; 1 place Kiln has no name for; its own files; its own threads |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Settings, keys and a pause-menu switch in Kiln, with settings kept across updates; Finds what it needs in the running game build and switches off what an update broke; Follows the keys and buttons you set in the game; Button tips drawn like the game's own.

## The Worst Map Mod 1.4.7 (`unlock-map-markers`, client)

| What it does | What that is in Kiln | What stays the mod's own, and why |
|---|---|---|
| Starts once, reloads while the game runs and finds its places in the game | — | — |
| Hidden markers on the map, real places keep their icons, chest and locked-travel marker types | wraps `markers.mapIconDraw`, `markers.mapName`, `markers.mapPinDraw`, `markers.mapPlateDraw`, `markers.typeRecord`, `ui.mapRebuildMarkers`; changes code of `markers.replicateHiddenTest` | changes the game's code itself; writes map markers itself; 4 places Kiln has no name for; most of this is code the mod changes itself; Kiln's map markers don't keep this |
| A Map Key and filter panel, a marker menu and key hints on the World Map | calls `markers.typeFilterSet`, `ui.checkWidgetButton`, `ui.dialogInit`, `ui.mapCanvasDraw`, `ui.mapPulse`, `ui.mapViewFocus`; wraps `ui.actionHint`, `ui.actionHints`, `ui.mapFilterMenu`, `ui.mapInput`, `ui.mapMarkerMenu`, `ui.menuButton`, `ui.menuWindow`; uses `ui.bindingRow`, `ui.hintStyleInit`, `ui.menuEntryMake` | its own calls of the game; draws its own panels and marks |
| Fog of war colour and opacity on the map, and how much of the map you clear | wraps `rules.fogDiscover`; changes code of `ui.mapCanvasDraw` | changes the game's code itself; the World Map's fog colour has no Kiln field |
| Dungeon maps with floors, held to the hall | — | changes the game's code itself; 2 places Kiln has no name for |
| A minimap with clock, weather and contour lines | wraps `render.pipelineShaderCreate`, `render.shaderModuleCreate`, `ui.playStateUi`; calls `weather.sampleAt`; uses `ui.mapViewportUpdate` | its own calls of the game; writes map view itself |
| Player arrows, pings and shared pins with others who have the mod | wraps `markers.mapPlayers`, `pins.create`, `pins.remove`, `world.playerSystem`; calls `ui.dispatchCommand` | its own calls of the game; writes the game's data itself; its own messages |
| Chat lines of the mod's own protocol stay out of the chat | wraps `chat.chatLogAdd` | — |
| Outlines show chests and veins through walls | calls `render.instanceBind`, `render.instanceCreate`, `render.instanceDelete`, `render.instanceStage`, `render.instanceTransform`, `render.outlineInstance`, `render.outlineSetGroups`, `world.readOther`; wraps `world.iterNext`; uses `render.outlineColour` | its own calls of the game; 3 places Kiln has no name for |
| Wells and barrels you build show as water | wraps `world.iterBegin` | — |
| A live 3D view and base photos at noon and midnight | wraps `camera.transform`, `render.projectionMatrix` | changes the game's code itself; writes camera and time of day itself; 3 places Kiln has no name for; the camera, far planes and clock are moved only while the view or a photo runs; its own graphics work |
| Sharper HD map pictures and vein surfaces | uses `render.downloadCreate`, `render.downloadDestroy`, `render.downloadImage`, `render.downloadPop`, `render.passBegin`, `render.sceneTick`, `render.scopeBegin`, `render.scopeCommit`, `render.scopeEnd`, `render.scopePlan`, `render.scopePlanImage`, `render.terrainMarkDirty`, `render.ticketRelease`, `render.uploadRange`, `render.vertexLayoutCreate`, `render.viewDestroy` | changes the game's code itself; its own calls of the game; 4 places Kiln has no name for |
| The minimap takes the mouse and the controller when you want it | — | writes mouse speed itself; 1 place Kiln has no name for; Kiln has no field for the mouse speed |
| Draws its panels with the game's UI toolkit | calls `quests.activeForMarker`, `quests.byId`, `skills.uiLayerBegin`, `skills.uiLayerEnd`, `ui.childFrame`, `ui.clipPush`, `ui.drawImageRef`, `ui.drawImageSubUv`, `ui.fillWidget`, `ui.frameEnd`, `ui.frameSetSize`, `ui.locaText`, `ui.nativeTextDraw`, `ui.nativeTextLine`, `ui.nineSlice`, `ui.opacityPush`, `ui.resolveAssetSpec`, `ui.uiScopeClose`, `ui.uiScopeOpen`; uses `ui.image`, `ui.meshAllocate`, `ui.meshSubmit` | its own calls of the game; writes draw order itself; the calls that end a see-through area and a clipped area are among those without a name in Kiln |
| Asks the server, measures the ground and reads quests, lore and your explored map | calls `queries.voxelRay`, `world.physicsRay`; uses `world.entityComponent` | its own calls of the game |
| Settings, shortcuts and records per world | — | its own files; its own threads |
| Works with Teleport, Find, Radiance and others | — | its own calls of the game; writes the game's data itself; 2 places Kiln has no name for |

From the files the mods share: Runs under the loader, with hot reload, its own log and state kept across reloads; Puts its code into the game through the loader: hooks, single calls and reading original code; Keys and controller buttons you can rebind, hidden from the game while the mod uses them; Finds what it needs in the running game build and switches off what an update broke; Its older hook helpers: hooks, calls and finding code and data by name; Follows the keys and buttons you set in the game; Button tips drawn like the game's own.

It finds some of the places it patches by searching the game's code in memory. Where Kiln or the adapter has changed those bytes, it does not find the place and switches that feature off.
