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

// May a mod's prologue run from anywhere for as long as the game runs (kiln.hooks raw_detour_ex)? Every instruction is one
// instruction_length knows, jumps land inside the bytes, an operand relative to the code is the address of a call or a jump and
// lies inside them too, and nothing in them is an address in [lo, hi), the mod's own module. Null: it may; else why not.
const char* prologue_reason(const uint8_t* prologue, size_t len, uintptr_t lo, uintptr_t hi);

// The length of the instruction at `code` (`n` bytes there), for what function prologues are made of; 0: not one it knows.
size_t instruction_length(const uint8_t* code, size_t n);

}  // namespace kgreeneye
