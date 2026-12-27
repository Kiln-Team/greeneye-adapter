// SPDX-License-Identifier: MIT
// Comprehensive tests for Lane "keys" under Wine (run by tests/keys.sh):
//   - Asked keys (GetAsyncKeyState, GetKeyState, GetKeyboardState), state table, release latch, Ctrl/Shift, threads
//   - Window procedures (SetWindowLongPtrA/W, GetWindowLongPtrA/W), state table, release rule both directions,
//     two mods in both orders, in-order & out-of-order restore, hot reload with old gen in chain, window destroy/recreate,
//     ANSI & Unicode, non-GWLP_WNDPROC indexes
//   - Message hooks (SetWindowsHookExA/W WH_GETMESSAGE, UnhookWindowsHookEx), PM_NOREMOVE vs PM_REMOVE, WM_NULL, other hooks
//   - Unwatched mod (index 64+), C++ exceptions in mod callbacks, GetLastError preservation, record notes
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

#include "imports/bind.h"
#include "imports/hook.h"
#include "input/keys.h"
#include "input/state.h"
#include "input/window.h"
#include "record.h"
#include "services/kiln_ui.h"
#include "services/kiln_ui_widgets.h"

using namespace kgreeneye;

static int passed = 0, failed = 0;
static void check(bool ok, const char* what) {
    if (!ok) std::printf("FAIL %s\n", what);
    ok ? ++passed : ++failed;
}
static void checkf(bool ok, const char* group, const char* detail) {
    if (!ok) std::printf("FAIL [%s] %s\n", group, detail);
    ok ? ++passed : ++failed;
}

// ---- Stand-in KilnUiApi ------------------------------------------------------------------------

static std::atomic<bool> g_ui_capturing{false};
static std::atomic<bool> g_ui_keys_blocked{false};

static KilnResult KILN_CALL fake_ui_status(KilnUiStatus* out) {
    if (!out || out->size < sizeof(KilnUiStatus)) return KILN_ERR_INVALID_ARGUMENT;
    out->capturing = g_ui_capturing.load(std::memory_order_acquire) ? 1 : 0;
    return KILN_OK;
}
static bool KILN_CALL fake_ui_mod_keys_blocked() { return g_ui_keys_blocked.load(std::memory_order_acquire); }

// kiln.ui.widgets: what the last drawn frame said.
static std::atomic<uint64_t> g_drawn_frame{0};
static std::atomic<bool> g_text_active{false};
static std::atomic<int> g_widgets_asked{0};
static KilnResult KILN_CALL fake_widgets_input(KilnUiWidgetsInput* out) {
    if (!out || out->size < sizeof(KilnUiWidgetsInput)) return KILN_ERR_INVALID_ARGUMENT;
    ++g_widgets_asked;
    out->flags = KILN_UI_INPUT_LIVE | (g_text_active.load() ? KILN_UI_INPUT_TEXT_ACTIVE : 0u);
    out->frame = g_drawn_frame.load();
    return KILN_OK;
}

// Advances past state.cpp's 1-tick cache so the new Kiln state is visible immediately.
static void set_kiln_state(bool capturing, bool keys_blocked) {
    g_ui_capturing.store(capturing, std::memory_order_release);
    g_ui_keys_blocked.store(keys_blocked, std::memory_order_release);
    const ULONGLONG t = GetTickCount64();
    while (GetTickCount64() == t) Sleep(1);
}

// ---- Stand-in key state backend (for deterministic GetAsyncKeyState/GetKeyState/GetKeyboardState tests) ----

struct FakeKeys {
    std::atomic<uint16_t> async_val[256]{};
    std::atomic<uint16_t> sync_val[256]{};
    std::atomic<uint8_t> kbd_val[256]{};
    std::atomic<DWORD> async_err{0};
    std::atomic<DWORD> sync_err{0};
    std::atomic<DWORD> kbd_err{0};

    void clear() {
        for (int i = 0; i < 256; ++i) {
            async_val[i].store(0);
            sync_val[i].store(0);
            kbd_val[i].store(0);
        }
        async_err.store(0);
        sync_err.store(0);
        kbd_err.store(0);
    }
    void set_down(int vk, bool down, bool async_bit0 = false, bool toggle = false) {
        if (vk < 0 || vk >= 256) return;
        async_val[vk].store(static_cast<uint16_t>((down ? 0x8000u : 0u) | (async_bit0 ? 1u : 0u)));
        sync_val[vk].store(static_cast<uint16_t>((down ? 0x8000u : 0u) | (toggle ? 1u : 0u)));
        kbd_val[vk].store(static_cast<uint8_t>((down ? 0x80u : 0u) | (toggle ? 1u : 0u)));
    }
};
static FakeKeys g_fk;

static SHORT WINAPI fake_async_key(int vk) {
    if (const DWORD e = g_fk.async_err.load()) SetLastError(e);
    if (vk < 0 || vk >= 256) return 0;
    // Mirror real Windows: reading GetAsyncKeyState clears bit 0 (pressed since last call).
    const uint16_t v = g_fk.async_val[vk].fetch_and(static_cast<uint16_t>(~1u));
    return static_cast<SHORT>(v);
}
static SHORT WINAPI fake_key_state(int vk) {
    if (const DWORD e = g_fk.sync_err.load()) SetLastError(e);
    if (vk < 0 || vk >= 256) return 0;
    return static_cast<SHORT>(g_fk.sync_val[vk].load());
}
static BOOL WINAPI fake_keyboard_state(PBYTE out) {
    if (!out) {
        SetLastError(ERROR_NOACCESS);
        return FALSE;
    }
    if (const DWORD e = g_fk.kbd_err.load()) SetLastError(e);
    for (int i = 0; i < 256; ++i) out[i] = g_fk.kbd_val[i].load();
    return TRUE;
}

// ---- Stand-in raw input records for WM_INPUT tests ---------------------------------------------

constexpr uintptr_t kFakeRawBase = 0x51A00000u;
constexpr size_t kFakeRawMax = 16;
static RAWINPUT g_fake_raw[kFakeRawMax]{};

static LPARAM make_raw_key(size_t slot, USHORT vk, bool down) {
    RAWINPUT& ri = g_fake_raw[slot % kFakeRawMax];
    ri = {};
    ri.header.dwType = RIM_TYPEKEYBOARD;
    ri.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD);
    ri.data.keyboard.VKey = vk;
    ri.data.keyboard.Flags = down ? RI_KEY_MAKE : RI_KEY_BREAK;
    return static_cast<LPARAM>(kFakeRawBase + (slot % kFakeRawMax));
}

static LPARAM make_raw_mouse(size_t slot, USHORT flags, USHORT data = 0, LONG dx = 0, LONG dy = 0) {
    RAWINPUT& ri = g_fake_raw[slot % kFakeRawMax];
    ri = {};
    ri.header.dwType = RIM_TYPEMOUSE;
    ri.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
    ri.data.mouse.usButtonFlags = flags;
    ri.data.mouse.usButtonData = data;
    ri.data.mouse.lLastX = dx;
    ri.data.mouse.lLastY = dy;
    return static_cast<LPARAM>(kFakeRawBase + (slot % kFakeRawMax));
}

static UINT WINAPI fake_raw_input(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT header) {
    const auto v = reinterpret_cast<uintptr_t>(h);
    if (v >= kFakeRawBase && v < kFakeRawBase + kFakeRawMax) {
        if (!size || header != sizeof(RAWINPUTHEADER)) return static_cast<UINT>(-1);
        const RAWINPUT& ri = g_fake_raw[v - kFakeRawBase];
        const UINT need = cmd == RID_HEADER ? static_cast<UINT>(sizeof(RAWINPUTHEADER)) : ri.header.dwSize;
        if (!data) {
            *size = need;
            return 0;
        }
        if (*size < need) {
            *size = need;
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return static_cast<UINT>(-1);
        }
        std::memcpy(data, &ri, need);
        *size = need;
        return need;
    }
    return ::GetRawInputData(h, cmd, data, size, header);
}

// ---- Stand-in mod DLL handle -------------------------------------------------------------------

struct ModEvent {
    int who;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    int kind;
};
struct ModLog {
    ModEvent events[512];
    int count;
    void clear() { count = 0; }
    int count_who(int who, UINT msg = 0, int kind = -1) const {
        int n = 0;
        for (int i = 0; i < count; ++i)
            if (events[i].who == who && (!msg || events[i].msg == msg) && (kind < 0 || events[i].kind == kind)) ++n;
        return n;
    }
};
struct ModConfig {
    int id = 0;
    ModLog* log = nullptr;
    bool swallow_wnd_input = false;
    bool rewrite_move = false;
    UINT throw_wnd_msg = 0;
    UINT throw_hook_msg = 0;
    bool hook_swallow = false;
    bool hook_on_noremove = false;
};

struct LoadedMod {
    HMODULE dll = nullptr;
    void (*config)(const ModConfig*) = nullptr;
    WNDPROC (*proc)() = nullptr;
    WNDPROC (*proc2)() = nullptr;
    WNDPROC (*prev)() = nullptr;
    void (*set_prev)(WNDPROC) = nullptr;
    void (*set_prev2)(WNDPROC) = nullptr;
    HOOKPROC (*msg_hook_proc)() = nullptr;
    HOOKPROC (*call_hook_proc)() = nullptr;
    SHORT (*async_key)(int) = nullptr;
    SHORT (*key_state)(int) = nullptr;
    BOOL (*keyboard_state)(PBYTE) = nullptr;
    LONG_PTR (*set_long_w)(HWND, int, LONG_PTR) = nullptr;
    LONG_PTR (*set_long_a)(HWND, int, LONG_PTR) = nullptr;
    LONG_PTR (*get_long_w)(HWND, int) = nullptr;
    LONG_PTR (*get_long_a)(HWND, int) = nullptr;
    bool (*subclass)(HWND, bool) = nullptr;
    bool (*restore_if_top)(HWND, bool) = nullptr;
    void (*force_restore)(HWND, bool) = nullptr;
    int (*chain_join)(HWND) = nullptr;
    bool (*chain_leave)(HWND) = nullptr;
    HHOOK (*install_hook)(int, DWORD, bool) = nullptr;
    HHOOK (*set_hook_raw)(int, HOOKPROC, HINSTANCE, DWORD, bool) = nullptr;
    BOOL (*unhook)(HHOOK) = nullptr;

    bool load(const wchar_t* file, const std::string& id, size_t index, unsigned generation) {
        dll = LoadLibraryW(file);
        if (!dll) return false;
        auto sym = [&]<class Fn>(const char* name, Fn& out) {
            out = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
            return out != nullptr;
        };
        if (!sym("mod_config", config) || !sym("mod_proc", proc) || !sym("mod_proc2", proc2) || !sym("mod_prev", prev) ||
            !sym("mod_set_prev", set_prev) || !sym("mod_set_prev2", set_prev2) || !sym("mod_msg_hook_proc", msg_hook_proc) ||
            !sym("mod_call_hook_proc", call_hook_proc) || !sym("mod_async_key", async_key) || !sym("mod_key_state", key_state) ||
            !sym("mod_keyboard_state", keyboard_state) || !sym("mod_set_long_w", set_long_w) ||
            !sym("mod_set_long_a", set_long_a) || !sym("mod_get_long_w", get_long_w) || !sym("mod_get_long_a", get_long_a) ||
            !sym("mod_subclass", subclass) || !sym("mod_restore_if_top", restore_if_top) ||
            !sym("mod_force_restore", force_restore) || !sym("mod_chain_join", chain_join) || !sym("mod_chain_leave", chain_leave) || !sym("mod_install_hook", install_hook) ||
            !sym("mod_set_hook_raw", set_hook_raw) || !sym("mod_unhook", unhook))
            return false;
        static uint8_t* (*f)(const char*, void*) = [](const char*, void*) -> uint8_t* { return nullptr; };
        static void (*r)(const void*, void*, size_t) = [](const void*, void*, size_t) {};
        auto find = f;
        auto read = r;
        imports::on_loaded({dll, id, index, generation, &find, &read});
        return true;
    }
};

