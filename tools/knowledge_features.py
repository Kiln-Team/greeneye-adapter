# SPDX-License-Identifier: MIT
"""What tools/knowledge.py says about each mod: its features in a player's words, each made of rows of the mod's audit.

A feature: F(what, rows, fields, writes, own, also, field_rows).
  what    the sentence for a player
  rows    the audit rows it is made of, as their numbers: "3-7,12"
  fields  [(Kiln registry ref, how)], how: "reads", "writes in place" or "same as" (Kiln has a rule that does the same)
  writes  short names of what the feature writes by itself, for the adapter's log line
  own     why something stays the mod's own, where the rows' kinds don't say it
  also    new functions the lists say the mod uses and no row gives an address for (names or patterns)
  field_rows  of `rows`, the state writes that write the registry fields of `fields`
  calls, hooks  source calls and hooks not covered by the audit rows
  side    a narrower side where only one build installs the feature
  quiet   starting up, settings, developers' tools: in the JSON, not on the page (it may touch nothing of the game)
A feature with a row that writes the game's data names what it writes. FNS gives Kiln ids for rows whose audit entry has no address (matched by name instead, and checked against Kiln's list).
`n/**` rows of the shared files are folded into every mod that contains the file (SHARED).
"""


class F:
    def __init__(self, what, rows, fields=(), writes=(), own="", also=(), field_rows="", quiet=False,
                 calls=(), hooks=(), redirects=(), side=None):
        self.what, self.rows, self.fields, self.writes, self.own = what, rows, list(fields), list(writes), own
        self.quiet = quiet
        self.calls, self.hooks, self.redirects, self.side = calls, hooks, redirects, side
        self.also, self.field_rows = list(also), field_rows


# Rows of the kinds hook, redirect, call, patch and state-write that are none of the game's code or data, and why. They name no
# function, count as no place without a name and are not in the sums.
NOT_THE_GAMES = {
    "for developers' builds": [
        "hollow-halls-progression/046", "town-portals/021", "worst-map-mod/017", "shared-game_hints/005", "autoloot/045",
        "continue/036"],
    "between two mods or to Windows and Steam": [
        "air-time/010", "shared-kiln_controls/008", "embervale-teleport/029", "embervale-teleport/030",
        "embervale-teleport/031", "find/048", "worst-map-mod/090", "worst-map-mod/091", "worst-map-mod/092",
        "worst-map-mod/094", "shared-input_binds/005", "worst-map-mod/040"],
    "about the mod's own things": ["autoloot/016", "continue/013", "town-portals/045"],
    "that say how others are done or do them a second way": [
        "autoloot/007", "worst-map-mod/011", "shared-greeneye/008", "shared-greeneye/009", "shared-scan/001",
        "shared-scan/002", "shared-scan/003", "shared-scan/004", "shared-scan/005"],
}
# Rows whose kind in the audit is not what their text says.
KINDS = {
    "worst-map-mod/034": "redirect", "worst-map-mod/035": "redirect", "worst-map-mod/036": "redirect",
    "worst-map-mod/037": "redirect", "worst-map-mod/038": "redirect", "worst-map-mod/044": "redirect",
    "worst-map-mod/045": "redirect",
    "worst-map-mod/016": "state-write",  # two floats of a light
    "worst-map-mod/046": "state-write",  # the exe's import slot
}
# Redirects whose address is the function the redirected calls are in, not the one they call.
INSIDE = ["embervale-teleport/032", "embervale-teleport/033", "embervale-teleport/052", "embervale-teleport/054",
          "embervale-teleport/056", "embervale-teleport/058", "embervale-teleport/060", "hollow-halls-progression/016",
          "hollow-halls-progression/017", "town-portals/003", "town-portals/004"]
