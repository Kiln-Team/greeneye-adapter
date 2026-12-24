// SPDX-License-Identifier: MIT
// gate: binder raw (reads the code and data bytes it is given; no game access)
// What names a function in the exe: the calls, jumps and lea of its code, and the absolute pointers of its code and data. A
// redirected call may become a hook on the function itself only when that one call is all there is. No Windows here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace kgreeneye::callgraph {

struct Bytes {
    uintptr_t at = 0;              // where these bytes are
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct Refs {
    uint32_t calls = 0;     // E8 rel32 that reach it
    uintptr_t call = 0;     // the last of them
    uint32_t jumps = 0;     // E9 and conditional jumps (rel32), and lea
    uint32_t pointers = 0;  // its address as eight bytes, in code or data
};

// One pass over everything, for all targets at once: every byte of `code` is tried as the start of a call, jump or lea, every
// byte of `code` and `data` as the start of a pointer. A byte pattern that only looks like one of these can only add to a
// count, so it can only make the answer "no".
std::vector<Refs> references(std::span<const Bytes> code, std::span<const Bytes> data, std::span<const uintptr_t> targets);

// Null: the call at `site` is all that names the function; else why not (static text).
const char* only_call(const Refs& r, uintptr_t site);

}  // namespace kgreeneye::callgraph