// ---- Base (game/Kiln) window procedure ---------------------------------------------------------

static ModLog g_log{};
constexpr int kBaseId = 99;

static LRESULT CALLBACK BaseWndProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg != WM_CREATE && msg != WM_NCCREATE && msg != WM_GETMINMAXINFO && msg != WM_NCCALCSIZE)
        g_log.events[g_log.count < 512 ? g_log.count++ : 511] = {kBaseId, msg, wp, lp, 0};
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK BaseWndProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg != WM_CREATE && msg != WM_NCCREATE && msg != WM_GETMINMAXINFO && msg != WM_NCCALCSIZE)
        g_log.events[g_log.count < 512 ? g_log.count++ : 511] = {kBaseId, msg, wp, lp, 0};
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static HWND make_window_w() {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = &BaseWndProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.cbWndExtra = 32;  // index 0 extra bytes, like the game's window object
        wc.lpszClassName = L"GreeneyeKeysTestW";
        RegisterClassExW(&wc);
        reg = true;
    }
    return CreateWindowExW(0, L"GreeneyeKeysTestW", L"TestW", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
}

static HWND make_window_a() {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXA wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = &BaseWndProcA;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.cbWndExtra = 32;
        wc.lpszClassName = "GreeneyeKeysTestA";
        RegisterClassExA(&wc);
        reg = true;
    }
    return CreateWindowExA(0, "GreeneyeKeysTestA", "TestA", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
}

// What Windows itself makes of a window that a program subclassed through the other character set and then gave its first
// procedure back, with no adapter in between. Wine changed its answer between versions (9 to 11.23), so ask it.
static LRESULT CALLBACK ControlProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
struct After {
    bool unicode, first_proc_back;
    bool operator==(const After&) const = default;
};
static After after(HWND h, bool made_unicode) {
    const LONG_PTR now = made_unicode ? GetWindowLongPtrW(h, GWLP_WNDPROC) : GetWindowLongPtrA(h, GWLP_WNDPROC);
    return {IsWindowUnicode(h) != FALSE, now == reinterpret_cast<LONG_PTR>(made_unicode ? &BaseWndProcW : &BaseWndProcA)};
}
static After control(bool made_unicode) {
    HWND h = made_unicode ? make_window_w() : make_window_a();
    const auto set = made_unicode ? &SetWindowLongPtrA : &SetWindowLongPtrW;  // the other one
    const auto get = made_unicode ? &GetWindowLongPtrA : &GetWindowLongPtrW;
    const LONG_PTR first = get(h, GWLP_WNDPROC);
    set(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ControlProc));
    set(h, GWLP_WNDPROC, first);
    const After result = after(h, made_unicode);
    DestroyWindow(h);
    return result;
}

// ---- Test 1: Asked keys ------------------------------------------------------------------------

static void test_asked_keys(LoadedMod& modA, LoadedMod& modUnwatched) {
    const input::keys::Backend backend{&fake_async_key, &fake_key_state, &fake_keyboard_state};
    input::keys::test_set_backend(&backend);
    input::keys::test_reset();
    g_fk.clear();

    struct Row {
        const char* name;
        bool cap;
        bool kb;
        int vk;
        bool expect_blocked;
    };
    const Row table[] = {
        {"Free + A", false, false, 'A', false},
        {"Free + Esc", false, false, VK_ESCAPE, false},
        {"Free + Shift", false, false, VK_SHIFT, false},
        {"Free + Ctrl", false, false, VK_CONTROL, false},
        {"Free + LMB", false, false, VK_LBUTTON, false},
        {"Free + RMB", false, false, VK_RBUTTON, false},
        {"Free + MMB", false, false, VK_MBUTTON, false},
        {"Free + X1", false, false, VK_XBUTTON1, false},
        {"Free + X2", false, false, VK_XBUTTON2, false},

        {"KeysBlocked + A", false, true, 'A', true},
        {"KeysBlocked + Esc", false, true, VK_ESCAPE, true},
        {"KeysBlocked + Return", false, true, VK_RETURN, true},
        {"KeysBlocked + Shift", false, true, VK_SHIFT, true},
        {"KeysBlocked + Ctrl", false, true, VK_CONTROL, true},
        {"KeysBlocked + Alt", false, true, VK_MENU, true},
        {"KeysBlocked + Caps", false, true, VK_CAPITAL, true},
        {"KeysBlocked + LMB (passes)", false, true, VK_LBUTTON, false},
        {"KeysBlocked + RMB (passes)", false, true, VK_RBUTTON, false},
        {"KeysBlocked + MMB (passes)", false, true, VK_MBUTTON, false},
        {"KeysBlocked + X1 (passes)", false, true, VK_XBUTTON1, false},
        {"KeysBlocked + X2 (passes)", false, true, VK_XBUTTON2, false},

        {"Captured + A", true, true, 'A', true},
        {"Captured + Esc", true, true, VK_ESCAPE, true},
        {"Captured + Shift", true, true, VK_SHIFT, true},
        {"Captured + Ctrl", true, true, VK_CONTROL, true},
        {"Captured + LMB", true, true, VK_LBUTTON, true},
        {"Captured + RMB", true, true, VK_RBUTTON, true},
        {"Captured + MMB", true, true, VK_MBUTTON, true},
        {"Captured + X1", true, true, VK_XBUTTON1, true},
        {"Captured + X2", true, true, VK_XBUTTON2, true},
    };

    for (const Row& row : table) {
        input::keys::test_reset();
        g_fk.clear();
        set_kiln_state(row.cap, row.kb);
        g_fk.set_down(row.vk, true, true, true);  // both bit 15 and bit 0 set
        const SHORT a = modA.async_key(row.vk);
        g_fk.set_down(row.vk, true, true, true);
        const SHORT k = modA.key_state(row.vk);
        BYTE ks[256]{};
        const BOOL ok = modA.keyboard_state(ks);
        if (row.expect_blocked) {
            checkf(a == 0 && k == 0 && ok && ks[row.vk] == 0, "keys-table", row.name);
        } else {
            checkf(static_cast<uint16_t>(a) == 0x8001u && static_cast<uint16_t>(k) == 0x8001u && ok && ks[row.vk] == 0x81u,
                   "keys-table", row.name);
        }
    }

    // Release latch: Esc pressed while Captured (mod NEVER polled Esc while Captured!), still down after Kiln lets go.
    input::keys::test_reset();
    g_fk.clear();
    set_kiln_state(true, true);
    check(modA.async_key('F') == 0, "keys: blocked observed via another key");
    g_fk.set_down(VK_ESCAPE, true, true, true);  // Esc down closes Kiln's menu
    g_fk.set_down('K', false, true, false);      // 'K' was tapped & released during menu (bit 0 left set!)
    g_fk.set_down(VK_LBUTTON, true, true, true); // LMB still down when menu closes
    set_kiln_state(false, false);

    // Esc and LMB are still down -> MUST stay 0 (both bits) in all three functions!
    BYTE ks[256]{};
    check(modA.async_key(VK_ESCAPE) == 0, "keys-latch: Esc still down after menu close is 0 (async)");
    check(modA.key_state(VK_ESCAPE) == 0, "keys-latch: Esc still down after menu close is 0 (key)");
    check(modA.keyboard_state(ks) && ks[VK_ESCAPE] == 0 && ks[VK_LBUTTON] == 0,
          "keys-latch: Esc and LMB still down after menu close are 0 (keyboard)");
    check(modA.async_key(VK_LBUTTON) == 0, "keys-latch: LMB still down after capture end is 0");
    // 'K' was tapped during block and already released -> bit 0 MUST have been drained!
    check(modA.async_key('K') == 0, "keys-latch: bit 0 from tap during block does not fire after unblock");
    // '1' was NOT down at unblock -> a brand-new press later MUST work immediately!
    g_fk.set_down('1', true, true, false);
    check(static_cast<uint16_t>(modA.async_key('1')) == 0x8001u, "keys-latch: fresh key pressed after unblock works");

    // Esc and LMB come up once -> still 0 on release (no stale bit 0), then a NEW press works!
    g_fk.set_down(VK_ESCAPE, false, true, false);
    g_fk.set_down(VK_LBUTTON, false, true, false);
    check(modA.async_key(VK_ESCAPE) == 0, "keys-latch: Esc up clears latch without leaking bit 0");
    check(modA.key_state(VK_ESCAPE) == 0, "keys-latch: Esc up clears sync latch");
    check(modA.async_key(VK_LBUTTON) == 0, "keys-latch: LMB up clears mouse latch");
    g_fk.set_down(VK_ESCAPE, true, true, true);
    g_fk.set_down(VK_LBUTTON, true, true, true);
    check(static_cast<uint16_t>(modA.async_key(VK_ESCAPE)) == 0x8001u, "keys-latch: next Esc press after release works");
    check(static_cast<uint16_t>(modA.key_state(VK_ESCAPE)) == 0x8001u, "keys-latch: next Esc press works in GetKeyState");
    check(modA.keyboard_state(ks) && ks[VK_ESCAPE] == 0x81u && ks[VK_LBUTTON] == 0x81u,
          "keys-latch: next Esc & LMB press works in GetKeyboardState");
    check(static_cast<uint16_t>(modA.async_key(VK_LBUTTON)) == 0x8001u, "keys-latch: next LMB press after release works");

    // Enter closing chat (KeysBlocked only -> Free) with LMB held across chat: Enter latched, LMB never blocked!
    input::keys::test_reset();
    g_fk.clear();
    set_kiln_state(false, true);
    g_fk.set_down(VK_LBUTTON, true, true, false);
    check(static_cast<uint16_t>(modA.async_key(VK_LBUTTON)) == 0x8001u, "keys-chat: LMB passes while keys_blocked only");
    check(modA.async_key(VK_RETURN) == 0, "keys-chat: Enter withheld while keys_blocked");
    g_fk.set_down(VK_RETURN, true, true, false);
    set_kiln_state(false, false);
    check(modA.async_key(VK_RETURN) == 0, "keys-chat: Enter still down after chat closes stays withheld");
    check(static_cast<uint16_t>(modA.async_key(VK_LBUTTON)) == 0x8000u, "keys-chat: LMB stays down unobstructed");
    g_fk.set_down(VK_RETURN, false, false, false);
    check(modA.async_key(VK_RETURN) == 0, "keys-chat: Enter release clears latch");
    g_fk.set_down(VK_RETURN, true, true, false);
    check(static_cast<uint16_t>(modA.async_key(VK_RETURN)) == 0x8001u, "keys-chat: next Enter press works");

    // GetLastError preservation on asked keys
    set_kiln_state(true, true);
    SetLastError(0x13579u);
    check(modA.async_key('A') == 0 && GetLastError() == 0x13579u, "keys-err: GetAsyncKeyState preserves GetLastError when blocked");
    SetLastError(0x24680u);
    check(modA.key_state('A') == 0 && GetLastError() == 0x24680u, "keys-err: GetKeyState preserves GetLastError when blocked");
    SetLastError(0);
    check(!modA.keyboard_state(nullptr) && GetLastError() == ERROR_NOACCESS,
          "keys-err: GetKeyboardState(nullptr) fails with Windows error");
    set_kiln_state(false, false);
    g_fk.async_err.store(0x777u);
    check(modA.async_key('Z') == 0 && GetLastError() == 0x777u, "keys-err: GetAsyncKeyState keeps Windows error when free");
    g_fk.async_err.store(0);

    // Unwatched mod (index 64) keeps real Windows user32 functions, NOT our filtered thunks!
    input::keys::test_set_backend(nullptr);
    set_kiln_state(true, true);
    BYTE real_ks[256]{};
    // SetKeyboardState affects the calling thread's real Win32 GetKeyState / GetKeyboardState under Wine!
    BYTE set_ks[256]{};
    set_ks['Q'] = 0x81;
    set_ks[VK_LBUTTON] = 0x80;
    const BOOL set_ok = SetKeyboardState(set_ks);
    if (set_ok) {
        const SHORT watched_q = modA.key_state('Q');
        const SHORT unwatched_q = modUnwatched.key_state('Q');
        BYTE w_buf[256]{}, u_buf[256]{};
        modA.keyboard_state(w_buf);
        modUnwatched.keyboard_state(u_buf);
        check(watched_q == 0 && (unwatched_q & 0x8000) != 0,
              "keys-real-wine: watched mod withheld, unwatched mod (index 64) gets real GetKeyState");
        check(w_buf['Q'] == 0 && w_buf[VK_LBUTTON] == 0 && (u_buf['Q'] & 0x80) != 0,
              "keys-real-wine: watched mod withheld, unwatched mod gets real GetKeyboardState");
        // Clear real keyboard state
        BYTE zero[256]{};
        SetKeyboardState(zero);
    } else {
        std::printf("NOTE: SetKeyboardState returned FALSE (%lu) under Wine\n", GetLastError());
    }
    (void)real_ks;

    // Concurrent multi-threaded stress test (lock-free, no hang or data race)
    input::keys::test_set_backend(&backend);
    input::keys::test_reset();
    g_fk.clear();
    g_fk.set_down('W', true, true, false);
    std::atomic<bool> stop{false};
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&, t] {
            BYTE buf[256];
            while (!stop.load(std::memory_order_relaxed)) {
                (void)modA.async_key(t == 0 ? 'W' : (t == 1 ? VK_LBUTTON : VK_ESCAPE));
                (void)modA.key_state('W');
                (void)modA.keyboard_state(buf);
            }
        });
    }
    for (int i = 0; i < 10; ++i) {
        set_kiln_state((i & 1) != 0, (i & 2) != 0);
        g_fk.set_down(VK_ESCAPE, (i & 1) != 0, true, false);
    }
    stop.store(true);
    for (auto& w : workers) w.join();
    check(true, "keys-mt: 4 threads concurrent polling across state transitions finished cleanly");

    input::keys::test_set_backend(nullptr);
    set_kiln_state(false, false);
}

