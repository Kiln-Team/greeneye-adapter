// SPDX-License-Identifier: MIT
#include "window.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

#include "keys.h"
#include "state.h"

namespace kgreeneye::input::window {
namespace {

// Trivial Win32 SRWLOCK guard: never throws and has no static destructor hazard at process exit.
struct SrwGuard {
    SRWLOCK& lock;
    explicit SrwGuard(SRWLOCK& l) noexcept : lock(l) { ::AcquireSRWLockExclusive(&lock); }
    ~SrwGuard() noexcept { ::ReleaseSRWLockExclusive(&lock); }
    SrwGuard(const SrwGuard&) = delete;
    SrwGuard& operator=(const SrwGuard&) = delete;
};

constexpr size_t kMaxWndSlots = 256;
constexpr size_t kMaxHookSlots = 128;
constexpr size_t kMaxKnownBelow = 512;
constexpr int kMaxChainDepth = 64;

using ShutdownFn = BOOLEAN(NTAPI*)();
bool shutting_down() noexcept {
    static const ShutdownFn fn = []() noexcept -> ShutdownFn {
        HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<ShutdownFn>(reinterpret_cast<void*>(::GetProcAddress(ntdll, "RtlDllShutdownInProgress")))
                     : nullptr;
    }();
    return fn && fn() != 0;
}

std::atomic<RawInputFn> g_raw_input_fn{nullptr};

UINT call_raw_input(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT header) noexcept {
    const auto fn = g_raw_input_fn.load(std::memory_order_acquire);
    return fn ? fn(h, cmd, data, size, header) : ::GetRawInputData(h, cmd, data, size, header);
}

bool is_input_or_focus_msg(UINT msg) noexcept {
    switch (msg) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_SYSCHAR:
        case WM_DEADCHAR:
        case WM_SYSDEADCHAR:
        case WM_UNICHAR:
        case WM_IME_CHAR:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEHWHEEL:
        case WM_INPUT:
        case WM_KILLFOCUS:
        case WM_ACTIVATEAPP:
            return true;
        default:
            return false;
    }
}

uint8_t mouse_button_mask(UINT msg, WPARAM wp) noexcept {
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            return 1u << 0;
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
            return 1u << 1;
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MBUTTONDBLCLK:
            return 1u << 2;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
        case WM_XBUTTONDBLCLK: {
            const WORD xb = GET_XBUTTON_WPARAM(wp);
            return static_cast<uint8_t>(((xb & XBUTTON1) ? (1u << 3) : 0u) | ((xb & XBUTTON2) ? (1u << 4) : 0u));
        }
        default:
            return 0;
    }
}

// A raw record carries no "repeated" flag. Windows repeats a held key after at most a second and then faster, and never
// takes it up again after a pause: a raw press of the same key after a longer silence is a new one, and its release went
// to another window (Alt+Tab; a message hook never hears of the lost focus).
constexpr DWORD kRepeatMs = 1500;
// The raw record and the window message of one press carry the same time, give or take.
constexpr DWORD kTwinMs = 100;
bool same_time(DWORD a, DWORD b) noexcept { return static_cast<DWORD>(a - b + kTwinMs) <= 2 * kTwinMs; }

// Per-wrapper press/release tracking (shared by WndProc and WH_GETMESSAGE wrappers).
// Legacy messages and WM_INPUT raw records are tracked separately because Windows sends both for one physical press: the
// raw record first. Kiln acts on that one, so the press that closes its page can have its window message come when Kiln has
// let go already; it stays withheld with its raw record.
struct InputFilter {
    uint8_t saw_key[256]{};
    uint8_t withheld_key[256]{};
    uint8_t saw_raw_key[256]{};
    uint8_t withheld_raw_key[256]{};
    uint8_t saw_btn = 0;
    uint8_t withheld_btn = 0;
    uint8_t saw_raw_btn = 0;
    uint8_t withheld_raw_btn = 0;
    uint8_t withheld_char_scan = 0;
    DWORD raw_time[256]{};     // message time of the last raw press of each key
    DWORD withheld_raw_btn_time = 0;

