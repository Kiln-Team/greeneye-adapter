// SPDX-License-Identifier: MIT
#include "record.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>

namespace kgreeneye::record {

namespace {

constexpr size_t kMaxMods = 256;

struct Rows {
    std::vector<Place> places;
    std::vector<Lookup> lookups;
    std::vector<CallRead> calls;
    std::vector<Note> notes;
};

std::mutex g_mu;
std::map<std::string, Rows> g_mods;  // by id
size_t g_dropped = 0;
std::atomic<uint64_t> g_revision{0};

// fn(rows of `mod`) under the lock; it says whether the record now says something new. Never throws.
template <class Fn>
void update(const std::string& mod, Fn fn) noexcept {
    try {
        std::lock_guard lock(g_mu);
        auto it = g_mods.find(mod);
        if (it == g_mods.end()) {
            if (g_mods.size() >= kMaxMods) {
                ++g_dropped;
                return;
            }
            it = g_mods.emplace(mod, Rows{}).first;
        }
        if (fn(it->second)) g_revision.fetch_add(1, std::memory_order_relaxed);
    } catch (...) {
    }
}

template <class Row>
bool append(std::vector<Row>& rows, Row row, size_t most) {
    if (rows.size() >= most) {
        ++g_dropped;
        return false;
    }
    rows.push_back(std::move(row));
    return true;
}

// One row per changed range of code: ranges that overlap or touch are the same place.
bool patched(Rows& rows, Place p) {
    uintptr_t lo = p.at, hi = p.at + p.bytes;
    bool restored = p.restored;
    unsigned count = 1;
    bool same = false;  // the one row there was already says this
    size_t merged = 0;
    for (size_t i = 0; i < rows.places.size();) {
        const Place& q = rows.places[i];
        if (q.route != Route::Patch || q.at > hi || lo > q.at + q.bytes) {
            ++i;
            continue;
        }
        // A part of the old range that this change does not reach keeps what was said about it.
        if (q.at < p.at || q.at + q.bytes > p.at + p.bytes) restored = restored && q.restored;
        same = q.at == p.at && q.bytes == p.bytes && q.restored == p.restored && q.generation == p.generation;
        lo = (std::min)(lo, q.at);
        hi = (std::max)(hi, q.at + q.bytes);
        count += q.count;
        if (!p.function) p.function = q.function;
        ++merged;
        rows.places.erase(rows.places.begin() + static_cast<std::ptrdiff_t>(i));
    }
    p.at = lo;
    p.bytes = hi - lo;
    p.restored = restored;
    p.count = count;
    return append(rows.places, std::move(p), kMaxPlaces) && !(merged == 1 && same);
}

bool byte_pattern(std::string_view s) {
    return !s.empty() && s.size() <= kMaxPattern && s.find_first_not_of("0123456789abcdefABCDEF? \t\r\n") == std::string_view::npos;
}

}  // namespace

const char* word(Route r) {
    switch (r) {
        case Route::Wrap: return "function";
        case Route::Call: return "named call";
        case Route::Link: return "hook chain";
        case Route::Foreign: return "other DLL";
        case Route::CallSite: return "call site";
        case Route::OwnJump: return "own jump";
        case Route::Patch: return "code patch";
        case Route::Refused: break;
    }
    return "refused";
}

void placed(const Place& place) {
    update(place.mod, [&](Rows& rows) {
        Place p = place;
        p.count = 1;
        if (p.route == Route::Patch) return patched(rows, std::move(p));
        auto here = [&](const Place& q) { return q.route != Route::Patch && q.call == p.call && q.at == p.at; };
        // What an earlier generation of the mod was given for this place is over. A refusal says nothing about the
        // generation that still runs (a reload that is declined leaves it as it was).
        const auto older = std::erase_if(rows.places, [&](const Place& q) {
            return here(q) && q.generation < p.generation && (p.route != Route::Refused || q.route == Route::Refused);
        });
        for (Place& q : rows.places) {
            // Refused and done stay apart: a second request the adapter turned down does not undo the first.
            if (!here(q) || (q.route == Route::Refused) != (p.route == Route::Refused)) continue;
            const bool differs = q.route != p.route || q.function != p.function || q.module != p.module || q.why != p.why;
            p.count = q.count + 1;
            q = std::move(p);
            return differs;
        }
        return append(rows.places, std::move(p), kMaxPlaces) || older > 0;
    });
}

void looked_up(const std::string& mod, unsigned generation, const char* pattern, uintptr_t at) {
    update(mod, [&](Rows& rows) {
        // A signature is bytes of code; whatever else came in is not ours to keep.
        std::string_view s = pattern ? std::string_view(pattern, ::strnlen(pattern, kMaxPattern + 1)) : std::string_view();
        if (!byte_pattern(s)) s = "(not a byte pattern)";
        for (Lookup& q : rows.lookups) {
            if (q.at != at || q.pattern != s) continue;
            q.generation = generation;
            ++q.count;
            return false;
        }
        return append(rows.lookups, Lookup{mod, generation, std::string(s), at}, kMaxLookups);
    });
}

void read_code(const std::string& mod, unsigned generation, uintptr_t at, const void* bytes, size_t n) {
    const auto* b = static_cast<const uint8_t*>(bytes);
    if (!b || n < 5 || (b[0] != 0xE8 && b[0] != 0xE9)) return;
    int32_t d;
    std::memcpy(&d, b + 1, 4);
    const uintptr_t function = at + 5 + static_cast<intptr_t>(d);
    update(mod, [&](Rows& rows) {
        for (CallRead& q : rows.calls) {
            if (q.at != at || q.function != function) continue;
            q.generation = generation;
            ++q.count;
            return false;
        }
        return append(rows.calls, CallRead{mod, generation, at, function}, kMaxCalls);
    });
}

void noted(const std::string& mod, unsigned generation, const char* text) {
    if (!text || !*text) return;
    update(mod, [&](Rows& rows) {
        for (Note& q : rows.notes) {
            if (q.text != text) continue;
            q.generation = generation;
            return false;
        }
        return append(rows.notes, Note{mod, generation, text}, kMaxNotes);
    });
}

uint64_t revision() { return g_revision.load(std::memory_order_relaxed); }

Snapshot snapshot() {
    std::lock_guard lock(g_mu);
    Snapshot all;
    for (const auto& [id, rows] : g_mods) {
        all.places.insert(all.places.end(), rows.places.begin(), rows.places.end());
        all.lookups.insert(all.lookups.end(), rows.lookups.begin(), rows.lookups.end());
        all.calls.insert(all.calls.end(), rows.calls.begin(), rows.calls.end());
        all.notes.insert(all.notes.end(), rows.notes.begin(), rows.notes.end());
    }
    all.dropped = g_dropped;
    return all;
}

void clear() {
    std::lock_guard lock(g_mu);
    g_mods.clear();
    g_dropped = 0;
    g_revision.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace kgreeneye::record