// ---- Test 2: Window procedures -----------------------------------------------------------------

static void test_wndproc_table(LoadedMod& modA) {
    input::window::test_set_raw_input(&fake_raw_input);
    HWND hwnd = make_window_w();
    check(hwnd != nullptr, "wnd: real hidden Unicode window created without DISPLAY");
    if (!hwnd) return;

    ModConfig cfg{};
    cfg.id = 1;
    cfg.log = &g_log;
    modA.config(&cfg);
    check(modA.subclass(hwnd, false), "wnd: mod A subclassed window");
    // GetWindowLongPtrW returns mod A's own proc!
    check(reinterpret_cast<WNDPROC>(modA.get_long_w(hwnd, GWLP_WNDPROC)) == modA.proc(),
          "wnd: GetWindowLongPtrW returns mod A's own proc");
    // Index 0 (game window object) passes through untouched!
    modA.set_long_w(hwnd, 0, 0x12345678LL);
    check(modA.get_long_w(hwnd, 0) == 0x12345678LL, "wnd: index 0 passes through untouched");

    // Table of (state, message) -> (mod gets it?, base gets it?)
    struct MsgCase {
        const char* name;
        UINT msg;
        WPARAM wp;
        LPARAM lp;
        bool free_mod;
        bool kb_mod;
        bool cap_mod;
    };
    const LPARAM rawKeyDown = make_raw_key(0, 'A', true);
    const LPARAM rawMouseMove = make_raw_mouse(1, 0, 0, 10, -5);
    const LPARAM rawMouseWheel = make_raw_mouse(2, RI_MOUSE_WHEEL, static_cast<USHORT>(WHEEL_DELTA));
    const LPARAM rawMouseDown = make_raw_mouse(3, RI_MOUSE_LEFT_BUTTON_DOWN);
    const MsgCase cases[] = {
        {"WM_KEYDOWN", WM_KEYDOWN, 'B', 0, true, false, false},
        {"WM_SYSKEYDOWN", WM_SYSKEYDOWN, VK_F10, 0, true, false, false},
        {"WM_CHAR", WM_CHAR, 'b', 0, true, false, false},
        {"WM_SYSCHAR", WM_SYSCHAR, 'b', 0, true, false, false},
        {"WM_MOUSEMOVE", WM_MOUSEMOVE, 0, MAKELPARAM(50, 60), true, true, false},
        {"WM_MOUSEWHEEL", WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0, true, true, false},
        {"WM_MOUSEHWHEEL", WM_MOUSEHWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0, true, true, false},
        {"WM_LBUTTONDOWN", WM_LBUTTONDOWN, MK_LBUTTON, 0, true, true, false},
        {"WM_LBUTTONDBLCLK", WM_LBUTTONDBLCLK, MK_LBUTTON, 0, true, true, false},
        {"WM_RBUTTONDOWN", WM_RBUTTONDOWN, MK_RBUTTON, 0, true, true, false},
        {"WM_MBUTTONDOWN", WM_MBUTTONDOWN, MK_MBUTTON, 0, true, true, false},
        {"WM_XBUTTONDOWN(X1)", WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), 0, true, true, false},
        {"WM_XBUTTONDOWN(X2)", WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2), 0, true, true, false},
        {"WM_INPUT(key down)", WM_INPUT, RIM_INPUT, rawKeyDown, true, false, false},
        {"WM_INPUT(mouse move)", WM_INPUT, RIM_INPUT, rawMouseMove, true, true, false},
        {"WM_INPUT(mouse wheel)", WM_INPUT, RIM_INPUT, rawMouseWheel, true, true, false},
        {"WM_INPUT(mouse down)", WM_INPUT, RIM_INPUT, rawMouseDown, true, true, false},
        {"WM_USER+7 (non-input)", WM_USER + 7, 11, 22, true, true, true},
        {"WM_SETCURSOR (non-input)", WM_SETCURSOR, 0, HTCLIENT, true, true, true},
        {"WM_SIZE (non-input)", WM_SIZE, 0, MAKELPARAM(100, 100), true, true, true},
    };

    struct StateSpec {
        const char* label;
        bool cap;
        bool kb;
    };
    const StateSpec states[] = {{"Free", false, false}, {"KeysBlocked", false, true}, {"Captured", true, true}};

    for (const StateSpec& st : states) {
        set_kiln_state(st.cap, st.kb);
        for (const MsgCase& c : cases) {
            // Reset held state between independent table rows via WM_KILLFOCUS + clean reinstall on first row
            g_log.clear();
            SendMessageW(hwnd, c.msg, c.wp, c.lp);
            const bool expect_mod = st.cap ? c.cap_mod : (st.kb ? c.kb_mod : c.free_mod);
            const int got_mod = g_log.count_who(1, c.msg);
            const int got_base = g_log.count_who(kBaseId, c.msg);
            std::string desc = std::string(st.label) + " + " + c.name;
            checkf(got_mod == (expect_mod ? 1 : 0) && got_base == 1, "wnd-table", desc.c_str());
        }
        // Clean up any held flags before next state
        SendMessageW(hwnd, WM_KEYUP, 'B', 0);
        SendMessageW(hwnd, WM_SYSKEYUP, VK_F10, 0);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
        SendMessageW(hwnd, WM_RBUTTONUP, 0, 0);
        SendMessageW(hwnd, WM_MBUTTONUP, 0, 0);
        SendMessageW(hwnd, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), 0);
        SendMessageW(hwnd, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), 0);
        SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(4, 'A', false));
        SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(5, RI_MOUSE_LEFT_BUTTON_UP));
    }

    // ---- Release rule in BOTH directions (Radiance-style swallow + Deshrouded-style move rewrite!) ----
    cfg.swallow_wnd_input = true;
    cfg.rewrite_move = true;
    modA.config(&cfg);

    // Direction 1: Press in Free -> Mod sees press -> Kiln captures -> Release MUST still reach Mod!
    set_kiln_state(false, false);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, 'E', 0);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(0, 'G', true));
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(1, RI_MOUSE_RIGHT_BUTTON_DOWN));
    check(g_log.count_who(1, WM_KEYDOWN) == 1 && g_log.count_who(1, WM_LBUTTONDOWN) == 1 &&
              g_log.count_who(1, WM_INPUT) == 2,
          "wnd-rel-dir1: mod saw presses in Free");

    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYUP, 'E', 0);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(2, 'G', false));
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(3, RI_MOUSE_RIGHT_BUTTON_UP));
    check(g_log.count_who(1, WM_KEYUP) == 1 && g_log.count_who(1, WM_LBUTTONUP) == 1 &&
              g_log.count_who(1, WM_INPUT) == 2,
          "wnd-rel-dir1: mod gets matching releases even while Captured");

    // Deshrouded rewrite_move MUST NOT rewrite WM_MOUSEMOVE while Captured!
    g_log.clear();
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(333, 444));
    check(g_log.count_who(1, WM_MOUSEMOVE) == 0 && g_log.count_who(kBaseId, WM_MOUSEMOVE) == 1 &&
              g_log.events[0].lp == MAKELPARAM(333, 444),
          "wnd-move: Deshrouded-style move rewrite skipped while Captured, base gets real coords");

    // Direction 2: Press in Captured -> Mod did NOT see press -> Kiln lets go -> Release MUST skip Mod and reach Base!
    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, (0x01LL << 16));  // scan code 0x01
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(0, VK_ESCAPE, true));
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(1, RI_MOUSE_LEFT_BUTTON_DOWN));
    check(g_log.count_who(1) == 0 && g_log.count_who(kBaseId) == 4,
          "wnd-rel-dir2: presses in Captured skip mod and reach base");

    set_kiln_state(false, false);
    g_log.clear();
    // Auto-repeat (bit 30 set) and matching WM_CHAR of the withheld press must also skip mod!
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, (1LL << 30) | (0x01LL << 16));
    SendMessageW(hwnd, WM_CHAR, 0x1B, (0x01LL << 16));
    // Now releases arrive AFTER Kiln let go: because modA has swallow_wnd_input=true, if modA saw them it would
    // swallow them (base count would be 0)! They MUST skip modA and reach base!
    SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, (0x01LL << 16));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(2, VK_ESCAPE, false));
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(3, RI_MOUSE_LEFT_BUTTON_UP));
    check(g_log.count_who(1) == 0 && g_log.count_who(kBaseId, WM_KEYUP) == 1 &&
              g_log.count_who(kBaseId, WM_LBUTTONUP) == 1 && g_log.count_who(kBaseId, WM_INPUT) == 2,
          "wnd-rel-dir2: withheld releases skip swallowing mod even after Kiln let go, reaching base");

    // Next fresh press in Free reaches mod again!
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, (0x01LL << 16));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    check(g_log.count_who(1, WM_KEYDOWN) == 1 && g_log.count_who(1, WM_LBUTTONDOWN) == 1,
          "wnd-rel-dir2: subsequent fresh press in Free reaches mod");
    SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, 0);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);

    // Release rule for KeysBlocked only: mouse press in KeysBlocked -> Captured -> release reaches mod;
    // key press in KeysBlocked -> Free -> release skips mod!
    set_kiln_state(false, true);
    g_log.clear();
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    SendMessageW(hwnd, WM_KEYDOWN, 'T', 0);
    check(g_log.count_who(1, WM_LBUTTONDOWN) == 1 && g_log.count_who(1, WM_KEYDOWN) == 0,
          "wnd-kb: LMB reaches mod in KeysBlocked, key skips mod");
    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
    check(g_log.count_who(1, WM_LBUTTONUP) == 1, "wnd-kb: LMB release still reaches mod in Captured");
    set_kiln_state(false, false);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYUP, 'T', 0);
    check(g_log.count_who(1, WM_KEYUP) == 0 && g_log.count_who(kBaseId, WM_KEYUP) == 1,
          "wnd-kb: withheld key release skips mod in Free");

    // Restore cleanly
    check(modA.restore_if_top(hwnd, false), "wnd: mod A restored base proc");
    check(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == &BaseWndProcW,
          "wnd: Windows now holds BaseWndProcW directly");
    DestroyWindow(hwnd);
}