    // A listener starts now: what is held down for Kiln at this moment was never this mod's, so neither is its release.
    void start() noexcept {
        std::memset(this, 0, sizeof(*this));
        bool down[256];
        keys::held_for_kiln(down);
        const DWORD now = ::GetTickCount();
        for (int vk = 1; vk < 256; ++vk) {
            if (!down[vk]) continue;
            switch (vk) {
                case VK_LBUTTON: withheld_btn |= 1u << 0; break;
                case VK_RBUTTON: withheld_btn |= 1u << 1; break;
                case VK_MBUTTON: withheld_btn |= 1u << 2; break;
                case VK_XBUTTON1: withheld_btn |= 1u << 3; break;
                case VK_XBUTTON2: withheld_btn |= 1u << 4; break;
                default:
                    withheld_key[vk] = withheld_raw_key[vk] = 1;
                    raw_time[vk] = now;
            }
        }
        withheld_raw_btn = withheld_btn;
        withheld_raw_btn_time = now;
    }

    void clear_withheld() noexcept {
        std::memset(withheld_key, 0, sizeof(withheld_key));
        std::memset(withheld_raw_key, 0, sizeof(withheld_raw_key));
        withheld_btn = 0;
        withheld_raw_btn = 0;
        withheld_char_scan = 0;
    }

    // Returns true if the message should reach the mod, false to skip the mod.
    // `mutate`: false on WH_GETMESSAGE PM_NOREMOVE so peeking does not consume release tracking before PM_REMOVE.
    // `time`: the message's own time.
    bool allow(UINT msg, WPARAM wp, LPARAM lp, DWORD time, bool cap, bool kb, bool mutate) noexcept {
        const bool keys_blocked = cap || kb;
        switch (msg) {
            case WM_KILLFOCUS:
                if (mutate) clear_withheld();
                return true;
            case WM_ACTIVATEAPP:
                if (wp == 0 && mutate) clear_withheld();
                return true;

            case WM_KEYDOWN:
            case WM_SYSKEYDOWN: {
                const uint32_t vk = static_cast<uint32_t>(wp) & 0xFFu;
                const auto scan = static_cast<uint8_t>((static_cast<uint64_t>(lp) >> 16) & 0xFFu);
                const bool repeat = (static_cast<uint64_t>(lp) & (uint64_t{1} << 30)) != 0;
                const bool twin = !repeat && withheld_raw_key[vk] && same_time(time, raw_time[vk]);
                if (keys_blocked || twin || (withheld_key[vk] && repeat)) {
                    if (mutate) {
                        // The repeats of a press the mod saw leave its release owed; any other press here is Kiln's, also
                        // when the mod still waits for a release that went to another window.
                        if (!(repeat && saw_key[vk])) {
                            saw_key[vk] = 0;
                            withheld_key[vk] = 1;
                        }
                        if (scan) withheld_char_scan = scan;
                    }
                    return false;
                }
                if (mutate) {
                    saw_key[vk] = 1;
                    withheld_key[vk] = 0;
                    withheld_char_scan = 0;
                }
                return true;
            }
            case WM_KEYUP:
            case WM_SYSKEYUP: {
                const uint32_t vk = static_cast<uint32_t>(wp) & 0xFFu;
                const auto scan = static_cast<uint8_t>((static_cast<uint64_t>(lp) >> 16) & 0xFFu);
                if (saw_key[vk]) {
                    if (mutate) {
                        saw_key[vk] = 0;
                        withheld_key[vk] = 0;
                    }
                    return true;
                }
                if (withheld_key[vk]) {
                    if (mutate) {
                        withheld_key[vk] = 0;
                        if (scan && scan == withheld_char_scan) withheld_char_scan = 0;
                    }
                    return false;
                }
                return !keys_blocked;
            }
            case WM_CHAR:
            case WM_SYSCHAR:
            case WM_DEADCHAR:
            case WM_SYSDEADCHAR:
            case WM_UNICHAR:
            case WM_IME_CHAR: {
                if (keys_blocked) return false;
                const auto scan = static_cast<uint8_t>((static_cast<uint64_t>(lp) >> 16) & 0xFFu);
                if (scan && scan == withheld_char_scan) return false;
                return true;
            }

            case WM_MOUSEMOVE:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
                return !cap;

            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONDBLCLK:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONDBLCLK:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONDBLCLK: {
                const uint8_t mask = mouse_button_mask(msg, wp);
                if (!mask) return !cap;
                if (cap || ((withheld_raw_btn & mask) && same_time(time, withheld_raw_btn_time))) {
                    if (mutate) {
                        withheld_btn |= mask;
                        saw_btn &= static_cast<uint8_t>(~mask);
                    }
                    return false;
                }
                if (mutate) {
                    saw_btn |= mask;
                    withheld_btn &= static_cast<uint8_t>(~mask);
                }
                return true;
            }
            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
            case WM_MBUTTONUP:
            case WM_XBUTTONUP: {
                const uint8_t mask = mouse_button_mask(msg, wp);
                if (!mask) return !cap;
                if (saw_btn & mask) {
                    if (mutate) {
                        saw_btn &= static_cast<uint8_t>(~mask);
                        withheld_btn &= static_cast<uint8_t>(~mask);
                    }
                    return true;
                }
                if (withheld_btn & mask) {
                    if (mutate) withheld_btn &= static_cast<uint8_t>(~mask);
                    return false;
                }
                return !cap;
            }

            case WM_INPUT:
                return allow_raw(reinterpret_cast<HRAWINPUT>(lp), time, cap, keys_blocked, mutate);

            default:
                return true;
        }
    }

