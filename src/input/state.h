// SPDX-License-Identifier: MIT
// Does Kiln have the player's input right now? A Greeneye mod asks Windows for keys and buttons by itself and so hears what
// is typed into a Kiln page. The parts that stand between a mod and Windows (keys and window: src/imports/, controllers:
// src/input/) ask here first. Any thread; one atomic load, and at most once per clock tick (about 16 ms) a question to Kiln.
#pragma once

struct KilnUiApi;
struct KilnUiWidgetsApi;

namespace kgreeneye::input {

// Before the first mod starts. Null, or never called (the server, a Kiln without kiln.ui): Kiln never has the input.
// `widgets` (kiln.ui.widgets; may be null) also tells of a text field in a Kiln window that leaves the rest to the game.
void use(const KilnUiApi* ui, const KilnUiWidgetsApi* widgets = nullptr);

// True once use() was given a kiln.ui with status (false on a server or without kiln.ui).
bool available();

// A Kiln screen takes mouse, keyboard and controllers from the game.
bool captured();
// No key press is meant for a mod: captured(), or Kiln's menu, page or wheel is up, or the player types into the game's chat
// or into a text field of a Kiln window.
bool keys_blocked();

}  // namespace kgreeneye::input