// ---- Test 3: Two mods in both orders, restore in & out of order, reload, destroy/recreate, ANSI/Unicode ----

static void test_wndproc_chains(LoadedMod& modA, LoadedMod& modB, LoadedMod& modAGen2) {
    auto run_two_mods = [&](LoadedMod& first, int id1, LoadedMod& second, int id2, const char* label) {
        HWND hwnd = make_window_w();
        ModConfig c1{id1, &g_log}, c2{id2, &g_log};
        first.config(&c1);
        second.config(&c2);

        checkf(first.subclass(hwnd, false), label, "first installs");
        checkf(second.subclass(hwnd, false), label, "second installs on top");
        // Top mod sees its own proc; lower mod sees top's wrapper (NOT its own proc, NOT BaseWndProcW)
        checkf(reinterpret_cast<WNDPROC>(second.get_long_w(hwnd, GWLP_WNDPROC)) == second.proc(), label,
               "top GetWindowLongPtr returns top proc");
        checkf(reinterpret_cast<WNDPROC>(first.get_long_w(hwnd, GWLP_WNDPROC)) != first.proc() &&
                   reinterpret_cast<WNDPROC>(first.get_long_w(hwnd, GWLP_WNDPROC)) != &BaseWndProcW,
               label, "lower GetWindowLongPtr returns top wrapper");

        // Free: order is second -> first -> base
        set_kiln_state(false, false);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
        checkf(g_log.count == 3 && g_log.events[0].who == id2 && g_log.events[1].who == id1 &&
                   g_log.events[2].who == kBaseId,
               label, "Free delivers second -> first -> base");
        SendMessageW(hwnd, WM_KEYUP, 'Z', 0);

        // Captured: BOTH second and first skipped, base still receives!
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'X', 0);
        checkf(g_log.count == 1 && g_log.events[0].who == kBaseId, label, "Captured skips both mods -> base");
        set_kiln_state(false, false);
        SendMessageW(hwnd, WM_KEYUP, 'X', 0);

        // Restore in order: second then first
        checkf(second.restore_if_top(hwnd, false), label, "second restores first");
        checkf(reinterpret_cast<WNDPROC>(first.get_long_w(hwnd, GWLP_WNDPROC)) == first.proc(), label,
               "first is back on top and sees its own proc");
        // Verify first STILL filters after second restored!
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
        checkf(g_log.count == 1 && g_log.events[0].who == kBaseId, label, "first still filters after second restored");
        set_kiln_state(false, false);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
        checkf(first.restore_if_top(hwnd, false), label, "first restores base");
        checkf(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == &BaseWndProcW, label,
               "base restored cleanly");

        // Restore OUT OF ORDER (like Worst Map Mod's SetMinimapMouseControl(false)):
        // first installs, second installs on top, first force-restores base directly!
        checkf(first.subclass(hwnd, false) && second.subclass(hwnd, false), label, "re-subclass both");
        first.force_restore(hwnd, false);
        checkf(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == &BaseWndProcW, label,
               "out-of-order force restore puts base back");
        checkf(!second.restore_if_top(hwnd, false), label, "second sees it is no longer on top");
        // Re-installing second after out-of-order restore still works and filters!
        checkf(second.subclass(hwnd, false), label, "second re-subclasses after out-of-order restore");
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'Q', 0);
        checkf(g_log.count == 1 && g_log.events[0].who == kBaseId, label, "re-subclassed second filters");
        set_kiln_state(false, false);
        SendMessageW(hwnd, WM_KEYUP, 'Q', 0);
        second.restore_if_top(hwnd, false);
        DestroyWindow(hwnd);
    };

    run_two_mods(modA, 1, modB, 2, "two-mods-AB");
    run_two_mods(modB, 2, modA, 1, "two-mods-BA");

    // ---- Hot reload with old generation's procedure STILL in the chain ----
    {
        HWND hwnd = make_window_w();
        ModConfig c1{11, &g_log}, c2{12, &g_log};
        modA.config(&c1);
        modAGen2.config(&c2);

        check(modA.subclass(hwnd, false), "reload: gen 1 subclasses");
        // Gen 1 stays in chain! Gen 2 reads GetWindowLongPtrW (must get gen 1's wrapper, NOT gen 1's raw proc!)
        const WNDPROC seen_by_gen2 = reinterpret_cast<WNDPROC>(modAGen2.get_long_w(hwnd, GWLP_WNDPROC));
        check(seen_by_gen2 != nullptr && seen_by_gen2 != modA.proc() && seen_by_gen2 != &BaseWndProcW,
              "reload: gen 2 sees gen 1's callable wrapper, not gen 1's raw proc");
        // Meanwhile gen 1 STILL sees its own raw proc if it checks during prepare/failed reload!
        check(reinterpret_cast<WNDPROC>(modA.get_long_w(hwnd, GWLP_WNDPROC)) == modA.proc(),
              "reload: gen 1 still sees its own proc");
        // Gen 2 installs on top of gen 1: chain is gen2 -> gen1 -> base (NO infinite loop!)
        check(modAGen2.subclass(hwnd, false), "reload: gen 2 subclasses on top of gen 1");
        set_kiln_state(false, false);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'R', 0);
        check(g_log.count == 3 && g_log.events[0].who == 12 && g_log.events[1].who == 11 && g_log.events[2].who == kBaseId,
              "reload: Free runs gen2 -> gen1 -> base without loop");
        SendMessageW(hwnd, WM_KEYUP, 'R', 0);

        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'R', 0);
        check(g_log.count == 1 && g_log.events[0].who == kBaseId, "reload: Captured skips both gen2 and gen1");
        set_kiln_state(false, false);
        SendMessageW(hwnd, WM_KEYUP, 'R', 0);

        check(modAGen2.restore_if_top(hwnd, false), "reload: gen 2 restores gen 1");
        check(modA.restore_if_top(hwnd, false), "reload: gen 1 restores base");
        check(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == &BaseWndProcW, "reload: base restored");
        DestroyWindow(hwnd);
    }

    // ---- Same mod installing the exact same proc twice in a row (must not self-loop) ----
    {
        HWND hwnd = make_window_w();
        ModConfig c1{1, &g_log};
        modA.config(&c1);
        check(modA.subclass(hwnd, false), "reinstall-same: first install");
        const auto second_prev = reinterpret_cast<WNDPROC>(
            modA.set_long_w(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(modA.proc())));
        check(second_prev == modA.proc(), "reinstall-same: second install returns own proc");
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'L', 0);
        check(g_log.count == 1 && g_log.events[0].who == kBaseId, "reinstall-same: Captured skips mod cleanly without loop");
        set_kiln_state(false, false);
        SendMessageW(hwnd, WM_KEYUP, 'L', 0);
        modA.restore_if_top(hwnd, false);
        DestroyWindow(hwnd);
    }

    // ---- Same mod installing a second proc on top of its first, then restoring the first ----
    {
        HWND hwnd = make_window_w();
        ModConfig c1{1, &g_log};
        modA.config(&c1);
        check(modA.subclass(hwnd, false), "two-procs: proc1 installs");
        const auto prev2 = reinterpret_cast<WNDPROC>(
            modA.set_long_w(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(modA.proc2())));
        modA.set_prev2(prev2);
        check(prev2 == modA.proc(), "two-procs: SetWindowLongPtr returns proc1 to same mod");
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hwnd, WM_KEYDOWN, 'P', 0);
        check(g_log.count == 1 && g_log.events[0].who == kBaseId, "two-procs: Captured skips both proc2 and proc1");
        set_kiln_state(false, false);
        SendMessageW(hwnd, WM_KEYUP, 'P', 0);
        modA.set_long_w(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev2));
        check(reinterpret_cast<WNDPROC>(modA.get_long_w(hwnd, GWLP_WNDPROC)) == modA.proc(),
              "two-procs: restoring proc1 puts proc1's wrapper back cleanly (no loop)");
        g_log.clear();
        SendMessageW(hwnd, WM_USER + 1, 0, 0);
        check(g_log.count == 2 && g_log.events[0].who == 1 && g_log.events[1].who == kBaseId,
              "two-procs: restored proc1 runs cleanly without loop");
        modA.restore_if_top(hwnd, false);
        DestroyWindow(hwnd);
    }

    // ---- Window destroyed and a new window created ----
    {
        HWND h1 = make_window_w();
        ModConfig c1{1, &g_log};
        c1.swallow_wnd_input = true;
        modA.config(&c1);
        check(modA.subclass(h1, false), "recreate: subclass window 1");
        set_kiln_state(true, true);
        SendMessageW(h1, WM_KEYDOWN, 'D', 0);  // withheld on window 1
        g_log.clear();
        DestroyWindow(h1);
        check(g_log.count_who(1, WM_NCDESTROY) == 1, "recreate: WM_NCDESTROY reaches mod even while Captured");

        HWND h2 = make_window_w();
        check(modA.subclass(h2, false), "recreate: subclass new window 2");
        set_kiln_state(false, false);
        g_log.clear();
        SendMessageW(h2, WM_KEYUP, 'D', 0);  // must NOT inherit window 1's withheld state!
        check(g_log.count_who(1, WM_KEYUP) == 1, "recreate: new window starts with clean state");
        modA.restore_if_top(h2, false);
        DestroyWindow(h2);
    }

    // ---- ANSI and Unicode combinations ----
    {
        ModConfig c1{1, &g_log};
        modA.config(&c1);

        // 1. ANSI window + ANSI SetWindowLongPtrA
        HWND ha = make_window_a();
        check(ha != nullptr && !IsWindowUnicode(ha), "ansi: ANSI window created");
        check(modA.subclass(ha, true), "ansi: subclass ANSI window with SetWindowLongPtrA");
        check(reinterpret_cast<WNDPROC>(modA.get_long_a(ha, GWLP_WNDPROC)) == modA.proc(),
              "ansi: GetWindowLongPtrA returns mod proc");
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageA(ha, WM_CHAR, 'x', 0);
        check(g_log.count_who(1, WM_CHAR) == 0 && g_log.count_who(kBaseId, WM_CHAR) == 1,
              "ansi: Captured skips ANSI mod proc and reaches ANSI base");
        set_kiln_state(false, false);
        g_log.clear();
        SendMessageA(ha, WM_CHAR, 'y', 0);
        check(g_log.count_who(1, WM_CHAR) == 1 && g_log.count_who(kBaseId, WM_CHAR) == 1,
              "ansi: Free delivers to ANSI mod proc and ANSI base");
        check(modA.restore_if_top(ha, true), "ansi: restores ANSI base");
        check(reinterpret_cast<WNDPROC>(GetWindowLongPtrA(ha, GWLP_WNDPROC)) == &BaseWndProcA, "ansi: base proc back");
        DestroyWindow(ha);

        // 2. Unicode window + ANSI SetWindowLongPtrA (tests Win32 0xFFFFxxxx thunk handle!)
        HWND hw = make_window_w();
        check(IsWindowUnicode(hw) != FALSE, "ansi-on-uni: Unicode window created");
        check(modA.subclass(hw, true), "ansi-on-uni: ANSI subclass on Unicode window");
        check(reinterpret_cast<WNDPROC>(modA.get_long_a(hw, GWLP_WNDPROC)) == modA.proc(),
              "ansi-on-uni: GetWindowLongPtrA returns mod proc");
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageW(hw, WM_CHAR, L'z', 0);
        check(g_log.count_who(1, WM_CHAR) == 0 && g_log.count_who(kBaseId, WM_CHAR) == 1 && g_log.events[0].wp == L'z',
              "ansi-on-uni: Captured skips ANSI mod and reaches Unicode base via thunk handle");
        check(modA.restore_if_top(hw, true), "ansi-on-uni: restores Unicode base via thunk handle");
        check(after(hw, true) == control(true), "ansi-on-uni: the window ends as it would without the adapter");
        DestroyWindow(hw);

        // 3. ANSI window + Unicode SetWindowLongPtrW
        HWND ha2 = make_window_a();
        check(modA.subclass(ha2, false), "uni-on-ansi: Unicode subclass on ANSI window");
        set_kiln_state(true, true);
        g_log.clear();
        SendMessageA(ha2, WM_CHAR, 'k', 0);
        check(g_log.count_who(1, WM_CHAR) == 0 && g_log.count_who(kBaseId, WM_CHAR) == 1 && g_log.events[0].wp == 'k',
              "uni-on-ansi: Captured skips Unicode mod and reaches ANSI base");
        check(modA.restore_if_top(ha2, false), "uni-on-ansi: restores ANSI base");
        check(after(ha2, false) == control(false), "uni-on-ansi: the window ends as it would without the adapter");
        for (bool uni : {true, false}) {
            const After c = control(uni);
            std::printf("  without the adapter, a window made %s: Unicode %d, first procedure back %d\n", uni ? "Unicode" : "ANSI",
                        c.unicode, c.first_proc_back);
        }
        DestroyWindow(ha2);
    }
    set_kiln_state(false, false);
}