    bool allow_raw(HRAWINPUT handle, DWORD time, bool cap, bool keys_blocked, bool mutate) noexcept {
        alignas(8) uint8_t buf[256]{};
        UINT size = sizeof(buf);
        const UINT got = call_raw_input(handle, RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER));
        if (got == static_cast<UINT>(-1)) {
            RAWINPUTHEADER hdr{};
            UINT hsz = sizeof(hdr);
            if (call_raw_input(handle, RID_HEADER, &hdr, &hsz, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1)) {
                if (hdr.dwType == RIM_TYPEKEYBOARD) return !keys_blocked;
                return !cap;
            }
            return !cap;
        }
        if (got < sizeof(RAWINPUTHEADER)) return !cap;
        const auto* ri = reinterpret_cast<const RAWINPUT*>(buf);
        if (ri->header.dwType == RIM_TYPEKEYBOARD) {
            if (got < sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) return !keys_blocked;
            const uint32_t vk = ri->data.keyboard.VKey;
            const bool down = (ri->data.keyboard.Flags & RI_KEY_BREAK) == 0;
            if (vk >= 256) return !keys_blocked;
            if (down) {
                const bool repeat = (saw_raw_key[vk] || withheld_raw_key[vk]) && time - raw_time[vk] <= kRepeatMs;
                if (mutate) raw_time[vk] = time;
                if (keys_blocked) {
                    if (mutate && !(repeat && saw_raw_key[vk])) {
                        saw_raw_key[vk] = 0;
                        withheld_raw_key[vk] = 1;
                    }
                    return false;
                }
                if (withheld_raw_key[vk] && repeat) return false;
                if (mutate) {
                    saw_raw_key[vk] = 1;
                    withheld_raw_key[vk] = 0;
                }
                return true;
            }
            if (saw_raw_key[vk]) {
                if (mutate) {
                    saw_raw_key[vk] = 0;
                    withheld_raw_key[vk] = 0;
                }
                return true;
            }
            if (withheld_raw_key[vk]) {
                if (mutate) withheld_raw_key[vk] = 0;
                return false;
            }
            return !keys_blocked;
        }
        if (ri->header.dwType == RIM_TYPEMOUSE) {
            if (got < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) return !cap;
            const USHORT f = ri->data.mouse.usButtonFlags;
            uint8_t downs = 0, ups = 0;
            if (f & RI_MOUSE_LEFT_BUTTON_DOWN) downs |= 1u << 0;
            if (f & RI_MOUSE_LEFT_BUTTON_UP) ups |= 1u << 0;
            if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) downs |= 1u << 1;
            if (f & RI_MOUSE_RIGHT_BUTTON_UP) ups |= 1u << 1;
            if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN) downs |= 1u << 2;
            if (f & RI_MOUSE_MIDDLE_BUTTON_UP) ups |= 1u << 2;
            if (f & RI_MOUSE_BUTTON_4_DOWN) downs |= 1u << 3;
            if (f & RI_MOUSE_BUTTON_4_UP) ups |= 1u << 3;
            if (f & RI_MOUSE_BUTTON_5_DOWN) downs |= 1u << 4;
            if (f & RI_MOUSE_BUTTON_5_UP) ups |= 1u << 4;

            if (cap) {
                const uint8_t owed = static_cast<uint8_t>(ups & saw_raw_btn);
                if (mutate) {
                    saw_raw_btn &= static_cast<uint8_t>(~(ups | downs));
                    withheld_raw_btn = static_cast<uint8_t>((withheld_raw_btn | downs) & ~ups);
                    if (downs) withheld_raw_btn_time = time;
                }
                return owed != 0;
            }
            const uint8_t withheld_ups = static_cast<uint8_t>(ups & withheld_raw_btn);
            const uint8_t other_ups = static_cast<uint8_t>(ups & ~withheld_ups);
            if (withheld_ups != 0 && downs == 0 && other_ups == 0) {
                if (mutate) withheld_raw_btn &= static_cast<uint8_t>(~ups);
                return false;
            }
            if (mutate) {
                withheld_raw_btn &= static_cast<uint8_t>(~(ups | downs));
                saw_raw_btn = static_cast<uint8_t>((saw_raw_btn | downs) & ~ups);
            }
            return true;
        }
        return !cap;
    }
};

