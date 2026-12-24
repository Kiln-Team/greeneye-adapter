// SPDX-License-Identifier: MIT
#include "patches.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace kgreeneye::patches {

namespace {

struct Open {
    int mod;
    uintptr_t at;
    std::vector<uint8_t> was;
    uintptr_t end() const { return at + was.size(); }
};

std::mutex g_mu;
Env g_env;
std::vector<Open> g_open;

// hold()'s steps, of one thread at a time: two that stop the others would stop each other.
struct Held {
    Step what;
    int mod;
    uintptr_t at;
    size_t n, bytes;  // `bytes`: where its bytes start in g_held_bytes
};
thread_local char t_me;                       // its address tells the threads apart
std::atomic<const void*> g_holder{nullptr};   // whose steps these are
Held g_held[kHeldSteps];
uint8_t g_held_bytes[kHeldBytes];
size_t g_steps = 0, g_used = 0;
int g_no_room = -1;                           // a mod with a step that did not fit

// [at, at+n) cut down to the exe's code. False: none of it is code. Needs no lock (setup() ran before any mod), so a mod
// that changes the protection of its own data every frame takes none.
bool clip(uintptr_t at, size_t n, uintptr_t& lo, uintptr_t& hi) {
    const uintptr_t end = n > UINTPTR_MAX - at ? UINTPTR_MAX : at + n;
    lo = (std::max)(at, g_env.text);
    hi = (std::min)(end, g_env.text + g_env.text_size);
    return n && lo < hi;
}

size_t open_bytes() {
    size_t n = 0;
    for (const Open& o : g_open) n += o.was.size();
    return n;
}

// What changed in `o` since it was kept, and keeps what is there now. False: more places than are told on.
bool compare(Open& o, std::vector<Change>& out) {
    bool all = true;
    std::vector<uint8_t> now(o.was.size());
    if (!g_env.read(o.at, now.data(), now.size())) return true;
    std::vector<std::pair<size_t, size_t>> runs;  // [first, past the last] changed byte of the mod's
    for (size_t i = 0; i < now.size();) {
        if (now[i] == o.was[i]) {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < now.size() && now[j] != o.was[j] && j - i < kMaxRun) ++j;
        if (!g_env.kilns || !g_env.kilns(o.at + i, j - i)) {
            // Near runs are one change (an instruction rewritten keeps some of its bytes).
            if (!runs.empty() && i - runs.back().second <= kMergeGap && j - runs.back().first <= kMaxRun) runs.back().second = j;
            else if (runs.size() < kMaxRuns) runs.emplace_back(i, j);
            else all = false;
        }
        i = j;
    }
    for (auto [a, b] : runs) {
        Change c;
        c.mod = o.mod;
        c.at = o.at + a;
        c.before.assign(o.was.begin() + static_cast<std::ptrdiff_t>(a), o.was.begin() + static_cast<std::ptrdiff_t>(b));
        c.after.assign(now.begin() + static_cast<std::ptrdiff_t>(a), now.begin() + static_cast<std::ptrdiff_t>(b));
        std::vector<uint8_t> file(b - a);
        c.restored = g_env.original && g_env.original(c.at, file.data(), file.size()) && file == c.after;
        out.push_back(std::move(c));
    }
    o.was = std::move(now);
    return all;
}

// The part of `o` from `lo` to `hi`, as an entry of its own.
Open part(const Open& o, uintptr_t lo, uintptr_t hi) {
    const auto from = o.was.begin() + static_cast<std::ptrdiff_t>(lo - o.at);
    return {o.mod, lo, std::vector<uint8_t>(from, from + static_cast<std::ptrdiff_t>(hi - lo))};
}

// Outside the lock: the Gate and the record take their own.
void tell(const std::vector<Change>& changes) {
    if (!g_env.changed) return;
    for (const Change& c : changes) g_env.changed(c);
}

}  // namespace

void setup(const Env& env) {
    std::lock_guard lock(g_mu);
    g_env = env;
}

bool writable(uint32_t protect) {
    const uint32_t p = protect & 0xFF;
    return p == 0x04 || p == 0x08 || p == 0x40 || p == 0x80;  // READWRITE, WRITECOPY and the two EXECUTE_ ones
}