// ---- Test 4: Message hooks (WH_GETMESSAGE, PM_NOREMOVE, WM_NULL, UnhookWindowsHookEx) ----------

static void drain_queue(HWND hwnd) {
    MSG m{};
    while (PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE)) {}
}

static void test_message_hooks(LoadedMod& modA, LoadedMod& modB) {
    input::window::test_set_raw_input(&fake_raw_input);
    HWND hwnd = make_window_w();
    const DWORD tid = GetCurrentThreadId();
    ModConfig cfg{};
    cfg.id = 21;
    cfg.log = &g_log;
    cfg.hook_swallow = true;
    cfg.hook_on_noremove = false;
    modA.config(&cfg);

    HHOOK h = modA.install_hook(WH_GETMESSAGE, tid, false);
    check(h != nullptr, "hook: SetWindowsHookExW(WH_GETMESSAGE) succeeded");
    if (!h) {
        DestroyWindow(hwnd);
        return;
    }

    // Table of (state, posted message) -> did mod swallow it to WM_NULL?
    struct HookRow {
        const char* name;
        UINT msg;
        WPARAM wp;
        LPARAM lp;
        bool free_swallow;
        bool kb_swallow;
        bool cap_swallow;
    };
    const LPARAM rk = make_raw_key(0, 'F', true);
    const LPARAM rm = make_raw_mouse(1, RI_MOUSE_WHEEL, static_cast<USHORT>(WHEEL_DELTA));
    const HookRow rows[] = {
        {"WM_KEYDOWN", WM_KEYDOWN, 'F', 0, true, false, false},
        {"WM_CHAR", WM_CHAR, 'f', 0, true, false, false},
        {"WM_LBUTTONDOWN", WM_LBUTTONDOWN, MK_LBUTTON, 0, true, true, false},
        {"WM_MOUSEWHEEL", WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0, true, true, false},
        {"WM_MOUSEMOVE", WM_MOUSEMOVE, 0, MAKELPARAM(10, 20), true, true, false},
        {"WM_INPUT(key)", WM_INPUT, RIM_INPUT, rk, true, false, false},
        {"WM_INPUT(mouse wheel)", WM_INPUT, RIM_INPUT, rm, true, true, false},
        {"WM_USER+9 (non-input)", WM_USER + 9, 1, 2, false, false, false},
    };
    struct StateSpec {
        const char* label;
        bool cap, kb;
    };
    const StateSpec states[] = {{"Free", false, false}, {"KeysBlocked", false, true}, {"Captured", true, true}};

    for (const StateSpec& st : states) {
        set_kiln_state(st.cap, st.kb);
        for (const HookRow& r : rows) {
            drain_queue(hwnd);
            g_log.clear();
            PostMessageW(hwnd, r.msg, r.wp, r.lp);
            MSG out{};
            const BOOL got = PeekMessageW(&out, hwnd, 0, 0, PM_REMOVE);
            const bool expect_swallow = st.cap ? r.cap_swallow : (st.kb ? r.kb_swallow : r.free_swallow);
            const bool expect_seen = (r.msg == WM_USER + 9) ? true : expect_swallow;
            std::string desc = std::string(st.label) + " + " + r.name;
            checkf(got && (out.message == (expect_swallow ? WM_NULL : r.msg)) &&
                       g_log.count_who(21, r.msg, 1) == (expect_seen ? 1 : 0),
                   "hook-table", desc.c_str());
        }
        // Reset held state with releases
        PostMessageW(hwnd, WM_KEYUP, 'F', 0);
        PostMessageW(hwnd, WM_LBUTTONUP, 0, 0);
        PostMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(2, 'F', false));
        drain_queue(hwnd);
    }

    // PM_NOREMOVE followed by PM_REMOVE + release rule in BOTH directions!
    // Direction 1: Press in Free -> Peek(PM_NOREMOVE) + Peek(PM_REMOVE) of release in Captured!
    set_kiln_state(false, false);
    drain_queue(hwnd);
    PostMessageW(hwnd, WM_KEYDOWN, 'H', 0);
    MSG m{};
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    check(m.message == WM_NULL, "hook-noremove-dir1: press in Free swallowed by mod");

    set_kiln_state(true, true);
    g_log.clear();
    PostMessageW(hwnd, WM_KEYUP, 'H', 0);
    MSG peek1{}, peek2{};
    PeekMessageW(&peek1, hwnd, 0, 0, PM_NOREMOVE);  // must NOT clear saw_key['H']!
    PeekMessageW(&peek2, hwnd, 0, 0, PM_REMOVE);    // must STILL deliver release to mod!
    check(peek2.message == WM_NULL && g_log.count_who(21, WM_KEYUP, 1) == 1,
          "hook-noremove-dir1: PM_NOREMOVE did not eat saw_key, PM_REMOVE delivered release in Captured");

    // Direction 2: Press in Captured -> Peek(PM_NOREMOVE) + Peek(PM_REMOVE) of release in Free!
    set_kiln_state(true, true);
    PostMessageW(hwnd, WM_KEYDOWN, 'J', 0);
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    check(m.message == WM_KEYDOWN, "hook-noremove-dir2: press in Captured kept intact (not WM_NULL)");

    set_kiln_state(false, false);
    g_log.clear();
    PostMessageW(hwnd, WM_KEYUP, 'J', 0);
    PeekMessageW(&peek1, hwnd, 0, 0, PM_NOREMOVE);  // must NOT clear withheld_key['J']!
    PeekMessageW(&peek2, hwnd, 0, 0, PM_REMOVE);    // must STILL skip mod so message stays WM_KEYUP!
    check(peek2.message == WM_KEYUP && g_log.count_who(21, WM_KEYUP, 1) == 0,
          "hook-noremove-dir2: PM_NOREMOVE did not eat withheld_key, PM_REMOVE kept release from mod");

    // Town-Portals style hook (acts on PM_NOREMOVE too!): blocked input must NOT become WM_NULL on PM_NOREMOVE!
    cfg.hook_on_noremove = true;
    modA.config(&cfg);
    set_kiln_state(true, true);
    g_log.clear();
    PostMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(3, 'E', true));
    PeekMessageW(&peek1, hwnd, 0, 0, PM_NOREMOVE);
    PeekMessageW(&peek2, hwnd, 0, 0, PM_REMOVE);
    check(peek1.message == WM_INPUT && peek2.message == WM_INPUT && g_log.count_who(21) == 0,
          "hook-town-portals: PM_NOREMOVE blocked input is not turned into WM_NULL");
    // Raw release of that withheld 'E' after Kiln lets go must still skip mod!
    set_kiln_state(false, false);
    g_log.clear();
    PostMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(4, 'E', false));
    PeekMessageW(&peek1, hwnd, 0, 0, PM_NOREMOVE);
    PeekMessageW(&peek2, hwnd, 0, 0, PM_REMOVE);
    check(peek1.message == WM_INPUT && peek2.message == WM_INPUT && g_log.count_who(21) == 0,
          "hook-raw-rel-dir2: raw key release after unblock skips mod on PM_NOREMOVE and PM_REMOVE");

    // Two mods with WH_GETMESSAGE hooks stacked on the same thread
    cfg.hook_on_noremove = false;
    modA.config(&cfg);
    ModConfig cfgB2{23, &g_log};
    cfgB2.hook_swallow = false;  // observes without swallowing so both hooks run in Free
    modB.config(&cfgB2);
    HHOOK hb2 = modB.install_hook(WH_GETMESSAGE, tid, false);
    check(hb2 != nullptr, "hook-two: second WH_GETMESSAGE hook installed");
    set_kiln_state(true, true);
    g_log.clear();
    PostMessageW(hwnd, WM_KEYDOWN, 'M', 0);
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    check(m.message == WM_KEYDOWN && g_log.count_who(21) == 0 && g_log.count_who(23) == 0,
          "hook-two: Captured skips both WH_GETMESSAGE hooks and leaves message intact");
    set_kiln_state(false, false);
    PostMessageW(hwnd, WM_KEYUP, 'M', 0);
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    g_log.clear();
    PostMessageW(hwnd, WM_KEYDOWN, 'M', 0);
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    check(m.message == WM_NULL && g_log.count_who(23, WM_KEYDOWN, 1) == 1 && g_log.count_who(21, WM_KEYDOWN, 1) == 1,
          "hook-two: Free runs both hooks in LIFO order");
    PostMessageW(hwnd, WM_KEYUP, 'M', 0);
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    modB.unhook(hb2);

    // UnhookWindowsHookEx with the handle mod A has!
    check(modA.unhook(h) != FALSE, "hook: UnhookWindowsHookEx succeeds with mod's handle");
    set_kiln_state(false, false);
    g_log.clear();
    PostMessageW(hwnd, WM_KEYDOWN, 'U', 0);
    PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    check(m.message == WM_KEYDOWN && g_log.count_who(21) == 0, "hook: after unhook, mod no longer sees messages");

    // ANSI SetWindowsHookExA(WH_GETMESSAGE)
    cfg.hook_on_noremove = false;
    modA.config(&cfg);
    HHOOK ha = modA.install_hook(WH_GETMESSAGE, tid, true);
    check(ha != nullptr, "hook-ansi: SetWindowsHookExA(WH_GETMESSAGE) succeeded");
    set_kiln_state(true, true);
    PostMessageA(hwnd, WM_KEYDOWN, 'V', 0);
    PeekMessageA(&m, hwnd, 0, 0, PM_REMOVE);
    check(m.message == WM_KEYDOWN, "hook-ansi: Captured keeps message intact");
    check(modA.unhook(ha) != FALSE, "hook-ansi: UnhookWindowsHookEx succeeds");

    // Other hook kind (WH_CALLWNDPROC) passes through untouched!
    ModConfig cfgB{22, &g_log};
    modB.config(&cfgB);
    HHOOK hc = modB.install_hook(WH_CALLWNDPROC, tid, false);
    check(hc != nullptr, "hook-other: SetWindowsHookExW(WH_CALLWNDPROC) passes through");
    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    check(g_log.count_who(22, WM_KEYDOWN, 2) == 1, "hook-other: WH_CALLWNDPROC passes through even while Captured");
    modB.unhook(hc);

    set_kiln_state(false, false);
    DestroyWindow(hwnd);
}

