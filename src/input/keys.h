// SPDX-License-Identifier: MIT
// Asked keys (GetAsyncKeyState, GetKeyState, GetKeyboardState): while Kiln has the input, a mod sees nothing pressed.
// Mouse buttons follow input::captured(), all other keys follow input::keys_blocked(). A key still down when Kiln lets
// go stays withheld until it has come up once. Lock-free, any thread, preserves GetLastError.
#pragma once

#include <windows.h>

namespace kgreeneye::input::keys {

SHORT WINAPI async_key_state(int vk) noexcept;
SHORT WINAPI key_state(int vk) noexcept;
BOOL WINAPI keyboard_state(PBYTE out) noexcept;

// Called by window.cpp when it observes Kiln's state, so a blocked -> unblocked transition snapshots held keys right
// away even before a mod polls them.
void observe(bool captured, bool keys_blocked) noexcept;

// Once per frame of the game's UI, always on the same thread: notices that Kiln took or gave back the input, and that a
// withheld key came up, also while no mod asks. Without it a mod that asks rarely loses the player's next press of that
// key. Two atomic loads when nothing is withheld.
void step() noexcept;

// Keys and buttons (by virtual key code) that are down now and were pressed for Kiln: a listener that starts now
// (window.cpp) must not get their release either.
void held_for_kiln(bool (&down)[256]) noexcept;

// For tests only: stand-in Windows functions (null = real user32) and a clean slate.
struct Backend {
    SHORT(WINAPI* async_key)(int) = nullptr;
    SHORT(WINAPI* key)(int) = nullptr;
    BOOL(WINAPI* keyboard)(PBYTE) = nullptr;
};
void test_set_backend(const Backend* backend) noexcept;
void test_reset() noexcept;

}  // namespace kgreeneye::input::keys