// ---- Window procedure wrappers -----------------------------------------------------------------

struct WndSlot {
    std::atomic<bool> used{false};
    bool linked = false;     // under g_wnd_mu: a message may still come through it, so `below` must stay as it is
    uint32_t caller_id = 0;  // immutable once used == true
    HWND hwnd = nullptr;     // immutable once used == true
    bool unicode = true;     // immutable once used == true
    LONG_PTR target = 0;     // immutable once used == true
    std::atomic<LONG_PTR> below{0};
    InputFilter filter;      // window thread only
};

struct KnownBelow {
    HWND hwnd = nullptr;
    LONG_PTR proc = 0;
};

SRWLOCK g_wnd_mu = SRWLOCK_INIT;
std::array<WndSlot, kMaxWndSlots> g_wnd_slots;
std::array<KnownBelow, kMaxKnownBelow> g_known_below{};
size_t g_known_count = 0;
thread_local int t_wnd_depth = 0;

// The mods' procedures at work on this thread, innermost first.
struct Active {
    const Active* outer;
    LONG_PTR target;
    HWND hwnd;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
};
thread_local const Active* t_active = nullptr;

LRESULT wnd_dispatch(size_t idx, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

template <size_t I>
LRESULT CALLBACK wnd_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return wnd_dispatch(I, hwnd, msg, wp, lp);
}

template <size_t... I>
std::array<WNDPROC, sizeof...(I)> make_wnd_thunks(std::index_sequence<I...>) {
    return {&wnd_thunk<I>...};
}
const std::array<WNDPROC, kMaxWndSlots> g_wnd_thunks = make_wnd_thunks(std::make_index_sequence<kMaxWndSlots>{});

LONG_PTR thunk_addr(size_t i) noexcept { return reinterpret_cast<LONG_PTR>(g_wnd_thunks[i]); }

// Returns the slot index if `proc` is one of our wrapper thunks, else kMaxWndSlots.
size_t find_our_thunk(LONG_PTR proc) noexcept {
    if (!proc) return kMaxWndSlots;
    for (size_t i = 0; i < kMaxWndSlots; ++i)
        if (thunk_addr(i) == proc) return i;
    return kMaxWndSlots;
}

// Win32 ANSI/Unicode cross-subclassing thunk handles live in 0xFFFF0000..0xFFFFFFFF.
bool is_win_thunk_handle(LONG_PTR proc) noexcept {
    const auto u = static_cast<uintptr_t>(proc);
    return (u >> 16) == 0xFFFFu;
}

bool is_def_wnd_proc(LONG_PTR proc) noexcept {
    return proc == reinterpret_cast<LONG_PTR>(&::DefWindowProcW) || proc == reinterpret_cast<LONG_PTR>(&::DefWindowProcA);
}

// Under g_wnd_mu.
void remember_below_locked(HWND hwnd, LONG_PTR proc) noexcept {
    if (!hwnd || !proc || find_our_thunk(proc) != kMaxWndSlots) return;
    for (size_t i = 0; i < g_known_count; ++i)
        if (g_known_below[i].hwnd == hwnd && g_known_below[i].proc == proc) return;
    if (g_known_count < kMaxKnownBelow) {
        g_known_below[g_known_count++] = {hwnd, proc};
    } else {
        // Ring overwrite oldest entry so memory stays bounded.
        static size_t next = 0;
        g_known_below[next] = {hwnd, proc};
        next = (next + 1) % kMaxKnownBelow;
    }
}