// ---- Test 5: Kiln takes and gives back the input while no mod asks -------------------------------

// The game's UI frames for `ms` milliseconds.
static void run_frames(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    do {
        input::keys::step();
        Sleep(5);
    } while (GetTickCount64() < end);
}

static void test_rare_questions(LoadedMod& modA) {
    const input::keys::Backend backend{&fake_async_key, &fake_key_state, &fake_keyboard_state};
    input::keys::test_set_backend(&backend);
    auto clean = [] {
        set_kiln_state(false, false);
        input::keys::test_reset();
        g_fk.clear();
    };

    // A mod asks while Kiln has the input, then not again until the player presses its key much later.
    clean();
    set_kiln_state(true, true);
    check(modA.async_key('G') == 0, "rare: withheld while captured");
    set_kiln_state(false, false);
    run_frames(20);
    g_fk.set_down('G', true, true, false);
    check(static_cast<uint16_t>(modA.async_key('G')) == 0x8001u, "rare: first question after Kiln closed gets the player's press");
    check(static_cast<uint16_t>(modA.key_state('G')) == 0x8000u, "rare: the same for GetKeyState");

    // Nobody asked while Kiln had the input: a key still down from the menu is Kiln's all the same.
    clean();
    set_kiln_state(true, true);
    run_frames(20);
    g_fk.set_down(VK_RETURN, true, true, false);
    g_fk.set_down(VK_LBUTTON, true, true, false);
    run_frames(20);
    set_kiln_state(false, false);
    run_frames(20);
    BYTE ks[256]{};
    check(modA.async_key(VK_RETURN) == 0 && modA.async_key(VK_LBUTTON) == 0, "rare: key and button held from the menu stay withheld");
    check(modA.key_state(VK_RETURN) == 0 && modA.keyboard_state(ks) && ks[VK_RETURN] == 0 && ks[VK_LBUTTON] == 0,
          "rare: held from the menu, GetKeyState and GetKeyboardState");

    // They come up while nobody asks; the next question comes with the next press.
    g_fk.set_down(VK_RETURN, false);
    g_fk.set_down(VK_LBUTTON, false);
    run_frames(250);
    g_fk.set_down(VK_RETURN, true, true, false);
    g_fk.set_down(VK_LBUTTON, true, true, false);
    check(static_cast<uint16_t>(modA.key_state(VK_RETURN)) == 0x8000u, "rare: release nobody asked for ends the withholding (GetKeyState)");
    check(static_cast<uint16_t>(modA.async_key(VK_RETURN)) == 0x8001u && static_cast<uint16_t>(modA.async_key(VK_LBUTTON)) == 0x8001u,
          "rare: release nobody asked for ends the withholding (GetAsyncKeyState)");

    // A mod that asks for Shift only together with its key (GetKeyState in a message hook).
    clean();
    set_kiln_state(true, true);
    g_fk.set_down(VK_SHIFT, true, true, false);
    run_frames(20);
    set_kiln_state(false, false);
    run_frames(20);
    check(modA.key_state(VK_SHIFT) == 0, "rare: Shift held from the menu is withheld");
    g_fk.set_down(VK_SHIFT, false);
    run_frames(250);
    g_fk.set_down(VK_SHIFT, true, true, false);
    check(static_cast<uint16_t>(modA.key_state(VK_SHIFT)) == 0x8000u, "rare: Shift pressed again counts for a mod that never saw it up");

    // The key is up, but the window thread has not read its messages yet: GetKeyState still says down and stays withheld.
    clean();
    set_kiln_state(true, true);
    g_fk.set_down(VK_ESCAPE, true, true, false);
    run_frames(20);
    set_kiln_state(false, false);
    run_frames(10);
    g_fk.async_val[VK_ESCAPE].store(0);
    input::keys::step();
    input::keys::step();
    check(modA.key_state(VK_ESCAPE) == 0, "rare: queue still says down right after the release, no late press");

    // Tapped so quickly that it is up before Kiln lets go; the thread that asks has not read its messages yet, the UI thread
    // has nothing in its own queue.
    clean();
    set_kiln_state(true, true);
    run_frames(20);
    g_fk.async_val[VK_ESCAPE].store(1);
    g_fk.sync_val[VK_ESCAPE].store(0x8000);
    set_kiln_state(false, false);
    input::keys::step();
    check(modA.key_state(VK_ESCAPE) == 0, "rare: a tap for Kiln is no late press in GetKeyState");
    run_frames(20);
    g_fk.sync_val[VK_ESCAPE].store(0);
    check(modA.key_state(VK_ESCAPE) == 0, "rare: the queue has caught up");
    g_fk.set_down(VK_ESCAPE, true, true, false);
    check(static_cast<uint16_t>(modA.key_state(VK_ESCAPE)) == 0x8000u, "rare: the next press after the tap counts");

    // Looking at the withheld keys leaves the "pressed since the last question" bit of all others alone.
    g_fk.set_down('Q', false, true, false);
    run_frames(20);
    check(static_cast<uint16_t>(modA.async_key('Q')) == 0x0001u, "rare: a tap of another key is still there for the mod");

    clean();
    input::keys::test_set_backend(nullptr);
}

// A text field of a Kiln window that leaves mouse and controller to the game (kiln.ui.widgets).
static void test_text_field(LoadedMod& modA, const KilnUiApi& ui) {
    const input::keys::Backend backend{&fake_async_key, &fake_key_state, &fake_keyboard_state};
    input::keys::test_set_backend(&backend);
    input::keys::test_reset();
    g_fk.clear();
    set_kiln_state(false, false);
    KilnUiWidgetsApi widgets{};
    widgets.header.size = sizeof widgets;
    widgets.header.version = KILN_UI_WIDGETS_VERSION;
    widgets.input = &fake_widgets_input;
    // Kiln draws for `ms` milliseconds; the game's UI frames go on meanwhile.
    auto draw = [](DWORD ms) {
        for (const ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(5)) {
            ++g_drawn_frame;
            input::keys::step();
        }
    };
    auto tap = [&](int vk) {  // a fresh press: does the mod get it?
        g_fk.set_down(vk, true, true, false);
        const bool got = (modA.async_key(vk) & 0x8000) != 0;
        g_fk.set_down(vk, false);
        (void)modA.async_key(vk);
        return got;
    };

    input::use(&ui, &widgets);
    g_text_active = false;
    draw(60);
    check(tap('K') && tap(VK_LBUTTON), "text: Kiln draws, no text field in use: keys are the mod's");
    g_text_active = true;
    draw(60);
    check(!tap('K') && !tap(VK_RETURN), "text: typing into a Kiln window's field, keys are withheld");
    check(tap(VK_LBUTTON) && !input::captured(), "text: mouse and controller stay the game's and the mods'");
    g_text_active = false;
    draw(60);
    check(tap('K'), "text: field left, keys are the mod's again");

    // The window closes with its field in use: nothing is drawn any more, the last frame's flag stays.
    g_text_active = true;
    draw(60);
    check(!tap('K'), "text-stale: typing");
    run_frames(400);
    check(tap('K') && tap(VK_RETURN), "text-stale: the last window closed while typing, the mod's keys live again");
    // Kiln drew at some time since anybody looked, and has stopped: no proof that somebody types.
    Sleep(400);
    ++g_drawn_frame;
    check(tap('K'), "text-stale: an old frame nobody saw counts for nothing");
    run_frames(60);
    check(tap('K'), "text-stale: nor does it later");

    // Asked at most once per clock tick, and not at all while kiln.ui itself says that the keys are Kiln's.
    draw(40);
    set_kiln_state(false, false);
    g_widgets_asked = 0;
    const ULONGLONG from = GetTickCount64();
    for (int i = 0; i < 2000; ++i) (void)modA.async_key('K');
    const ULONGLONG ticks = GetTickCount64() - from;
    check(g_widgets_asked.load() >= 1 && static_cast<ULONGLONG>(g_widgets_asked.load()) <= ticks + 1, "text: asked once per clock tick");
    set_kiln_state(false, true);
    g_widgets_asked = 0;
    check(modA.async_key('K') == 0 && g_widgets_asked.load() == 0, "text: not asked while kiln.ui says blocked");
    set_kiln_state(false, false);

    // A shorter table of an older Kiln, and none at all: as before.
    widgets.header.size = offsetof(KilnUiWidgetsApi, input);
    input::use(&ui, &widgets);
    g_widgets_asked = 0;
    draw(60);
    check(tap('K') && g_widgets_asked.load() == 0, "text: a kiln.ui.widgets without input is not asked");
    input::use(&ui);
    draw(60);
    check(tap('K') && g_widgets_asked.load() == 0, "text: without kiln.ui.widgets nothing changes");
    g_text_active = false;
    input::keys::test_reset();
    g_fk.clear();
    input::keys::test_set_backend(nullptr);
}