# Functions in portion*.json whose Kiln entry includes "call" mode, but this mod only hooks or looks them up.
HOOK_ONLY_ALSO = {
    ("town-portals", "render.viewUpdate"),   # portal_native_signatures.h:14, pattern only
    ("town-portals", "render.importImage"),  # portal_scene_probe.cpp:5988, assigned only
    ("autoloot", "world.entityRecord"),      # layout_core.h:286-291 reads offsets. ecs.cpp:64 does its own lookup.
    ("town-portals", "render.brickTreeCreate"),   # ref/town-portals-enshrouded/src/portal_scene_probe.cpp:6146
    ("town-portals", "render.memoryAllocate"),    # ref/town-portals-enshrouded/src/portal_scene_probe.cpp:914
    ("worst-map", "render.sceneTick"),            # ref/worst-map-mod-enshrouded/src/hd_pool.inl:350
    ("worst-map", "render.viewDestroy"),          # ref/worst-map-mod-enshrouded/src/hd_pool.inl:351
}


CAMERA = [(f"localCamera.position.{axis}", "writes in place") for axis in "xyz"]
VELOCITY = [(f"playerState.velocity.{axis}", "writes in place") for axis in "xyz"]


class Mod:
    def __init__(self, audit, manifest, features, fns=None, short=None, notes=()):
        self.audit, self.manifest, self.features, self.fns, self.short = audit, manifest, features, fns or {}, short
        self.notes = list(notes)  # facts about the whole mod that no row says