// Under g_wnd_mu.
bool is_known_below_locked(HWND hwnd, LONG_PTR proc) noexcept {
    for (size_t i = 0; i < g_known_count; ++i)
        if (g_known_below[i].hwnd == hwnd && g_known_below[i].proc == proc) return true;
    return false;
}

// The window is gone, and `idx` has given its last message on: that slot, and those of this window nothing leads to any
// more, are free for another window.
void forget_window(HWND hwnd, size_t idx) noexcept {
    if (!hwnd) return;
    SrwGuard lock(g_wnd_mu);
    for (size_t i = 0; i < kMaxWndSlots; ++i) {
        WndSlot& s = g_wnd_slots[i];
        if (s.used.load(std::memory_order_acquire) && s.hwnd == hwnd && (i == idx || !s.linked)) {
            s.linked = false;
            s.used.store(false, std::memory_order_release);
        }
    }
    size_t write = 0;
    for (size_t read = 0; read < g_known_count; ++read)
        if (g_known_below[read].hwnd != hwnd) g_known_below[write++] = g_known_below[read];
    g_known_count = write;
}

// True if `want` (one of our wrapper addresses) is reachable starting from `cur` along `below` links.
bool in_chain(LONG_PTR cur, LONG_PTR want) noexcept {
    LONG_PTR p = cur;
    for (int step = 0; step < kMaxChainDepth && p; ++step) {
        if (p == want) return true;
        const size_t idx = find_our_thunk(p);
        if (idx == kMaxWndSlots) return false;
        p = g_wnd_slots[idx].below.load(std::memory_order_acquire);
    }
    return false;
}

// Under g_wnd_mu: the window's procedure went from `top` to `now`. Our procedures that were left out by this (a mod put
// back what it found) are free to be installed anew; those from `now` down are in use.
void relink_locked(LONG_PTR top, LONG_PTR now) noexcept {
    auto mark = [](LONG_PTR p, LONG_PTR end, bool linked) noexcept {
        for (int step = 0; step < kMaxChainDepth && p && p != end; ++step) {
            const size_t idx = find_our_thunk(p);
            if (idx == kMaxWndSlots) return;
            g_wnd_slots[idx].linked = linked;
            p = g_wnd_slots[idx].below.load(std::memory_order_acquire);
        }
    };
    if (!in_chain(now, top)) mark(top, now, false);
    mark(now, 0, true);
}

// If `proc` is a wrapper belonging to this `(caller_id, hwnd, unicode)`, unwrap it back to the mod's own procedure.
LONG_PTR unwrap_for(uint32_t caller_id, HWND hwnd, bool unicode, LONG_PTR proc) noexcept {
    const size_t idx = find_our_thunk(proc);
    if (idx == kMaxWndSlots) return proc;
    const WndSlot& s = g_wnd_slots[idx];
    if (s.used.load(std::memory_order_acquire) && s.caller_id == caller_id && s.hwnd == hwnd && s.unicode == unicode)
        return s.target;
    return proc;
}

// C++-linkage function pointer types (not extern "C"): under /EHsc, clang-cl treats extern "C" calls like
// CallWindowProcW as nounwind and optimizes away catch(...). Direct invocation via C++ linkage keeps catch(...) live.
using CppWndProc = LRESULT(CALLBACK*)(HWND, UINT, WPARAM, LPARAM);
using CppHookProc = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);

LRESULT call_proc_safe(bool unicode, LONG_PTR proc, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    try {
        if (!proc) return unicode ? ::DefWindowProcW(hwnd, msg, wp, lp) : ::DefWindowProcA(hwnd, msg, wp, lp);
        if (is_win_thunk_handle(proc)) {
            auto fn = reinterpret_cast<WNDPROC>(proc);
            return unicode ? ::CallWindowProcW(fn, hwnd, msg, wp, lp) : ::CallWindowProcA(fn, hwnd, msg, wp, lp);
        }
        return reinterpret_cast<CppWndProc>(proc)(hwnd, msg, wp, lp);
    } catch (...) {
        return unicode ? ::DefWindowProcW(hwnd, msg, wp, lp) : ::DefWindowProcA(hwnd, msg, wp, lp);
    }
}