// Without kiln.ui (a server, an older Kiln) a mod talks to Windows itself.
static void test_without_ui(LoadedMod& modA, const KilnUiApi& ui) {
    input::use(nullptr);
    g_ui_capturing = g_ui_keys_blocked = true;
    HWND hwnd = make_window_w();
    ModConfig cfg{};
    cfg.id = 61;
    cfg.log = &g_log;
    modA.config(&cfg);
    check(modA.subclass(hwnd, false) && reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == modA.proc(),
          "no-ui: Windows holds the mod's own procedure");
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, 'N', 0);
    check(g_log.count_who(61, WM_KEYDOWN) == 1, "no-ui: nothing is withheld");
    check(modA.restore_if_top(hwnd, false), "no-ui: the mod takes it out again");
    DestroyWindow(hwnd);
    input::use(&ui);
    set_kiln_state(false, false);
}

// ---- Test 6: one press that comes twice, presses nobody saw the end of ---------------------------

static void test_press_twins(LoadedMod& modA) {
    input::window::test_set_raw_input(&fake_raw_input);
    constexpr LPARAM kEscScan = 0x01LL << 16, kRepeat = 1LL << 30;
    HWND hwnd = make_window_w();
    ModConfig cfg{};
    cfg.id = 41;
    cfg.log = &g_log;
    cfg.swallow_wnd_input = true;
    modA.config(&cfg);
    check(modA.subclass(hwnd, false), "twin: mod subclassed");

    // Kiln closes its menu on Escape's raw record; the window message of the same press comes after that.
    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(0, VK_ESCAPE, true));
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(1, RI_MOUSE_LEFT_BUTTON_DOWN));
    set_kiln_state(false, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, kEscScan);
    SendMessageW(hwnd, WM_CHAR, 0x1B, kEscScan);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    check(g_log.count_who(41) == 0 && g_log.count_who(kBaseId, WM_KEYDOWN) == 1 && g_log.count_who(kBaseId, WM_LBUTTONDOWN) == 1,
          "twin: Escape and the click that closed Kiln's menu do not reach the mod as window messages");
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, kEscScan | kRepeat);
    g_log.clear();
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(2, VK_ESCAPE, false));
    SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, kEscScan);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(3, RI_MOUSE_LEFT_BUTTON_UP));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
    check(g_log.count_who(41) == 0 && g_log.count_who(kBaseId, WM_KEYUP) == 1 && g_log.count_who(kBaseId, WM_LBUTTONUP) == 1,
          "twin: their releases go to Kiln and the game");
    g_log.clear();
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(4, VK_ESCAPE, true));
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, kEscScan);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(5, RI_MOUSE_LEFT_BUTTON_DOWN));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    check(g_log.count_who(41, WM_INPUT) == 2 && g_log.count_who(41, WM_KEYDOWN) == 1 && g_log.count_who(41, WM_LBUTTONDOWN) == 1,
          "twin: the next press reaches the mod both ways");
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(6, VK_ESCAPE, false));
    SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, kEscScan);
    SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(7, RI_MOUSE_LEFT_BUTTON_UP));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);

    // A key pressed for the mod came up in another window (Alt+Tab). The next press is Kiln's, and so is its release.
    SendMessageW(hwnd, WM_KEYDOWN, 'S', 0);
    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
    set_kiln_state(true, true);
    SendMessageW(hwnd, WM_KEYDOWN, 'S', 0);
    set_kiln_state(false, false);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYUP, 'S', 0);
    check(g_log.count_who(41) == 0 && g_log.count_who(kBaseId, WM_KEYUP) == 1,
          "stale: release of Kiln's press is not swallowed by a mod that lost an earlier release");
    // held for the mod while Kiln opens: repeats stay away, the release still comes
    SendMessageW(hwnd, WM_KEYDOWN, 'D', 0);
    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, 'D', kRepeat);
    SendMessageW(hwnd, WM_KEYUP, 'D', 0);
    check(g_log.count_who(41, WM_KEYDOWN) == 0 && g_log.count_who(41, WM_KEYUP) == 1, "stale: a key held for the mod still comes up for it");
    set_kiln_state(false, false);
    modA.restore_if_top(hwnd, false);

    // Message hooks never see the window lose the focus (that message is sent, not posted).
    cfg.id = 42;
    cfg.swallow_wnd_input = false;
    cfg.hook_swallow = true;
    modA.config(&cfg);
    drain_queue(hwnd);
    HHOOK h = modA.install_hook(WH_GETMESSAGE, GetCurrentThreadId(), false);
    check(h != nullptr, "stale-hook: hook installed");
    auto post_raw = [&](size_t slot, USHORT vk, bool down) {
        MSG m{};
        PostMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(slot, vk, down));
        PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
        return m.message == WM_NULL;  // the mod got it (and swallowed it)
    };
    check(post_raw(0, 'S', true), "stale-hook: press for the mod");
    set_kiln_state(true, true);
    check(!post_raw(1, 'R', true), "stale-hook: press for Kiln");
    set_kiln_state(false, false);
    check(!post_raw(2, 'R', true), "stale-hook: Windows repeats the held key, still Kiln's");
    Sleep(1700);  // both keys came up in another window
    check(post_raw(3, 'R', true), "stale-hook: the next press reaches the mod");
    check(post_raw(4, 'R', false), "stale-hook: and its release");
    set_kiln_state(true, true);
    check(!post_raw(5, 'S', true), "stale-hook: a press for Kiln of the other key");
    set_kiln_state(false, false);
    check(!post_raw(6, 'S', false), "stale-hook: its release is Kiln's too");
    modA.unhook(h);
    drain_queue(hwnd);
    DestroyWindow(hwnd);
}

// ---- Test 7: a mod starts to listen while something is held for Kiln -----------------------------

static void test_install_while_held(LoadedMod& modA) {
    const input::keys::Backend backend{&fake_async_key, &fake_key_state, &fake_keyboard_state};
    input::keys::test_set_backend(&backend);
    input::keys::test_reset();
    g_fk.clear();
    HWND hwnd = make_window_w();
    ModConfig cfg{};
    cfg.id = 51;
    cfg.log = &g_log;
    cfg.swallow_wnd_input = true;
    modA.config(&cfg);

    for (const bool closed_first : {false, true}) {
        const char* label = closed_first ? "installed right after Kiln closed" : "installed while captured";
        input::keys::test_reset();
        g_fk.clear();
        set_kiln_state(true, true);
        input::keys::step();
        g_fk.set_down(VK_LBUTTON, true, true, false);
        g_fk.set_down('Y', true, true, false);
        if (closed_first) {
            set_kiln_state(false, false);
            input::keys::step();
        }
        checkf(modA.subclass(hwnd, false), "held-install", label);
        set_kiln_state(false, false);
        g_log.clear();
        SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
        SendMessageW(hwnd, WM_KEYUP, 'Y', 0);
        SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_key(0, 'Y', false));
        SendMessageW(hwnd, WM_INPUT, RIM_INPUT, make_raw_mouse(1, RI_MOUSE_LEFT_BUTTON_UP));
        checkf(g_log.count_who(51) == 0 && g_log.count_who(kBaseId, WM_LBUTTONUP) == 1 && g_log.count_who(kBaseId, WM_KEYUP) == 1,
               "held-install: releases reach Kiln and the game", label);
        g_log.clear();
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
        SendMessageW(hwnd, WM_KEYDOWN, 'Y', 0);
        SendMessageW(hwnd, WM_KEYUP, 'Y', 0);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, 0);
        checkf(g_log.count_who(51) == 4, "held-install: the next press is the mod's", label);
        modA.restore_if_top(hwnd, false);
    }

    // Held for the game or the mod, nothing of Kiln's: as without us.
    input::keys::test_reset();
    g_fk.clear();
    set_kiln_state(false, false);
    g_fk.set_down(VK_RBUTTON, true, true, false);
    check(modA.subclass(hwnd, false), "held-install: installed in play");
    g_log.clear();
    SendMessageW(hwnd, WM_RBUTTONUP, 0, 0);
    check(g_log.count_who(51, WM_RBUTTONUP) == 1, "held-install: a release in play reaches the mod");
    modA.restore_if_top(hwnd, false);
    DestroyWindow(hwnd);
    g_fk.clear();
    input::keys::test_reset();
    input::keys::test_set_backend(nullptr);
}

// ---- Test 8: procedures installed over one another again and again --------------------------------

// Stands for Kiln on top of a mod: it keeps what was below it and stops a loop after 64 levels, as Kiln does.
constexpr int kKilnId = 98;
static WNDPROC g_kiln_below = nullptr;
static LRESULT CALLBACK KilnWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    static int depth = 0;
    if (depth >= 64) return DefWindowProcW(hwnd, msg, wp, lp);
    g_log.events[g_log.count < 512 ? g_log.count++ : 511] = {kKilnId, msg, wp, lp, 0};
    ++depth;
    const LRESULT r = CallWindowProcW(g_kiln_below, hwnd, msg, wp, lp);
    --depth;
    return r;
}