bool opening(int mod, uintptr_t at, size_t n, const uint8_t* was) {
    bool open_before = false, too_large = false;
    uintptr_t lo = 0, hi = 0;
    if (!g_env.read || !clip(at, n, lo, hi)) return false;
    try {
        std::lock_guard lock(g_mu);
        for (const Open& o : g_open)
            if (o.mod == mod && o.at <= lo && hi <= o.end()) return true;
        // One range for everything of the mod's that overlaps or touches.
        uintptr_t first = lo, last = hi;
        for (const Open& o : g_open)
            if (o.mod == mod && o.at <= hi && lo <= o.end()) {
                first = (std::min)(first, o.at), last = (std::max)(last, o.end());
                open_before = open_before || (o.at < hi && lo < o.end());
            }
        if (last - first > kMaxRange || open_bytes() + (last - first) > kMaxOpen) {
            too_large = true;
        } else {
            Open all{mod, first, std::vector<uint8_t>(last - first)};
            if (g_env.read(first, all.was.data(), all.was.size())) {
                if (was) std::memcpy(all.was.data() + (lo - first), was + (lo - at), hi - lo);
                for (const Open& o : g_open)
                    if (o.mod == mod && o.at <= hi && lo <= o.end())
                        std::memcpy(all.was.data() + (o.at - first), o.was.data(), o.was.size());
                std::erase_if(g_open, [&](const Open& o) { return o.mod == mod && o.at <= hi && lo <= o.end(); });
                g_open.push_back(std::move(all));
            }
        }
    } catch (...) {
    }
    if (too_large && g_env.unwatched) g_env.unwatched(mod);
    return open_before;
}

void touched(int mod, uintptr_t at, size_t n, bool keep) {
    std::vector<Change> changes;
    bool all = true;
    uintptr_t lo = 0, hi = 0;
    if (!g_env.read || (n && !clip(at, n, lo, hi))) return;
    try {
        std::lock_guard lock(g_mu);
        std::vector<Open> rest;  // what stays open beside a part that was closed
        for (Open& o : g_open) {
            if (o.mod != mod || (n && (o.at >= hi || lo >= o.end()))) continue;
            all = compare(o, changes) && all;
            if (keep) continue;
            if (n && o.at < lo) rest.push_back(part(o, o.at, lo));
            if (n && hi < o.end()) rest.push_back(part(o, hi, o.end()));
            o.was.clear();
        }
        std::erase_if(g_open, [](const Open& o) { return o.was.empty(); });
        for (Open& o : rest) g_open.push_back(std::move(o));
    } catch (...) {
    }
    tell(changes);
    if (!all && g_env.unwatched) g_env.unwatched(mod);
}

void hold(int mod, uintptr_t at, size_t n, Step what) {
    uintptr_t lo = 0, hi = 0;
    if (!g_env.read || (n && !clip(at, n, lo, hi)) || (!n && what != Step::Touched)) return;
    const void* holder = nullptr;
    if (!g_holder.compare_exchange_strong(holder, &t_me) && holder != &t_me) return;
    const size_t bytes = what == Step::Opening || what == Step::Writing ? hi - lo : 0;
    if (g_steps == kHeldSteps || bytes > kHeldBytes - g_used) {
        g_no_room = mod;
        return;
    }
    if (bytes && !g_env.read(lo, g_held_bytes + g_used, bytes)) return;
    g_held[g_steps++] = {what, mod, lo, hi - lo, g_used};
    g_used += bytes;
}

void release() {
    if (g_holder.load() != &t_me) return;
    for (size_t i = 0; i < g_steps; ++i) {
        const Held& h = g_held[i];
        const bool open = (h.what == Step::Opening || h.what == Step::Writing) && opening(h.mod, h.at, h.n, g_held_bytes + h.bytes);
        if (h.what != Step::Opening) touched(h.mod, h.at, h.n, h.what == Step::Touched || open);
    }
    if (g_no_room >= 0 && g_env.unwatched) g_env.unwatched(g_no_room);
    g_steps = g_used = 0;
    g_no_room = -1;
    g_holder.store(nullptr);
}

void settle(int mod) { touched(mod, 0, 0, true); }

void ours(uintptr_t at, size_t n) {
    try {
        std::lock_guard lock(g_mu);
        for (Open& o : g_open) {
            const uintptr_t lo = (std::max)(at, o.at), hi = (std::min)(at + n, o.end());
            if (lo < hi && g_env.read) g_env.read(lo, o.was.data() + (lo - o.at), hi - lo);
        }
    } catch (...) {
    }
}

void reset() {
    std::lock_guard lock(g_mu);
    g_open.clear();
}

}  // namespace kgreeneye::patches
