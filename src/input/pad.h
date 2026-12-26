// SPDX-License-Identifier: MIT
// Controllers: while Kiln has the input, a mod's detour of XInput is left out and the mod's own reads see an idle pad.
// No Windows headers here so host-only tests of hot.cpp and src/imports/bind.cpp compile without pad.cpp.
#pragma once

#include <cstddef>

namespace kgreeneye::input {

// Maximum simultaneous XInput hook slots wrapped for capture; hooks past this fall back to today's direct hook.
inline constexpr size_t kPadSlots = 64;

// Wired by pad.cpp when linked into the adapter (or tests/pad). Null in standalone host/record tests that do not link
// pad.cpp, where every hook behaves exactly as before.
struct PadHook {
    // If `target` is XInputGetState or ordinal 100 in a loaded XInput DLL and kiln.ui is active, claims a slot (>= 0),
    // writes our detour to *detour_out and our original wrapper to *orig_out. Returns -1 otherwise or when full.
    int (*claim)(const void* target, void** detour_out, void** orig_out) = nullptr;
    // Returns our detour function for a previously claimed slot (for OwnSlot on hot reload).
    void* (*detour_of)(int slot) = nullptr;
    // Sets the real continuation/trampoline (`s->base`) behind a claimed slot before returning the original to the mod.
    void (*bind_next)(int slot, void* real_next) = nullptr;
    // On Swap: sets the mod's active detour (or null to pass through when a reload dropped the hook).
    void (*activate)(int slot, void* mod_detour) = nullptr;
    // On Refuse (TryHook failed before returning to the mod): recycles the slot.
    void (*release)(int slot) = nullptr;
};
inline PadHook g_pad_hook{};

// Wired by pad.cpp: wraps winmm!joyGetPosEx returned from a mod's GetProcAddress when kiln.ui is active.
inline void* (*g_wrap_joy_get_pos_ex)(void* real) = nullptr;

}  // namespace kgreeneye::input
