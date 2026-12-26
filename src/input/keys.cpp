// SPDX-License-Identifier: MIT
#include "keys.h"

#include <atomic>
#include <bit>
#include <cstdint>

#include "state.h"

namespace kgreeneye::input::keys {
namespace {

constexpr uint8_t kIdle = 0, kBlocked = 1, kSnapping = 2;

struct Bits256 {
    std::atomic<uint64_t> w[4]{};

    bool test(int vk) const noexcept {
        const auto u = static_cast<unsigned>(vk);
        return (w[u >> 6].load(std::memory_order_acquire) & (uint64_t{1} << (u & 63))) != 0;
    }
    void clear_bit(int vk) noexcept {
        const auto u = static_cast<unsigned>(vk);
        w[u >> 6].fetch_and(~(uint64_t{1} << (u & 63)), std::memory_order_acq_rel);
    }
    void or_words(const uint64_t (&add)[4]) noexcept {
        for (int i = 0; i < 4; ++i)
            if (add[i]) w[i].fetch_or(add[i], std::memory_order_release);
    }
    void reset() noexcept {
        for (int i = 0; i < 4; ++i) w[i].store(0, std::memory_order_release);
    }
};

struct Domain {
    std::atomic<uint8_t> state{kIdle};
    Bits256 async_latch;
    Bits256 sync_latch;