# The function lists' name for each mod (functions/portion*.json "mods").
MODS = [
    Mod("air-time-enshrouded", "air-time-enshrouded/mod.json", short="air-time", features=[
        F("Finds the places in the game it works on and checks them after a game update", "1-4", quiet=True),
        F("Settings, keys and an on/off switch in the mod's file and in Kiln", "5-9,11,52", quiet=True),
        F("A shockwave knocks enemies back when you land like a hero", "10",
          own="the mod's companion plays the effect and the explosion through Kiln's own service"),
        F("Jump again in the air, call an updraft twice and skip the roll after a braced landing", "12-17",
          calls=["gameplay.programTime"]),  # gesture.h:36, main.cpp:427
        F("Stamina and mana never run out while gliding or air jumping", "18",
          fields=[("playerState.attributes.stamina", "writes in place"), ("playerState.attributes.mana", "writes in place")],
          writes=["stamina", "mana"], field_rows="18", calls=["items.attrFind"]),  # main.cpp:133
        F("The next flight starts with all your air jumps and updrafts again", "19",
          fields=[("playerState.airJumpsUsed", "writes in place"), ("playerState.updraftUsed", "writes in place")],
          writes=["jump state"], field_rows="19"),
        F("A longer countdown above the world border", "20-21", fields=[("playerState.outsideCountdown", "writes in place")],
          writes=["the countdown"], also=["world.playerSystem"], side="client"),  # main.cpp:328, 977-990
        F("Dive, steer tighter, glide slower, boost, loop and hover, with the speed reaching your character", "22-28",
          fields=VELOCITY, writes=["velocity"], field_rows="26",
          also=["players.gravity", "players.motion", "players.writeMotion", "players.writeAttributes", "players.buttonHeld",
                "creatureFlight.writeVelocity", "combat.addToAttribute"]),
        F("No fall damage", "29", fields=[("playerState.pendingFallDamage", "writes in place")],
          writes=["pending fall damage"], also=["players.fallDamage"]),  # main.cpp:866-875,972-973
        F("The camera, the glider wing, your body and your gear move along with the tricks", "30-33",
          fields=CAMERA, writes=["camera position"], side="client"),  # camera.h:103-104
        F("Knows where you are and when you land", "34", fields=[("localPlayer.entity", "reads")],
          calls=["world.currentEntityId"]),  # hero.h:137
        F("Fast travel while gliding, hanging still in the air while the spell plays", "35-37", fields=VELOCITY,
          writes=["velocity"], field_rows="37"),
        F("Aim a dive at the ground, a building or an object and let it fly you there", "38-41", writes=["steering"],
          own="Kiln has no field for the player's steering input"),
        F("Mining cursor and spray effects from the game, and the glide hotbar hidden", "42-44", also=["vfx.*"],
          calls=["vfx.fxStop"]),  # spray.h:29, mining.h:48
        F("A settings panel in the game's look, with key hints, previews and the controller", "45-51",
          fields=[("localUi.detailsOpen", "reads")], also=["ui.*"]),
        F("Your hero shouts and the air roars", "53"),
        F("Tells the map mod you are gliding and keeps the flight through a reload", "54-55"),
    ], fns={}),
    Mod("continue", "../ref-new/continue-enshrouded-1.3.13/mod.json", short="continue", features=[
        F("Starts once, alone or under a loader", "1-3", quiet=True),
        F("Settings and switch in Kiln's launcher and pause menu", "4,37", quiet=True),
        F("Finds the places in the game it needs", "5-8", quiet=True),
        F("CONTINUE on the main menu, with the server or world it resumes underneath", "9-14"),
        F("A CONTINUE tile on the Play Selection screen", "15-23"),
        F("Remembers the last server or world you played", "24-26,38"),
        F("Joins your last server, typing its saved password for you", "27-30", writes=["the menu's commands"],
          own="the game's menu takes them no other way. The password is never in the adapter's log or report"),
        F("Loads your last world, hosted for the same people as before", "31-32",
          writes=["the menu's commands", "the game's Session Mode setting"],
          own="Kiln's Client.Sessions starts a world too, but does not say who may join"),  # session_mode.h
        F("Its words in your language; it sees when the game's error window opens", "33-36"),
        F("Asks a saved server for its name before joining", "39-40"),
    ]),
    Mod("deshrouded", "../ref-new/deshrouded-enshrouded-1.1.0/mod.json", short="deshrouded", features=[
        F("Starts on the game and on a server and can reload while the game runs", "1,3,34", quiet=True),
        F("Settings, keys and an on/off switch in the mod's file and in Kiln", "2,22,35", quiet=True),
        F("Unlimited time in the Shroud", "4", fields=[("playerState.rules.shroudFreeze", "same as")]),
        F("Fast travel and building inside the Shroud", "5-6", fields=[("playerState.rules.ignoreShroud", "same as")]),
        F("Knows whether the world runs on this computer or on a server, and asks the host what it may do", "7-8"),
        F("The Shroud timer hides while it is full, and a full timer shows the infinity sign", "9-11"),
        F("Thins the Shroud's fog, its white walls and the clouds round Shroud Roots", "12-17",
          fields=[("fog.barrier.dangerous", "writes in place"), ("fog.barrier.deadly", "writes in place")], writes=["fog"],
          own="Kiln's fog fields don't fade by distance from the camera as this does, and the clouds have no field",
          also=["vfx.*"], field_rows="14"),
        F("The Shroud of a destroyed root stays gone, its own patch or the whole area round it", "",
          hooks=["build.voxelWorldUpdate", "saves.checkHeader", "saves.start"], calls=["world.shroudSet", "quests.playerHas"],
          redirects=["world.shroudUpdate", "world.shroudSet", "build.tilePoll"], writes=["the Shroud"],
          own="Kiln's ShroudPatches keeps one root's own patch clear, not the whole area round it"),  # cleared.h, areas.h
        F("The World Map and the minimap show the cleared areas without Shroud", "", side="client",
          redirects=["ui.mapPicture", "ui.mapPictureCopy"]),  # map_draw.h
        F("No Shroud at all also hides the text under the timer and silences the Shroud's sounds", "", side="client",
          redirects=["ui.hudShroudMessage", "ui.playSound", "ui.playSoundPaused"]),  # quiet.h
        F("Shares its Shroud settings with the map mod", "18-19"),
        F("A menu in the game's look, opened with a key, that keeps the mouse and keys", "20-21,23-32", writes=["key hints"], also=["ui.*"]),
        F("An extra of its own", "33", quiet=True),
        F("Developer tools in test builds", "36", quiet=True),
    ]),
    Mod("embervale-teleport", "embervale-teleport-enshrouded/mod.json", short="embervale-teleport", features=[
        F("Starts on the game and on a server, once, and can reload while the game runs", "1,3", quiet=True),
        F("Settings, keys and an on/off switch in the mod's file and in Kiln", "2,10,61", quiet=True),
        F("Hold on the world map to teleport where you point, at a pin or your grave, also with a controller", "4-7,11"),
        F("The map stays still while you hold", "8-9", writes=["the map's hold"], own="Kiln has no field for the map's hold"),
        F("A hold ring, countdown and arrival notices in the game's look, with a portrait, in your language", "12-24"),
        F("Asks the host to teleport you on someone else's server, also with text chat off", "25-28",
          writes=["the text chat switch"]),
        F("Works with the map mod's pins, levels and live view", "29-30"),
        F("The game's own teleport cast, also where the game forbids travel, in the air and under water", "31-32,34-35",
          writes=["the teleport cast"], own="Kiln has no call that starts a player's teleport"),
        F("You arrive on solid ground", "33,36-49,62", writes=["the teleport target"],
          own="Kiln's teleport moves a player at once, this waits for the ground and can bring you back"),
        F("Stays under the world's ceiling and knows the ground far away", "50-51"),
        F("No fall damage and a slower fall while you travel, and your glider afterwards", "52-60",
          fields=[("playerState.pendingFallDamage", "writes in place"), ("playerState.gliderBlocked", "writes in place"),
                  ("playerState.velocity.y", "writes in place")],
          writes=["fall damage", "falling speed", "the glider"],
          field_rows="53,55,57,59"),
        F("Developer tools in test builds", "63", quiet=True),
    ], fns={
        43: ["world.currentEntityId"], 44: ["world.markWritten"], 45: ["world.queuePush"],
    }),
    Mod("enshrouded-quick-deposit", "enshrouded-quick-deposit/mod.json", short="quick-deposit", features=[
        F("Finds the places and fields in the game it needs", "1-2", quiet=True),
        F("Knows the chests and items of the game", "13,15-16"),
        F("Sort twice to deposit your stacks into every chest of the base, keeping what you marked", "3-7,12,17,24-25,27-30",
          fields=[("inventoryState.slots", "writes in place")], writes=["item counts"], field_rows="25",
          own="the marked amounts are hidden from the game's own deposit for that one step", also=["items.*", "world.*"]),
        F("Works on other people's servers over hidden chat lines, also with text chat off", "8-9,22,26,31",
          writes=["the text chat switch"]),
        F("Knows which player you are, your base and its chests and item names", "10-11,14,20",
          fields=[("localPlayer.entity", "reads")]),
        F("Lock items with a key so they are never deposited, with a teal frame on them", "18-19,39,45", also=["ui.*"]),
        F("Kept items are saved per character", "21"),
        F("A deposit report in your chat", "23"),
        F("Chests that got items glow green, even through walls", "32-36",
          calls=["render.outlineInstance", "ui.childFrame", "ui.frameEnd"]),  # glow.cpp:164,269, silhouette.cpp:109-114,415
        F("Key hints in the game's hint bar", "37-38"),
        F("Settings, keys and an on/off switch in the mod's file and in Kiln", "40-44", quiet=True),
        F("A voice line when you lock an item, and hot reload keeps what was learned", "46-47"),
    ], fns={
        5: ["ui.dispatchCommand"], 6: ["ui.dispatchCommand"], 7: ["ui.dispatchCommand"], 8: ["ui.dispatchCommand"],
        23: ["chat.chatLogAdd"], 30: ["items.quickStack"],
    }),
    Mod("find-enshrouded", "../ref-new/find-enshrouded-1.2.30/mod.json", short="find", features=[
        F("Finds the places and fields in the game it needs", "1-3", quiet=True),
        F("Knows the game's items, their pictures and the recipes you have", "6,21,36-38"),
        F("Shift+F opens a search box with suggestions, in your language", "4,7,15-18,44-46",
          # ui.cpp:823-828,973-990,1021-1024
          calls=["skills.uiLayerBegin", "skills.uiLayerEnd", "ui.uiScopeOpen", "ui.childFrame", "ui.frameEnd",
                 "ui.nativeTextLine", "ui.nativeTextDraw"],
          redirects=["ui.nativeTextLine"],  # ui.cpp:233-253: where the game put each line
          also=["ui.editTextSet", "ui.closeKeyboard", "ui.frameSetSize", "ui.nineSlice"]),
        F("Typing and the mouse go to the search box, not the game", "19-20,39-40,42",
          writes=["typing state", "mouse speed"], own="Kiln has no field for the text box's state or the mouse speed"),
        F("Also searches from the Skills page", "10-14", calls=["ui.subLayerPush", "ui.subLayerPop"]),  # skills.cpp:620-621
        F("Found chests glow, show through walls and on a compass strip", "5,25,27-32", also=["render.*", "ui.projectToScreen"],
          calls=["render.outlineInstance"]),  # nativehighlight.cpp:179
        F("Found items light up in chests, windows, crafting and on their icons", "8-9,22-24", also=["ui.*"]),
        F("Marks sit under the map mod's minimap, and the map mod can pin and borrow the search", "26,48",
          writes=["draw order"]),
        F("Knows your base, what is in every chest and what you have unlocked", "33-35", also=["world.*"]),
        F("In a fight and outside your bases the shortcut stays the game's, with a short line on screen", "", side="client",
          calls=["items.writeComponentTick"]),  # enemies.cpp:35: your own character's state
        F("Keys and controller chord, changeable in Kiln", "41,43,47,49", quiet=True),
    ], fns={
        30: ["render.instanceStage"],
    }),
    Mod("greeneyes-autoloot-enshrouded", "../ref-new/greeneyes-autoloot-enshrouded-1.5.1/mod.json", short="autoloot", features=[
        F("Finds the places, fields and tables in the game it needs", "1-3", quiet=True),
        F("Loots corpses, chests, plants and objects around you by itself", "4,10-16",
          also=["world.entity*", "items.*"], calls=["items.componentMapFind"]),  # ecs.cpp:17-18
        F("Reaches further and picks items up at once", "5-7", own="the game has no setting for reach or instant pickup"),
        F("Checks your pickup key and auto-collect setting before filtering loose loot and corpses", "8-9",
          calls=["players.buttonHeld"]),  # layout_core.h:277, arealoot.cpp:974-975
        F("Salvages looted gear by itself", "17-18", writes=["salvage requests"],
          own="Kiln has no call that asks the game to salvage for a player"),
        F("Exchanges commands, answers and per-player lists over chat on other people's servers", "19-23"),
        F("Knows every item's name, category, rarity and level", "24-25"),
        F("A window in the game's look (Shift+L) with news of what was salvaged or left", "26-32,35,37-39",
          writes=["typing state", "key hints"], also=["ui.*"],
          # panel.cpp:134-139,155,165-169,321-330
          calls=["skills.uiLayerBegin", "skills.uiLayerEnd", "ui.uiScopeOpen", "ui.childFrame", "ui.frameSetSize",
                 "ui.frameEnd", "ui.drawImageRef", "ui.nativeTextLine", "ui.nativeTextDraw"]),
        F("Marks items and shows the shortcut to change the list", "", side="client",
          hooks=["ui.drawImageColour", "ui.itemSlotDraw", "ui.actionHint", "ui.actionHints"]),  # marks.cpp:325-337
        F("The mouse does not turn the camera while the window is open", "36", writes=["mouse speed"],
          own="Kiln has no field for the mouse speed"),
        F("A ring shows the pickup radius on the ground", "33-34", also=["vfx.*", "world.physicsRay"],
          calls=["vfx.setTransform"]),  # nativeflame.h:126
        F("The loot window says why something was left", "", side="client", calls=["ui.frameEnd"],
          redirects=["ui.itemView", "ui.frameEnd"]),  # why.cpp
        F("Settings, lists and keys in the mod's file and in Kiln", "40-45", quiet=True),
        F("Hot reload keeps the changed numbers and hooks straight", "46", quiet=True),
    ], fns={
        9: ["items.lootSourceInventory"],  # arealoot.cpp:2862
        21: ["ui.dispatchCommand"], 22: ["net.serverReceive"], 23: ["chat.chatLogAdd"], 28: ["ui.dispatchCommand"],
    }),
    Mod("hd-map-addon", "../ref-new/hd-map-1.4.1/mod.json", short="hd-map", features=[
        F("Sharper map pictures, switched in Kiln", "1-4"),
        F("Draws the World Map with The Worst Map Mod's own code, so without that mod it uses the same places in the game", "",
          side="client",  # hd-map.dll is the map mod's source with UMM_HD_ONLY; the list is from the rehearsal
          hooks=["chat.chatLogAdd", "markers.mapIconDraw", "markers.mapName", "markers.mapPinDraw",
                 "markers.mapPlateDraw", "markers.mapPlayers", "markers.typeRecord", "pins.create",
                 "pins.remove", "render.brickFocus", "render.passRecord", "render.pipelineShaderCreate",
                 "render.sceneMesher", "render.sceneTick", "render.shaderModuleCreate", "render.veinProcess",
                 "render.viewDestroy", "rules.fogDiscover", "ui.actionHint", "ui.actionHints",
                 "ui.mapFilterMenu", "ui.mapInput", "ui.mapMarkerMenu", "ui.mapRebuildMarkers", "ui.menuButton",
                 "ui.menuWindow", "ui.playStateUi", "ui.registryDestroy"]),
        F("Steps aside when The Worst Map Mod is installed and shares its settings", "5-6"),
    ]),
    Mod("hollow-halls-progression", "hollow-halls-progression-enshrouded/mod.json", short="hollow-halls", features=[
        F("Starts on the game and on a server, once, and can reload while the game runs", "1,3-4", quiet=True),
        F("Settings and an on/off switch in the mod's file and in Kiln", "2,44", quiet=True),
        F("Travel to a Return Beacon you reached, from the world map", "40-43", also=["ui.*"]),
        F("A loading screen and notices in the game's look, with a picture of the hall, in your language", "5-7,29-39"),
        F("Asks the host and travels over hidden chat lines, also with text chat off", "8-12,15",
          writes=["the text chat switch"]),
        F("The host records reached beacons and finished halls per account", "13-14,16,18-22", also=["world.*"]),
        F("Moves you there with the game's own teleport once the ground has loaded", "17,23-28",
          writes=["the teleport target"], own="Kiln's teleport moves a player at once, this waits for the ground"),
        F("A warning before the game's hit pool fills up", "45"),
        F("Developer tools in test builds", "46", quiet=True),
    ]),
    Mod("radiance", "radiance-enshrouded/mod.json", short="radiance", features=[
        F("Starts in the game, switches off what a game update broke and can reload", "1,3", quiet=True),
        F("Settings, keys and an on/off switch in the mod's file and in Kiln", "2,20,33", quiet=True),
        F("A light on your character and on other players", "4-6,8,11-14"),
        F("The wide light rests while you glide, and turns on at dusk", "7,19"),
        F("Uses the game's light-only effects without crashing on one that isn't loaded", "9-10"),
        F("The map mod's live view can ask for fill lights and a spark", "15-16"),
        F("A settings panel in the game's look that keeps the mouse and keys", "17-18,21-30", writes=["key hints"]),
        F("Players with the mod see each other's light, without a server mod", "31"),
        F("Editing the settings file takes effect at once; developer tools in test builds", "32,34", quiet=True),
    ]),
    Mod("town-portals-enshrouded", "../ref-new/town-portals-enshrouded-2.0.15/mod.json", short="town-portals", features=[
        F("Finds the places in the game it needs", "1-2", quiet=True),
        F("T opens a portal home. You travel when the other side has loaded", "3-12,35-37",
          writes=["the teleport target"], own="Kiln's teleport moves a player at once, this waits for the far side",
          also=["world.entityComponent"], calls=["world.readOther", "world.markWritten"]),  # portal_travel.cpp:511,189
        F("Portals and travel are shared between players, also with text chat off", "15-16,33-34"),
        F("The area round a portal end stays loaded and alive", "13-14,17-21",
          writes=["streaming around portals"], own="Kiln has no field for what a player's surroundings are",
          also=["world.despawnCheck"]),
        F("Water flows through a portal", "22-24", also=["world.waterDispenserToggle"]),
        F("You cast with your own animation", "25-27", calls=["items.writeComponentTick"]),  # portal_cast.cpp:151
        F("Prompts and names in the game's look and words, with the keys and volume you set in the game", "28-32,38,46-50",
          # game_hints.h:219-241, portal_render.cpp:386,426,439,1307
          also=["ui.*"], calls=["skills.uiLayerBegin", "skills.uiLayerEnd", "ui.uiScopeOpen", "ui.frameEnd",
                                "ui.nativeTextLine", "ui.nativeTextDraw", "ui.drawImageSubUv"]),
        F("Sounds and voice lines near portals", "51-52", also=["vfx.*"], calls=["ui.playSound"]),  # portal_render.cpp:1938
        F("Look through a portal at the live far side", "53-57,59-65",
          # portal_scene_probe.cpp:784,841,2871,4587,6415,6419. portal_snapshot_gpu.inl:109
          calls=["preview.imageSize", "preview.imageRelease", "vfx.setTransform", "render.resolveHandle",
                 "ui.imageRegister", "ui.bindImage", "ui.imageUpload"],
          also=["render.*", "core.taskSystemCreate", "build.tlsfAllocate", "players.equipmentVisibility"]),
        F("The portal surface, its light and stored pictures drawn with the mod's own shaders", "58",
          # portal_composite.inl:176,323,505,606
          calls=["ui.imageUnregister", "render.cmdChunkAlloc", "render.passFlushBarriers", "render.passDeclareUse"]),
        F("The view from home is kept on disk; other mods can show the portals; settings in Kiln", "39-45,66"),
    ], fns={
        53: ["render.view"],
        54: ["render.sceneCreate", "render.viewCreate", "render.sceneBind", "render.viewDestroy", "render.sceneTick"],
        55: ["render.projectionDescription", "render.projectionMatrix"],
        62: ["render.renderScale", "render.mipSolver"],
    }),
    Mod("worst-map-mod", "../ref-new/worst-map-mod-enshrouded-1.5.5/mod.json", short="worst-map", notes=[
        "It finds some of the places it patches by searching the game's code in memory. Where Kiln or the adapter has "
        "changed those bytes, it does not find the place and switches that feature off.",
    ], features=[
        F("Starts once, reloads while the game runs and finds its places in the game", "1-2,4-7,78", quiet=True),
        F("Hidden markers on the map, real places keep their icons, chest and locked-travel marker types", "8-11,20,24-27,29-30,64-66,68",
          writes=["map markers"], own="Kiln's map markers can do only some of this"),
        F("A Map Key and filter panel, a marker menu and key hints on the World Map", "18-19,31-32,39,47,51-52,75-76,86-87",
          also=["ui.menuEntryMake", "ui.menuWindow", "ui.hint*", "ui.bindingRow"]),
        F("Fog of war colour and opacity on the map", "13", own="Kiln has no field for the World Map's fog colour"),
        F("How much of the map you clear as you walk", "28", fields=[("movement.discoveryRange", "same as")]),
        F("Dungeon maps with floors, held to the hall", "14-15,63"),
        F("A minimap with clock, weather and contour lines", "21,41,56,61,67", writes=["map view"],
          fields=[("localMap.zoom", "writes in place")], field_rows="67", also=["ui.mapViewportUpdate"]),
        F("Player arrows, pings and shared pins with others who have the mod", "23,33,42,54,73,95", writes=["arrow colours"]),
        F("Chat lines of the mod's own protocol stay out of the chat", "22"),
        F("Outlines show chests and veins through walls", "35-38,57,62", also=["render.outlineColour"]),
        F("Wells and barrels you build show as water", "34"),
        F("A live 3D view and base photos at noon and midnight", "16-17,45-46,70-71,88",
          fields=CAMERA + [("localCamera.fov", "writes in place")], field_rows="70",  # map_key_panel.cpp:20955,21318
          writes=["camera and time of day", "light reach", "haze and dust", "mouse and key input"],
          own="only while the view or a photo runs"),
        F("Sharper HD map pictures and vein surfaces", "12,43-44,58,77", also=["render.*"],
          # hd_pool.inl:56,59,107,252,257. vein_surface.inl:464
          calls=["ui.imageRegister", "ui.imageUnregister", "ui.imageUpload", "ui.bindImage", "preview.imageRelease",
                 "render.cmdChunkAlloc"]),
        F("The minimap takes the mouse and the controller when you want it", "40,69,83-85",
          writes=["mouse speed"], own="Kiln has no field for the mouse speed"),
        F("Draws its panels with the game's UI toolkit", "48-50,53,72,96", writes=["draw order", "the map's edge"], also=["ui.*"]),
        F("Asks the server, measures the ground and reads quests, lore and your explored map", "55,59-60", also=["world.*"]),
        F("Settings, shortcuts and records per world", "3,74,79-82", quiet=True),
        F("Works with Teleport, Find, Radiance and others", "89-94"),
    ], fns={
        36: ["render.instanceStage"],
    }),
]

