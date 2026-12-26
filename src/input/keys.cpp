// SPDX-License-Identifier: MIT
#include "keys.h"

#include <atomic>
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
// made while Kiln held the input.
void snapshot_domain(Domain& d, bool mouse) noexcept {
    const DWORD err = ::GetLastError();
    uint64_t async_down[4]{};
    uint64_t sync_down[4]{};
    BYTE ks[256]{};
    const bool have_ks = call_keyboard(ks) != FALSE;

    auto inspect = [&](int vk) noexcept {
        const auto u = static_cast<unsigned>(vk);
        const uint64_t bit = uint64_t{1} << (u & 63);
        const bool ad = (call_async(vk) & 0x8000) != 0;
        const bool sd = have_ks ? ((ks[u] & 0x80u) != 0) : ((call_key(vk) & 0x8000) != 0);
        if (ad) async_down[u >> 6] |= bit;
        if (ad || sd) sync_down[u >> 6] |= bit;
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

void test_set_backend(const Backend* backend) noexcept {
    g_async_fn.store(backend ? backend->async_key : nullptr, std::memory_order_release);
    g_key_fn.store(backend ? backend->key : nullptr, std::memory_order_release);
    g_kbd_fn.store(backend ? backend->keyboard : nullptr, std::memory_order_release);
}

void test_reset() noexcept {
    g_mouse.reset();
    g_keys.reset();
}

}  // namespace kgreeneye::input::keys
