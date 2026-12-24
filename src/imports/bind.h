// SPDX-License-Identifier: MIT
// What a mod's DLL imports from Windows and the adapter wants to see goes through the adapter: only entries of that DLL's own
// import table change, each to a function that does what the Windows one does and then notes it. GetModuleHandle of
// kiln-greeneye.dll gives the adapter's module, so a mod finds kiln_greeneye_bridge here. The mod's GreeneyeHost find and
// read are wrapped too, for the record. A mod that gets a function through GetProcAddress itself is not seen.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "patches.h"

namespace kgreeneye::imports {

struct Watch {
    uintptr_t text = 0;  // the exe's code
    size_t text_size = 0;
    bool (*original)(uintptr_t at, void* out, size_t n) = nullptr;  // the exe file's bytes; may be null
    bool (*kilns)(uintptr_t at, size_t n) = nullptr;                // every byte here that is not the exe's is Kiln's; may be null
    void (*changed)(const std::string& id, unsigned generation, const patches::Change& change) = nullptr;
    void (*log)(const std::string& line) = nullptr;
};

// Before the first mod is loaded. From then on every loaded DLL (hook.h) is bound.
void install(const Watch& watch);
// After a mod's GreeneyeModStart: what it opened and left open.
void settle(size_t index);

// Mods with an index from here on are not watched (the bridge lookup still works for them).
constexpr size_t kWatched = 64;
// How many of one mod's finds and reads are noted per generation.
constexpr uint32_t kNotedReads = 4096;

}  // namespace kgreeneye::imports
