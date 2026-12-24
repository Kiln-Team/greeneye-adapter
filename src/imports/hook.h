// SPDX-License-Identifier: MIT
// The one call hot.cpp's Load makes into the parts that watch a mod: its DLL is loaded and its GreeneyeHost is filled, and
// GreeneyeModStart has not run. No dependency: without a watcher (the other host tests) nothing happens.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace kgreeneye::imports {

struct Loaded {
    void* module;          // the mod's DLL, mapped
    const std::string& id;
    size_t index;          // the mod's index (ModInfo)
    unsigned generation;
    uint8_t* (**find)(const char* pattern, void* module);  // this generation's GreeneyeHost find and read:
    void (**read)(const void* at, void* out, size_t n);    // they may be wrapped
};

inline void (*on_loaded)(const Loaded& mod) = nullptr;

}  // namespace kgreeneye::imports