LRESULT wnd_dispatch(size_t idx, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WndSlot& s = g_wnd_slots[idx];
    const LONG_PTR below = s.below.load(std::memory_order_acquire);
    if (t_wnd_depth >= kMaxChainDepth) return call_proc_safe(s.unicode, below, hwnd, msg, wp, lp);
    // This mod is at work on this very message further up. It happens when mod A installs its procedure again over mod B's
    // (or Kiln's) while its first one is still below: every mod keeps one "previous" procedure, so A and B would call each
    // other without end. A had its turn; the message goes on to what lies below.
    for (const Active* a = t_active; a; a = a->outer)
        if (a->target == s.target && a->hwnd == hwnd && a->msg == msg && a->wp == wp && a->lp == lp)
            return call_proc_safe(s.unicode, below, hwnd, msg, wp, lp);
    struct DepthGuard {
        DepthGuard() noexcept { ++t_wnd_depth; }
        ~DepthGuard() noexcept { --t_wnd_depth; }
    } depth;

    bool deliver = true;
    if (!shutting_down() && is_input_or_focus_msg(msg)) {
        const DWORD err = ::GetLastError();
        const bool cap = input::captured();
        const bool kb = cap || input::keys_blocked();
        keys::observe(cap, kb);
        deliver = s.filter.allow(msg, wp, lp, static_cast<DWORD>(::GetMessageTime()), cap, kb, true);
        ::SetLastError(err);
    }

    LRESULT res = 0;
    if (deliver) {
        struct ActiveGuard {
            Active now;
            ~ActiveGuard() noexcept { t_active = now.outer; }
        } active{{t_active, s.target, hwnd, msg, wp, lp}};
        t_active = &active.now;
        try {
            res = s.target ? reinterpret_cast<CppWndProc>(s.target)(hwnd, msg, wp, lp)
                           : call_proc_safe(s.unicode, below, hwnd, msg, wp, lp);
        } catch (...) {
            res = call_proc_safe(s.unicode, below, hwnd, msg, wp, lp);
        }
    } else {
        res = call_proc_safe(s.unicode, below, hwnd, msg, wp, lp);
    }

    if (msg == WM_NCDESTROY && !shutting_down()) {
        const DWORD err = ::GetLastError();
        forget_window(hwnd, idx);
        ::SetLastError(err);
    }
    return res;
}

// ---- WH_GETMESSAGE hook wrappers ---------------------------------------------------------------

struct HookSlot {
    std::atomic<bool> active{false};
    std::atomic<uint32_t> in_flight{0};
    std::atomic<HOOKPROC> target{nullptr};
    HHOOK hook = nullptr;  // protected by g_hook_mu
    InputFilter filter;    // hook thread only
};

SRWLOCK g_hook_mu = SRWLOCK_INIT;
std::array<HookSlot, kMaxHookSlots> g_hook_slots;

LRESULT hook_dispatch(size_t idx, int code, WPARAM wp, LPARAM lp);

template <size_t I>
LRESULT CALLBACK hook_thunk(int code, WPARAM wp, LPARAM lp) {
    return hook_dispatch(I, code, wp, lp);
}

template <size_t... I>
std::array<HOOKPROC, sizeof...(I)> make_hook_thunks(std::index_sequence<I...>) {
    return {&hook_thunk<I>...};
}
const std::array<HOOKPROC, kMaxHookSlots> g_hook_thunks = make_hook_thunks(std::make_index_sequence<kMaxHookSlots>{});

LRESULT hook_dispatch(size_t idx, int code, WPARAM wp, LPARAM lp) {
    HookSlot& s = g_hook_slots[idx];
    s.in_flight.fetch_add(1, std::memory_order_acq_rel);
    struct FlightGuard {
        std::atomic<uint32_t>& n;
        ~FlightGuard() noexcept { n.fetch_sub(1, std::memory_order_release); }
    } flight{s.in_flight};

    const HOOKPROC target = s.target.load(std::memory_order_acquire);
    if (!target || !s.active.load(std::memory_order_acquire)) return ::CallNextHookEx(nullptr, code, wp, lp);

    bool deliver = true;
    if (code == HC_ACTION && lp && !shutting_down()) {
        const auto* m = reinterpret_cast<const MSG*>(lp);
        if (is_input_or_focus_msg(m->message)) {
            const DWORD err = ::GetLastError();
            const bool cap = input::captured();
            const bool kb = cap || input::keys_blocked();
            keys::observe(cap, kb);
            const bool mutate = (wp & PM_REMOVE) != 0;
            deliver = s.filter.allow(m->message, m->wParam, m->lParam, m->time, cap, kb, mutate);
            ::SetLastError(err);
        }
    }

    if (!deliver) return ::CallNextHookEx(nullptr, code, wp, lp);
    try {
        return reinterpret_cast<CppHookProc>(target)(code, wp, lp);
    } catch (...) {
        return ::CallNextHookEx(nullptr, code, wp, lp);
    }
}

}  // namespace