# Shared files of the mods' sources: their rows, folded into every mod that contains the file.
EVERY = [m.audit for m in MODS]
NOT_HD = [a for a in EVERY if a != "hd-map-addon"]
SHARED = {
    "shared-greeneye": (EVERY, [
        F("Runs under the loader, with hot reload, its own log and state kept across reloads", "1-5,10-17", quiet=True),
        F("Puts its code into the game through the loader: hooks, single calls and reading original code", "6-9", quiet=True),
    ]),
    "shared-hidden_chat": (["deshrouded", "radiance"], [
        F("Its client and server parts talk over hidden chat lines, also with text chat off", "1-6",
          writes=["the text chat switch"]),
    ]),
    "shared-input_binds": ([a for a in NOT_HD if a not in ("continue", "hollow-halls-progression")], [
        F("Keys and controller buttons you can rebind, hidden from the game while the mod uses them", "1-6"),
    ]),
    "shared-kiln_controls": ([a for a in NOT_HD if a != "worst-map-mod"], [
        F("Settings, keys and a pause-menu switch in Kiln, with settings kept across updates", "1-12", quiet=True),
    ]),
    "shared-layout": (EVERY, [
        F("Finds what it needs in the running game build and switches off what an update broke", "1-6", quiet=True),
    ]),
    "shared-native_panel": (["air-time-enshrouded", "deshrouded", "radiance"], [
        F("Its panel looks like the game's Settings screen", "1-3", writes=["key hints"]),
    ]),
    "shared-scan": (["enshrouded-quick-deposit", "find-enshrouded", "worst-map-mod"], [
        F("Its older hook helpers: hooks, calls and finding code and data by name", "1-8", quiet=True),
    ]),
    "shared-ui_commands": (["continue", "embervale-teleport", "greeneyes-autoloot-enshrouded", "hollow-halls-progression",
                            "radiance"], [
        F("Makes the game do what its menus would (send chat, move items, open screens)", "1-3"),
    ]),
    "shared-game_bindings": (["air-time-enshrouded", "town-portals-enshrouded", "worst-map-mod"], [
        F("Follows the keys and buttons you set in the game", "1-3"),
    ]),
    "shared-game_hints": (["air-time-enshrouded", "enshrouded-quick-deposit", "find-enshrouded",
                           "greeneyes-autoloot-enshrouded", "town-portals-enshrouded", "worst-map-mod"], [
        F("Button tips drawn like the game's own", "1-5"),
    ]),
}
