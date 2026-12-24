// SPDX-License-Identifier: MIT
// The changes a mod makes to the game's code by itself. A mod opens a range of .text for writing, writes, and closes it: the
// bytes are kept when it opens and compared when it closes, flushes or has written through WriteProcessMemory. Every run of
// bytes that changed is told on; nothing is stopped or put back. Bytes the adapter or Kiln wrote meanwhile are not the mod's.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace kgreeneye::patches {

struct Change {
    int mod = 0;                         // the index bind() was given
    uintptr_t at = 0;
    std::vector<uint8_t> before, after;  // the same length, at most kMaxRun
    bool restored = false;               // `after` is the exe's own code
};

struct Env {
    uintptr_t text = 0;  // the exe's code: nothing outside it is looked at
    size_t text_size = 0;
    bool (*read)(uintptr_t at, void* out, size_t n) = nullptr;      // the live bytes
    bool (*original)(uintptr_t at, void* out, size_t n) = nullptr;  // the exe file's; null or false: unknown
    bool (*kilns)(uintptr_t at, size_t n) = nullptr;                // every byte here that is not the exe's is Kiln's
    void (*changed)(const Change&) = nullptr;
    void (*unwatched)(int mod) = nullptr;                           // some of its changes are not told: too large, too many
};

constexpr size_t kMaxRange = 1u << 20, kMaxOpen = 8u << 20, kMaxRuns = 256, kMaxRun = 4096, kMergeGap = 8;
constexpr size_t kHeldSteps = 256, kHeldBytes = 16u << 10;  // what hold() has room for

void setup(const Env& env);
bool writable(uint32_t protect);  // a PAGE_* value that lets the owner write

// Mod `mod` is about to make [at, at+n) writable, or to write it: the bytes as they are now are kept. True: some of it was
// open already (a write through WriteProcessMemory leaves it so). `was`: the n bytes from before, when they were kept earlier.
bool opening(int mod, uintptr_t at, size_t n, const uint8_t* was = nullptr);
// It has changed the protection of, flushed or written [at, at+n); n = 0: any of its ranges. What differs is told on.
// `keep`: it can still write there. Without it only [at, at+n) is closed: the rest of a range stays watched.
void touched(int mod, uintptr_t at, size_t n, bool keep);

// The same while the calling thread holds others suspended (The Worst Map Mod writes its patches like that). Any of those
// may hold a lock of the heap's, the adapter's or Kiln's, so waiting for one would stop the game for good: hold() only copies
// into memory that is there already, and release(), once the last of them runs again, does what was put off.
enum class Step { Opening, Writing, Touched, Closed };  // Writing: through WriteProcessMemory; Touched: flushed, or left open
void hold(int mod, uintptr_t at, size_t n, Step what);
void release();

void settle(int mod);                  // after GreeneyeModStart: tell what the still open ranges hold now
void ours(uintptr_t at, size_t n);     // the adapter has just written these bytes (a mod's hook)
void reset();                          // host tests

}  // namespace kgreeneye::patches