static void test_wndproc_loops(LoadedMod& modA, LoadedMod& modB) {
    set_kiln_state(false, false);
    ModConfig cA{1, &g_log}, cB{2, &g_log};
    modA.config(&cA);
    modB.config(&cB);
    auto order_is = [](std::initializer_list<int> who) {
        if (g_log.count != static_cast<int>(who.size())) {
            std::printf("  %d calls instead of %zu\n", g_log.count, who.size());
            return false;
        }
        int i = 0;
        for (int w : who)
            if (g_log.events[i++].who != w) return false;
        return true;
    };
    auto send = [&](HWND hwnd) {
        g_log.clear();
        SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    };

    // A opens its panel, B opens its own over it, A closes (not on top: it leaves its procedure in) and opens again.
    {
        HWND hwnd = make_window_w();
        check(modA.subclass(hwnd, false) && modB.subclass(hwnd, false), "loop: A, then B");
        check(!modA.restore_if_top(hwnd, false), "loop: A is not on top and stays in");
        check(modA.subclass(hwnd, false), "loop: A opens again over B");
        send(hwnd);
        check(order_is({1, 2, kBaseId}), "loop: one wheel step is one for A, for B and for the game");
        set_kiln_state(true, true);
        send(hwnd);
        check(order_is({kBaseId}), "loop: Captured skips both");
        set_kiln_state(false, false);
        check(modA.restore_if_top(hwnd, false), "loop: A closes");
        send(hwnd);
        check(order_is({2, 1, kBaseId}), "loop: B is on top again, everyone gets it once");
        check(modB.subclass(hwnd, false) && modB.restore_if_top(hwnd, false), "loop: B closes too");
        send(hwnd);
        check(g_log.count_who(kBaseId) == 1, "loop: the game still gets it once");
        DestroyWindow(hwnd);
    }

    // Kiln came on top of A (A was there before Kiln), and A installs again on top of Kiln.
    {
        HWND hwnd = make_window_w();
        check(modA.subclass(hwnd, false), "kiln-between: A");
        g_kiln_below = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&KilnWndProc)));
        check(modA.subclass(hwnd, false), "kiln-between: A again, on top of Kiln");
        send(hwnd);
        check(order_is({1, kKilnId, kBaseId}), "kiln-between: A, Kiln and the game get it once");
        set_kiln_state(true, true);
        send(hwnd);
        check(order_is({kKilnId, kBaseId}), "kiln-between: Captured skips A, Kiln and the game get it");
        set_kiln_state(false, false);
        bool all = true;
        for (int i = 0; i < 300; ++i) all = all && modA.restore_if_top(hwnd, false) && modA.subclass(hwnd, false);
        check(all, "kiln-between: 300 times closed and opened");
        send(hwnd);
        check(order_is({1, kKilnId, kBaseId}), "kiln-between: still once each");
        set_kiln_state(true, true);
        send(hwnd);
        check(order_is({kKilnId, kBaseId}), "kiln-between: still filtered");
        set_kiln_state(false, false);
        DestroyWindow(hwnd);
    }

    // The game makes its window again and again (display mode, monitor): every one is filtered.
    for (int i = 0; i < 300; ++i) {
        HWND hwnd = make_window_w();
        modA.subclass(hwnd, false);
        DestroyWindow(hwnd);
    }
    HWND hwnd = make_window_w();
    check(modA.subclass(hwnd, false), "many-windows: the 301st window");
    set_kiln_state(true, true);
    send(hwnd);
    check(order_is({kBaseId}), "many-windows: it is filtered like the first");
    set_kiln_state(false, false);
    modA.restore_if_top(hwnd, false);
    DestroyWindow(hwnd);
}

// ---- Mods that ask whether they are still in the chain -------------------------------------------

static void test_wndproc_asking(LoadedMod& modA, LoadedMod& modB) {
    set_kiln_state(false, false);
    ModConfig cA{1, &g_log}, cB{2, &g_log};
    modA.config(&cA);
    modB.config(&cB);
    auto wheel_goes_to = [](HWND hwnd, std::initializer_list<int> who) {
        g_log.clear();
        SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
        bool same = g_log.count == static_cast<int>(who.size());
        int i = 0;
        for (int w : who) same = same && g_log.events[i++].who == w;
        if (!same) std::printf("  the wheel reached %d procedures, expected %zu\n", g_log.count, who.size());
        return same;
    };

    // A cannot leave from behind B and stays in. Its next join finds itself there and installs nothing.
    HWND hwnd = make_window_w();
    check(modA.chain_join(hwnd) == 1 && modB.chain_join(hwnd) == 1, "asking: A, then B");
    check(!modA.chain_leave(hwnd), "asking: A is behind B and stays in");
    check(modA.chain_join(hwnd) == 2, "asking: A finds itself still in");
    check(wheel_goes_to(hwnd, {2, 1, kBaseId}), "asking: B, A and the game get the wheel once");
    set_kiln_state(true, true);
    check(modA.chain_join(hwnd) == 2, "asking: the question gets through while Kiln has the input");
    check(wheel_goes_to(hwnd, {kBaseId}), "asking: Captured skips both");
    set_kiln_state(false, false);
    check(modB.chain_leave(hwnd) && modA.chain_leave(hwnd), "asking: both leave");
    check(wheel_goes_to(hwnd, {kBaseId}), "asking: only the game is left");

    // B, an older mod, puts back what it once found and drops A with that. A notices and joins anew.
    bool all = true;
    for (int i = 0; i < 300; ++i) {
        all = all && modB.subclass(hwnd, false) && modA.chain_join(hwnd) == 1;
        modB.force_restore(hwnd, false);
        all = all && modA.chain_join(hwnd) == 1 && modA.chain_join(hwnd) == 2 && modA.chain_leave(hwnd);
    }
    check(all, "asking: 300 times dropped and back in");
    check(modA.chain_join(hwnd) == 1 && wheel_goes_to(hwnd, {1, kBaseId}), "asking: A and the game get the wheel once");
    set_kiln_state(true, true);
    check(wheel_goes_to(hwnd, {kBaseId}), "asking: and A is still filtered");
    set_kiln_state(false, false);

    // Kiln on top of A.
    g_kiln_below = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&KilnWndProc)));
    check(!modA.chain_leave(hwnd) && modA.chain_join(hwnd) == 2, "asking: below Kiln A stays in and knows it");
    check(wheel_goes_to(hwnd, {kKilnId, 1, kBaseId}), "asking: Kiln, A and the game get the wheel once");
    DestroyWindow(hwnd);
}

// ---- Test 9: Exceptions, GetLastError, Unwatched mod (64+), Record notes -----------------------

static void test_safety_and_records(LoadedMod& modA, LoadedMod& modB, LoadedMod& modUnwatched) {
    HWND hwnd = make_window_w();
    const DWORD tid = GetCurrentThreadId();

    // 1. C++ exception thrown inside mod's WndProc is caught and forwarded to base!
    ModConfig cfg{31, &g_log};
    cfg.throw_wnd_msg = WM_USER + 42;
    modA.config(&cfg);
    check(modA.subclass(hwnd, false), "exc: subclass for exception test");
    set_kiln_state(false, false);
    g_log.clear();
    SendMessageW(hwnd, WM_USER + 42, 0, 0);
    check(g_log.count_who(31, WM_USER + 42, 0) == 1 && g_log.count_who(kBaseId, WM_USER + 42, 0) == 1,
          "exc: C++ exception in mod WndProc caught and forwarded to base");
    modA.restore_if_top(hwnd, false);

    // 2. C++ exception thrown inside mod's WH_GETMESSAGE hook is caught and CallNextHookEx reaches the hook below it!
    ModConfig cfgB{32, &g_log};
    modB.config(&cfgB);
    HHOOK hb = modB.install_hook(WH_GETMESSAGE, tid, false);
    cfg.throw_wnd_msg = 0;
    cfg.throw_hook_msg = WM_USER + 43;
    modA.config(&cfg);
    HHOOK h = modA.install_hook(WH_GETMESSAGE, tid, false);
    g_log.clear();
    PostMessageW(hwnd, WM_USER + 43, 0, 0);
    MSG m{};
    const BOOL got = PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE);
    check(got && m.message == WM_USER + 43 && g_log.count_who(31, WM_USER + 43, 1) == 1 &&
              g_log.count_who(32, WM_USER + 43, 1) == 1,
          "exc: C++ exception in mod WH_GETMESSAGE hook caught and CallNextHookEx reached lower hook");
    modA.unhook(h);
    modB.unhook(hb);

    // 3. GetLastError preservation on window & hook calls
    SetLastError(0);
    const LONG_PTR bad_set = modA.set_long_w(nullptr, GWLP_WNDPROC, 0);
    check(bad_set == 0 && GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
          "err: SetWindowLongPtrW(nullptr) preserves ERROR_INVALID_WINDOW_HANDLE");
    SetLastError(0);
    const LONG_PTR good_set = modA.set_long_w(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(modA.proc()));
    check(good_set != 0 && GetLastError() == 0, "err: SetWindowLongPtrW success keeps GetLastError == 0");
    SetLastError(0x54321u);
    check(modA.get_long_w(hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(modA.proc()) && GetLastError() == 0x54321u,
          "err: GetWindowLongPtrW preserves GetLastError");
    modA.set_long_w(hwnd, GWLP_WNDPROC, good_set);

    SetLastError(0);
    const HHOOK bad_hook = modA.set_hook_raw(WH_GETMESSAGE, nullptr, nullptr, tid, false);
    check(bad_hook == nullptr && GetLastError() != 0, "err: SetWindowsHookExW(nullptr) fails with Windows error");
    SetLastError(0);
    const BOOL bad_unhook = modA.unhook(reinterpret_cast<HHOOK>(uintptr_t(0xDEAD)));
    check(!bad_unhook && GetLastError() != 0, "err: UnhookWindowsHookEx(invalid) fails with Windows error");

    // 4. Unwatched mod (index 64) keeps real Windows SetWindowLongPtrW (not wrapped!)
    ModConfig cfgU{64, &g_log};
    modUnwatched.config(&cfgU);
    check(modUnwatched.subclass(hwnd, false), "unwatched: index 64 mod subclasses directly");
    check(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == modUnwatched.proc(),
          "unwatched: Windows holds index 64 mod's raw proc directly");
    set_kiln_state(true, true);
    g_log.clear();
    SendMessageW(hwnd, WM_KEYDOWN, 'N', 0);
    check(g_log.count_who(64, WM_KEYDOWN) == 1, "unwatched: index 64 mod is not filtered");
    modUnwatched.restore_if_top(hwnd, false);

    // 5. Record notes ("listens to the game window itself") still recorded!
    size_t listens_a = 0, listens_b = 0;
    for (const record::Note& note : record::snapshot().notes) {
        if (note.text == "listens to the game window itself") {
            listens_a += note.mod == "mod-a";
            listens_b += note.mod == "mod-b";
        }
    }
    check(listens_a == 1 && listens_b == 1, "record: 'listens to the game window itself' noted for watched mods");

    set_kiln_state(false, false);
    DestroyWindow(hwnd);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    KilnUiApi ui{};
    ui.header.size = sizeof ui;
    ui.header.version = KILN_UI_VERSION;
    ui.status = &fake_ui_status;
    ui.mod_keys_blocked = &fake_ui_mod_keys_blocked;
    input::use(&ui);

    imports::Watch watch{};
    watch.log = [](const std::string& line) { std::printf("log: %s\n", line.c_str()); };
    imports::install(watch);

    LoadedMod modA, modB, modAGen2, modUnwatched;
    check(modA.load(L"keys_mod_a.dll", "mod-a", 0, 1), "load mod A (index 0, gen 1)");
    check(modB.load(L"keys_mod_b.dll", "mod-b", 1, 1), "load mod B (index 1, gen 1)");
    check(modAGen2.load(L"keys_mod_c.dll", "mod-a", 0, 2), "load mod A gen 2 (index 0, gen 2)");
    check(modUnwatched.load(L"keys_mod_d.dll", "mod-unwatched", imports::kWatched, 1), "load unwatched mod (index 64)");
    if (failed) return 1;

    test_asked_keys(modA, modUnwatched);
    test_wndproc_table(modA);
    test_wndproc_chains(modA, modB, modAGen2);
    test_message_hooks(modA, modB);
    test_rare_questions(modA);
    test_text_field(modA, ui);
    test_without_ui(modA, ui);
    test_press_twins(modA);
    test_install_while_held(modA);
    test_wndproc_loops(modA, modB);
    test_wndproc_asking(modA, modB);
    test_safety_and_records(modA, modB, modUnwatched);

    std::printf("keys_test: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
