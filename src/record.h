// SPDX-License-Identifier: MIT
// What each Greeneye mod asked for and what the adapter made of it: every signature it looked up, every hook, redirected call and
// code change, with the route it took. Written while a mod starts, reloads or patches code, never from a call the game makes.
// The report (src/report/) is made from it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kgreeneye::record {

// How a place a mod asked for was done, best first.
enum class Route : uint8_t {
    Wrap,      // a wrapper on a function Kiln lists (kiln.gate.functions wrap)
    Link,      // a link in Kiln's hook chain on a function of the game (kiln.hooks raw_detour)
    Foreign,   // the same on a function of another DLL (kiln.hooks open_module)
    CallSite,  // one call in the game's code leads to the mod (Greeneye's own patch), noted with the Gate
    OwnJump,   // Greeneye's own jump into the code, noted with the Gate
    Patch,     // bytes of the game's code the mod changed by itself, noted with the Gate
    Refused,   // not done
};
const char* word(Route r);  // "function", "hook chain", "other DLL", "call site", "own jump", "code patch", "refused"

struct Place {
    std::string mod;           // the mod's id; the adapter's own safe point: empty
    unsigned generation = 0;
    Route route = Route::Refused;
    bool call = false;         // the mod asked for one call (redirectCall), not for a function (hook)
    uintptr_t at = 0;          // the address it named: the function or the call
    uintptr_t function = 0;    // the function that is reached there: `at`, or what the call calls; 0: not known
    std::string module;        // the other DLL's file name (Foreign), else empty
    std::string why;           // why no better route; empty: this is the one that was wanted
};

struct Lookup {
    std::string mod;
    unsigned generation = 0;
    std::string pattern;
    uintptr_t at = 0;  // 0: not found
};

// A call the mod read itself out of the code (host->read of an E8/E9 or its operand): the function it leads to.
struct CallRead {
    std::string mod;
    unsigned generation = 0;
    uintptr_t at = 0, function = 0;
};

// Any thread. They take the record's own lock only, and never throw: without memory the row is lost, nothing else.
void placed(const Place& p);
void looked_up(const std::string& mod, unsigned generation, const char* pattern, uintptr_t at);
void read_code(const std::string& mod, unsigned generation, uintptr_t at, const void* bytes, size_t n);

struct Snapshot {
    std::vector<Place> places;
    std::vector<Lookup> lookups;
    std::vector<CallRead> calls;
};
Snapshot snapshot();

}  // namespace kgreeneye::record