LONG_PTR get_window_long_ptr(uint32_t caller_id, HWND hwnd, int index, bool unicode) noexcept {
    const LONG_PTR cur = unicode ? ::GetWindowLongPtrW(hwnd, index) : ::GetWindowLongPtrA(hwnd, index);
    if (index != GWLP_WNDPROC || !cur || !hwnd || shutting_down()) return cur;
    const DWORD err = ::GetLastError();
    if (find_our_thunk(cur) == kMaxWndSlots) {
        SrwGuard lock(g_wnd_mu);
        remember_below_locked(hwnd, cur);
        ::SetLastError(err);
        return cur;
    }
    const LONG_PTR out = unwrap_for(caller_id, hwnd, unicode, cur);
    ::SetLastError(err);
    return out;
}

LONG_PTR set_window_long_ptr(uint32_t caller_id, HWND hwnd, int index, LONG_PTR value, bool unicode) noexcept {
    auto call_real = [&](LONG_PTR v) noexcept {
        return unicode ? ::SetWindowLongPtrW(hwnd, index, v) : ::SetWindowLongPtrA(hwnd, index, v);
    };
    if (index != GWLP_WNDPROC || !hwnd || !value || shutting_down()) return call_real(value);

    const DWORD entry_err = ::GetLastError();
    if (!::IsWindow(hwnd)) {
        ::SetLastError(entry_err);
        return call_real(value);
    }
    const LONG_PTR cur = unicode ? ::GetWindowLongPtrW(hwnd, GWLP_WNDPROC) : ::GetWindowLongPtrA(hwnd, GWLP_WNDPROC);

    bool pass_through = false;
    LONG_PTR install_val = value;
    size_t slot_idx = kMaxWndSlots;
    bool fresh_slot = false;

    {
        SrwGuard lock(g_wnd_mu);
        if (cur && find_our_thunk(cur) == kMaxWndSlots) remember_below_locked(hwnd, cur);

        if (find_our_thunk(value) != kMaxWndSlots || is_win_thunk_handle(value) || is_def_wnd_proc(value) ||
            is_known_below_locked(hwnd, value)) {
            pass_through = true;
        } else {
            // Check whether `value` is a procedure this caller already has in the active chain (e.g. restoring proc1
            // from below proc2, or re-installing proc1 on top of itself): reuse its wrapper without rewriting `below`.
            for (size_t i = 0; i < kMaxWndSlots; ++i) {
                const WndSlot& s = g_wnd_slots[i];
                if (s.used.load(std::memory_order_acquire) && s.caller_id == caller_id && s.hwnd == hwnd &&
                    s.unicode == unicode && s.target == value && in_chain(cur, thunk_addr(i))) {
                    pass_through = true;
                    install_val = thunk_addr(i);
                    break;
                }
            }
            if (!pass_through) {
                // Reuse a slot of the exact same (caller_id, hwnd, unicode, target) that nothing leads to any more, so
                // opening/closing a mod panel repeatedly never exhausts the pool. One that is still linked (Kiln or
                // another program's procedure lies on top of it) keeps its `below`: changed to what is on top now, it
                // would lead round in a circle and the message would never reach the game.
                for (size_t i = 0; i < kMaxWndSlots; ++i) {
                    const WndSlot& s = g_wnd_slots[i];
                    if (s.used.load(std::memory_order_acquire) && !s.linked && s.caller_id == caller_id &&
                        s.hwnd == hwnd && s.unicode == unicode && s.target == value) {
                        slot_idx = i;
                        break;
                    }
                }
                if (slot_idx == kMaxWndSlots) {
                    for (size_t i = 0; i < kMaxWndSlots; ++i) {
                        if (!g_wnd_slots[i].used.load(std::memory_order_acquire)) {
                            slot_idx = i;
                            fresh_slot = true;
                            g_wnd_slots[i].caller_id = caller_id;
                            g_wnd_slots[i].hwnd = hwnd;
                            g_wnd_slots[i].unicode = unicode;
                            g_wnd_slots[i].target = value;
                            g_wnd_slots[i].used.store(true, std::memory_order_release);
                            break;
                        }
                    }
                }
                if (slot_idx != kMaxWndSlots) {
                    g_wnd_slots[slot_idx].filter.start();
                    g_wnd_slots[slot_idx].linked = true;
                    g_wnd_slots[slot_idx].below.store(cur, std::memory_order_release);
                    install_val = thunk_addr(slot_idx);
                }
            }
        }
    }

    ::SetLastError(entry_err);
    const LONG_PTR prev = call_real(install_val);
    const DWORD call_err = ::GetLastError();

    if (prev == 0 && call_err != 0) {
        if (slot_idx != kMaxWndSlots) {
            SrwGuard lock(g_wnd_mu);
            g_wnd_slots[slot_idx].linked = false;
            if (fresh_slot) g_wnd_slots[slot_idx].used.store(false, std::memory_order_release);
        }
        ::SetLastError(call_err);
        return 0;
    }

    if (prev) {
        if (slot_idx != kMaxWndSlots && prev != install_val)
            g_wnd_slots[slot_idx].below.store(prev, std::memory_order_release);
        SrwGuard lock(g_wnd_mu);
        remember_below_locked(hwnd, prev);
        relink_locked(prev, install_val);
    }

    const LONG_PTR out = unwrap_for(caller_id, hwnd, unicode, prev);
    ::SetLastError(call_err);
    return out;
}

