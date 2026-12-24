// SPDX-License-Identifier: MIT
// gate: binder raw (reads code bytes it is given; no game access)
// Is a prologue a mod hands to hook() only the function's own first instructions, made movable? Then the function can be linked
// like any other: Kiln's chain makes its own way back and the mod's copy is not needed. No Windows here (host tests).
#pragma once

#include <cstddef>
#include <cstdint>

namespace kgreeneye {

// `original`: the game's bytes at `address`, the `len` bytes the hook takes. `prologue`: what the mod hands over. True only
// when the prologue is those instructions, each byte for byte the same or one of the rewrites that reach the same address from
// anywhere (same_code.cpp names them). Anything it cannot decide: false.
bool same_code(const uint8_t* original, uintptr_t address, size_t len, const uint8_t* prologue, size_t prologue_len);

// The length of the instruction at `code` (`n` bytes there), for what function prologues are made of; 0: not one it knows.
size_t instruction_length(const uint8_t* code, size_t n);

}  // namespace kgreeneye
