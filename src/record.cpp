// SPDX-License-Identifier: MIT
#include "record.h"

#include <cstring>
#include <mutex>
#include <utility>

namespace kgreeneye::record {

namespace {
std::mutex g_mu;
Snapshot g_all;

template <class Row>
void add(std::vector<Row>& to, Row&& row) noexcept {
    try {
        std::lock_guard lock(g_mu);
        to.push_back(std::move(row));
    } catch (...) {
    }
}
}  // namespace

const char* word(Route r) {
    switch (r) {
        case Route::Wrap: return "function";
        case Route::Link: return "hook chain";
        case Route::Foreign: return "other DLL";
        case Route::CallSite: return "call site";
        case Route::OwnJump: return "own jump";
        case Route::Patch: return "code patch";
        case Route::Refused: break;
    }
    return "refused";
}

void placed(const Place& p) {
    try {
        add(g_all.places, Place(p));
    } catch (...) {
    }
}

void looked_up(const std::string& mod, unsigned generation, const char* pattern, uintptr_t at) {
    try {
        add(g_all.lookups, Lookup{mod, generation, pattern ? pattern : "", at});
    } catch (...) {
    }
}

void read_code(const std::string& mod, unsigned generation, uintptr_t at, const void* bytes, size_t n) {
    const auto* b = static_cast<const uint8_t*>(bytes);
    if (!b || n < 5 || (b[0] != 0xE8 && b[0] != 0xE9)) return;  // operands read alone: lane 2
    int32_t d;
    std::memcpy(&d, b + 1, 4);
    try {
        add(g_all.calls, CallRead{mod, generation, at, at + 5 + static_cast<intptr_t>(d)});
    } catch (...) {
    }
}

Snapshot snapshot() {
    std::lock_guard lock(g_mu);
    return g_all;
}

}  // namespace kgreeneye::record