    void reset() noexcept {
        state.store(kIdle, std::memory_order_release);
        async_latch.reset();
        sync_latch.reset();
    }
};

Domain g_mouse;
Domain g_keys;

// For step(): is anything latched, and since when each latched key is up (GetTickCount, never 0; 0: not seen up yet).
std::atomic<bool> g_latched{false};
std::atomic<DWORD> g_up_since[256]{};
// GetKeyState follows the messages the asking thread has read, a little behind the key itself. Its latch stays this long
// after the key came up, so a late "still down" is no new press.
constexpr DWORD kQueueMs = 100;

std::atomic<SHORT(WINAPI*)(int)> g_async_fn{nullptr};
std::atomic<SHORT(WINAPI*)(int)> g_key_fn{nullptr};
std::atomic<BOOL(WINAPI*)(PBYTE)> g_kbd_fn{nullptr};

constexpr bool is_mouse_vk(int vk) noexcept {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
}

SHORT call_async(int vk) noexcept {
    const auto fn = g_async_fn.load(std::memory_order_acquire);
    return fn ? fn(vk) : ::GetAsyncKeyState(vk);
}
SHORT call_key(int vk) noexcept {
    const auto fn = g_key_fn.load(std::memory_order_acquire);
    return fn ? fn(vk) : ::GetKeyState(vk);
}
BOOL call_keyboard(PBYTE out) noexcept {
    const auto fn = g_kbd_fn.load(std::memory_order_acquire);
    return fn ? fn(out) : ::GetKeyboardState(out);
}

// Runs once when a domain leaves the blocked state: latches every key in the domain that is still physically or
// queue-down (e.g. Esc closing Kiln's menu or Enter submitting chat) and drains GetAsyncKeyState's bit 0 for taps
// made while Kiln held the input. A tapped key is up already, but a thread that is behind with its messages may still
// read it as down (GetKeyState): it stays withheld there until step() or the thread's own answer says it is up.
void snapshot_domain(Domain& d, bool mouse) noexcept {
    const DWORD err = ::GetLastError();
    uint64_t async_down[4]{};
    uint64_t sync_down[4]{};
    BYTE ks[256]{};
    const bool have_ks = call_keyboard(ks) != FALSE;

    auto inspect = [&](int vk) noexcept {
        const auto u = static_cast<unsigned>(vk);
        const uint64_t bit = uint64_t{1} << (u & 63);
        const SHORT now = call_async(vk);
        const bool ad = (now & 0x8000) != 0;
        const bool sd = have_ks ? ((ks[u] & 0x80u) != 0) : ((call_key(vk) & 0x8000) != 0);
        if (ad) async_down[u >> 6] |= bit;
        if (ad || sd || (now & 1)) {
            sync_down[u >> 6] |= bit;
            g_up_since[u].store(0, std::memory_order_relaxed);
        }
    };

    if (mouse) {
        static constexpr int kMouseVks[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
        for (int vk : kMouseVks) inspect(vk);
    } else {
        for (int vk = 1; vk < 256; ++vk)
            if (!is_mouse_vk(vk)) inspect(vk);
    }

    d.async_latch.or_words(async_down);
    d.sync_latch.or_words(sync_down);
    if (sync_down[0] | sync_down[1] | sync_down[2] | sync_down[3]) g_latched.store(true, std::memory_order_release);
    uint8_t expected = kSnapping;
    d.state.compare_exchange_strong(expected, kIdle, std::memory_order_acq_rel, std::memory_order_acquire);
    ::SetLastError(err);
}

// Advances `d` for the current `blocked` flag. Returns true if calls in this domain must be withheld right now.
// Wait-free: if another thread is mid-snapshot, returns true rather than spinning (safe even under SuspendThread).
bool advance(Domain& d, bool mouse, bool blocked) noexcept {
    if (blocked) {
        d.state.store(kBlocked, std::memory_order_release);
        return true;
    }
    uint8_t s = d.state.load(std::memory_order_acquire);
    if (s == kIdle) return false;
    if (s == kSnapping) return true;
    if (d.state.compare_exchange_strong(s, kSnapping, std::memory_order_acq_rel, std::memory_order_acquire)) {
        snapshot_domain(d, mouse);
        return d.state.load(std::memory_order_acquire) != kIdle;
    }
    return true;
}

// Lets go of the latched keys of `d` that are up. Asks Windows only for latched keys: GetAsyncKeyState's bit 0 ("pressed
// since the last question") of all others belongs to the mods. Returns true while something stays latched.
bool sweep(Domain& d) noexcept {
    bool left = false;
    for (int i = 0; i < 4; ++i) {
        const uint64_t async_bits = d.async_latch.w[i].load(std::memory_order_acquire);
        uint64_t bits = async_bits | d.sync_latch.w[i].load(std::memory_order_acquire);
        for (; bits; bits &= bits - 1) {
            const int bit = std::countr_zero(bits), vk = i * 64 + bit;
            const DWORD now = ::GetTickCount() | 1;
            DWORD since = g_up_since[vk].load(std::memory_order_relaxed);
            if ((async_bits >> bit) & 1 || !since) {
                if (call_async(vk) & 0x8000) {
                    left = true;
                    continue;
                }
                d.async_latch.clear_bit(vk);
                g_up_since[vk].store(since = now, std::memory_order_relaxed);
            }
            if (now - since >= kQueueMs) d.sync_latch.clear_bit(vk);
            else left = true;
        }
    }
    return left;
}

}  // namespace

SHORT WINAPI async_key_state(int vk) noexcept {
    const bool cap = input::captured();
    const bool kb = cap || input::keys_blocked();
    const bool mouse_blocked = advance(g_mouse, true, cap);
    const bool keys_blocked = advance(g_keys, false, kb);
    const bool mouse = is_mouse_vk(vk);
    const bool blocked = mouse ? mouse_blocked : keys_blocked;
    if (vk < 0 || vk >= 256) return blocked ? 0 : call_async(vk);
    if (blocked) return 0;
    Domain& d = mouse ? g_mouse : g_keys;
    const bool async_latched = d.async_latch.test(vk);
    const bool sync_latched = d.sync_latch.test(vk);
    if (!async_latched && !sync_latched) return call_async(vk);
    const DWORD err = ::GetLastError();
    const SHORT raw = call_async(vk);
    if ((raw & 0x8000) == 0) {
        if (async_latched) d.async_latch.clear_bit(vk);
        // Also clear sync_latch once queue state agrees the key is up, so a mod that only polls GetKeyState /
        // GetKeyboardState on a later chord (e.g. Shift+Tab) does not stay latched after the release.
        if (sync_latched && (call_key(vk) & 0x8000) == 0) d.sync_latch.clear_bit(vk);
    }
    ::SetLastError(err);
    return async_latched ? 0 : raw;  // withheld while async_latched (also suppresses stale bit 0 on clearing release)
}

SHORT WINAPI key_state(int vk) noexcept {
    const bool cap = input::captured();
    const bool kb = cap || input::keys_blocked();
    const bool mouse_blocked = advance(g_mouse, true, cap);
    const bool keys_blocked = advance(g_keys, false, kb);
    const bool mouse = is_mouse_vk(vk);
    const bool blocked = mouse ? mouse_blocked : keys_blocked;
    if (vk < 0 || vk >= 256) return blocked ? 0 : call_key(vk);
    if (blocked) return 0;
    Domain& d = mouse ? g_mouse : g_keys;
    if (!d.sync_latch.test(vk)) return call_key(vk);
    const DWORD err = ::GetLastError();
    const SHORT raw = call_key(vk);
    if ((raw & 0x8000) != 0) {
        ::SetLastError(err);
        return 0;
    }
    d.sync_latch.clear_bit(vk);
    ::SetLastError(err);
    return raw;
}

BOOL WINAPI keyboard_state(PBYTE out) noexcept {
    const BOOL ok = call_keyboard(out);
    if (!ok || !out) return ok;
    const DWORD err = ::GetLastError();
    const bool cap = input::captured();
    const bool kb = cap || input::keys_blocked();
    const bool mouse_blocked = advance(g_mouse, true, cap);
    const bool keys_blocked = advance(g_keys, false, kb);
    for (int vk = 0; vk < 256; ++vk) {
        const bool mouse = is_mouse_vk(vk);
        Domain& d = mouse ? g_mouse : g_keys;
        if (mouse ? mouse_blocked : keys_blocked) {
            out[vk] = 0;
        } else if (d.sync_latch.test(vk)) {
            if (out[vk] & 0x80u) out[vk] = 0;
            else d.sync_latch.clear_bit(vk);
        }
    }
    ::SetLastError(err);
    return ok;
}

void observe(bool captured, bool keys_blocked) noexcept {
    (void)advance(g_mouse, true, captured);
    (void)advance(g_keys, false, captured || keys_blocked);
}

void step() noexcept {
    const bool cap = input::captured();
    observe(cap, input::keys_blocked());
    if (!g_latched.load(std::memory_order_acquire)) return;
    const DWORD err = ::GetLastError();
    g_latched.store(false, std::memory_order_release);  // first, so that a snapshot on another thread is not lost
    const bool mouse = sweep(g_mouse), keys = sweep(g_keys);
    if (mouse || keys) g_latched.store(true, std::memory_order_release);
    ::SetLastError(err);
}

void held_for_kiln(bool (&down)[256]) noexcept {
    const DWORD err = ::GetLastError();
    const bool cap = input::captured();
    observe(cap, input::keys_blocked());
    for (int vk = 0; vk < 256; ++vk) {
        const Domain& d = is_mouse_vk(vk) ? g_mouse : g_keys;
        down[vk] = vk != 0 && (d.async_latch.test(vk) || d.state.load(std::memory_order_acquire) != kIdle) &&
                   (call_async(vk) & 0x8000) != 0;
    }
    ::SetLastError(err);
}

void test_set_backend(const Backend* backend) noexcept {
    g_async_fn.store(backend ? backend->async_key : nullptr, std::memory_order_release);
    g_key_fn.store(backend ? backend->key : nullptr, std::memory_order_release);
    g_kbd_fn.store(backend ? backend->keyboard : nullptr, std::memory_order_release);
}

void test_reset() noexcept {
    g_mouse.reset();
    g_keys.reset();
    g_latched.store(false, std::memory_order_release);
    for (auto& since : g_up_since) since.store(0, std::memory_order_relaxed);
}

}  // namespace kgreeneye::input::keys
