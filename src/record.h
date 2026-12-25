// SPDX-License-Identifier: MIT
// What each Greeneye mod asked for and what the adapter made of it: every signature it looked up, every hook, redirected call and
// code change, with the route it took. Written while a mod starts, reloads or patches code, never from a call the game makes.
// The report (src/report/) is made from it.
//
// The record is bounded and keeps no data of the game or the player: code addresses, the mod's own byte patterns, and texts the
// adapter wrote itself. The same thing asked twice is one row with a count.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kgreeneye::record {

// How a place a mod asked for was done, best first.
enum class Route : uint8_t {
    Wrap,      // a wrapper on a function Kiln lists (kiln.gate.functions wrap)
    Call,      // a wrapper on one call Kiln names (kiln.gate.functions wrap_call)
    Link,      // a link in Kiln's hook chain on a function of the game (kiln.hooks raw_detour)
    Foreign,   // the same on a function of another DLL (kiln.hooks open_module)
    CallSite,  // one call in the game's code leads to the mod (Greeneye's own patch), noted with the Gate
    OwnJump,   // Greeneye's own jump into the code, noted with the Gate
    Patch,     // bytes of the game's code the mod changed by itself, noted with the Gate
    Refused,   // not done
};
const char* word(Route r);  // "function", "named call", "hook chain", "other DLL", "call site", "own jump", "code patch", "refused"

struct Place {
    std::string mod;           // the mod's id; the adapter's own safe point: empty
    unsigned generation = 0;
    Route route = Route::Refused;
    bool call = false;         // the mod asked for one call (redirectCall), not for a function (hook)
    uintptr_t at = 0;          // the address it named: the function or the call
    uintptr_t function = 0;    // the function that is reached there: `at`, or what the call calls; 0: not known
    std::string module;        // the other DLL's file name (Foreign), else empty
    std::string why;           // why no better route; empty: this is the one that was wanted
    // Patch rows only: the changed bytes are `bytes` long from `at`; `restored`: they are the game's own again.
    size_t bytes = 0;
    bool restored = false;
    unsigned count = 1;        // how often this row was recorded (the record counts; leave it)
};

struct Lookup {
    std::string mod;
    unsigned generation = 0;
    std::string pattern;  // a byte signature; anything else a mod passed is not kept
    uintptr_t at = 0;     // 0: not found
    unsigned count = 1;
};

// A call the mod read itself out of the code (host->read of an E8/E9 or its operand): the function it leads to.
struct CallRead {
    std::string mod;
    unsigned generation = 0;
    uintptr_t at = 0, function = 0;
    unsigned count = 1;
};

// Something about a mod worth a line that is no place in the game's code, in the adapter's words ("listens to the game window
// itself"). Never text a mod passed.
struct Note {
    std::string mod;
    unsigned generation = 0;
    std::string text;
};

// Any thread. They take the record's own lock only, and never throw: without memory the row is lost, nothing else.
void placed(const Place& p);
void looked_up(const std::string& mod, unsigned generation, const char* pattern, uintptr_t at);
void read_code(const std::string& mod, unsigned generation, uintptr_t at, const void* bytes, size_t n);
void noted(const std::string& mod, unsigned generation, const char* text);

// Goes up whenever a row appears or says something else than before (not for a count alone): the report is written again.
uint64_t revision();

// Rows kept per mod; more are counted as dropped.
constexpr size_t kMaxPlaces = 512, kMaxLookups = 1024, kMaxCalls = 1024, kMaxNotes = 32;
constexpr size_t kMaxPattern = 512;

struct Snapshot {
    std::vector<Place> places;
    std::vector<Lookup> lookups;
    std::vector<CallRead> calls;
    std::vector<Note> notes;
    size_t dropped = 0;  // rows that did not fit
};
Snapshot snapshot();

void clear();  // host tests

}  // namespace kgreeneye::record