HHOOK set_windows_hook(int hook, HOOKPROC fn, HINSTANCE module, DWORD thread, bool unicode, HMODULE self) noexcept {
    if (hook != WH_GETMESSAGE || !fn || shutting_down())
        return unicode ? ::SetWindowsHookExW(hook, fn, module, thread) : ::SetWindowsHookExA(hook, fn, module, thread);

    const DWORD entry_err = ::GetLastError();
    size_t idx = kMaxHookSlots;
    {
        SrwGuard lock(g_hook_mu);
        for (size_t i = 0; i < kMaxHookSlots; ++i) {
            if (!g_hook_slots[i].active.load(std::memory_order_acquire) &&
                g_hook_slots[i].in_flight.load(std::memory_order_acquire) == 0) {
                idx = i;
                g_hook_slots[i].target.store(fn, std::memory_order_release);
                g_hook_slots[i].filter.start();
                g_hook_slots[i].hook = nullptr;
                g_hook_slots[i].active.store(true, std::memory_order_release);
                break;
            }
        }
    }
    if (idx == kMaxHookSlots) {
        ::SetLastError(entry_err);
        return unicode ? ::SetWindowsHookExW(hook, fn, module, thread) : ::SetWindowsHookExA(hook, fn, module, thread);
    }

    const HINSTANCE inst = module ? (self ? self : module) : nullptr;
    ::SetLastError(entry_err);
    const HHOOK h = unicode ? ::SetWindowsHookExW(hook, g_hook_thunks[idx], inst, thread)
                            : ::SetWindowsHookExA(hook, g_hook_thunks[idx], inst, thread);
    const DWORD call_err = ::GetLastError();
    {
        SrwGuard lock(g_hook_mu);
        if (h) g_hook_slots[idx].hook = h;
        else g_hook_slots[idx].active.store(false, std::memory_order_release);
    }
    ::SetLastError(call_err);
    return h;
}

BOOL unhook_windows_hook(HHOOK hook) noexcept {
    const BOOL ok = ::UnhookWindowsHookEx(hook);
    const DWORD err = ::GetLastError();
    if (ok && hook && !shutting_down()) {
        SrwGuard lock(g_hook_mu);
        for (size_t i = 0; i < kMaxHookSlots; ++i) {
            if (g_hook_slots[i].active.load(std::memory_order_acquire) && g_hook_slots[i].hook == hook) {
                g_hook_slots[i].active.store(false, std::memory_order_release);
                g_hook_slots[i].hook = nullptr;
                break;
            }
        }
    }
    ::SetLastError(err);
    return ok;
}

void test_set_raw_input(RawInputFn fn) noexcept { g_raw_input_fn.store(fn, std::memory_order_release); }

}  // namespace kgreeneye::input::window
