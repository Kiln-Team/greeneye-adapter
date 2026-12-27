// SPDX-License-Identifier: MIT
// Stand-in Greeneye mod DLL for tests/keys_test.cpp: calls user32 key, window-procedure and message-hook APIs through
// its own import table, just as the real mods do.
#include <windows.h>

#include <cstdint>
#include <stdexcept>

struct ModEvent {
    int who;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    int kind;  // 0 = wndproc, 1 = WH_GETMESSAGE, 2 = WH_CALLWNDPROC
};

struct ModLog {
    ModEvent events[512];
    int count;
    void add(int who, UINT msg, WPARAM wp, LPARAM lp, int kind) {
        if (count < 512) events[count++] = {who, msg, wp, lp, kind};
    }
};

struct ModConfig {
    int id = 0;
    ModLog* log = nullptr;
    bool swallow_wnd_input = false;  // like radiance menu.h: returns 0 for button-up / key / wheel
    bool rewrite_move = false;       // like deshrouded menu.h:381: rewrites WM_MOUSEMOVE lParam to (1, 2)
    UINT throw_wnd_msg = 0;          // throw a C++ exception on this message in WndProc
    UINT throw_hook_msg = 0;         // throw a C++ exception on this message in WH_GETMESSAGE
    bool hook_swallow = false;       // set msg->message = WM_NULL on input messages
    bool hook_on_noremove = false;   // like town-portals: act on PM_NOREMOVE too
};

static ModConfig g_cfg{};
static WNDPROC g_prev = nullptr;
static WNDPROC g_prev2 = nullptr;
static bool g_ansi = false;
static HHOOK g_hook = nullptr;

static bool is_swallowed_by_panel(UINT msg) {
    switch (msg) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        case WM_CHAR: case WM_SYSCHAR:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            return true;
        default:
            return false;
    }
}

static LRESULT CALLBACK ModWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_cfg.log) g_cfg.log->add(g_cfg.id, msg, wp, lp, 0);
    if (g_cfg.throw_wnd_msg && msg == g_cfg.throw_wnd_msg) throw std::runtime_error("wndproc boom");
    if (g_cfg.rewrite_move && msg == WM_MOUSEMOVE) lp = MAKELPARAM(1, 2);
    if (g_cfg.swallow_wnd_input && is_swallowed_by_panel(msg)) return 0;
    if (g_cfg.swallow_wnd_input && msg == WM_INPUT) return DefWindowProcW(hwnd, msg, wp, lp);
    if (g_prev) return g_ansi ? CallWindowProcA(g_prev, hwnd, msg, wp, lp) : CallWindowProcW(g_prev, hwnd, msg, wp, lp);
    return g_ansi ? DefWindowProcA(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK ModWndProc2(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_cfg.log) g_cfg.log->add(g_cfg.id * 100 + 2, msg, wp, lp, 0);
    if (g_prev2) return CallWindowProcW(g_prev2, hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK ModMsgHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && lp && (wp == PM_REMOVE || g_cfg.hook_on_noremove)) {
        auto* m = reinterpret_cast<MSG*>(lp);
        if (g_cfg.log) g_cfg.log->add(g_cfg.id, m->message, wp, m->lParam, 1);
        if (g_cfg.throw_hook_msg && m->message == g_cfg.throw_hook_msg) throw std::runtime_error("hook boom");
        if (g_cfg.hook_swallow && (is_swallowed_by_panel(m->message) || m->message == WM_MOUSEMOVE || m->message == WM_INPUT))
            m->message = WM_NULL;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static LRESULT CALLBACK ModCallHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && lp) {
        auto* cwp = reinterpret_cast<const CWPSTRUCT*>(lp);
        if (g_cfg.log) g_cfg.log->add(g_cfg.id, cwp->message, cwp->wParam, cwp->lParam, 2);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// How Greeneye's newer mods share the game's window (window_chain.h, Deshrouded 1.1.0 and Find 1.2.28): a mod that is
// behind another one stays in, and before it joins again it asks down the chain whether its procedure still gets messages.
static WNDPROC g_chain_next = nullptr;
static HWND g_chain_window = nullptr;
constexpr LRESULT kChainHere = 0x47524e45;

static UINT chain_question() {
    static const UINT m = RegisterWindowMessageW(L"keys_test.chain");
    return m;
}

static LRESULT CALLBACK ChainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == chain_question() && wp == reinterpret_cast<WPARAM>(&g_chain_next)) return kChainHere;
    if (g_cfg.log) g_cfg.log->add(g_cfg.id, msg, wp, lp, 0);
    return CallWindowProcW(g_chain_next, hwnd, msg, wp, lp);
}

static WNDPROC chain_front(HWND h) { return reinterpret_cast<WNDPROC>(GetWindowLongPtrW(h, GWLP_WNDPROC)); }

extern "C" {

__declspec(dllexport) void mod_config(const ModConfig* cfg) { g_cfg = cfg ? *cfg : ModConfig{}; }
__declspec(dllexport) WNDPROC mod_proc() { return &ModWndProc; }
__declspec(dllexport) WNDPROC mod_proc2() { return &ModWndProc2; }
__declspec(dllexport) WNDPROC mod_prev() { return g_prev; }
__declspec(dllexport) void mod_set_prev(WNDPROC p) { g_prev = p; }
__declspec(dllexport) void mod_set_prev2(WNDPROC p) { g_prev2 = p; }
__declspec(dllexport) HOOKPROC mod_msg_hook_proc() { return &ModMsgHook; }
__declspec(dllexport) HOOKPROC mod_call_hook_proc() { return &ModCallHook; }

__declspec(dllexport) SHORT mod_async_key(int vk) { return GetAsyncKeyState(vk); }
__declspec(dllexport) SHORT mod_key_state(int vk) { return GetKeyState(vk); }
__declspec(dllexport) BOOL mod_keyboard_state(PBYTE out) { return GetKeyboardState(out); }

__declspec(dllexport) LONG_PTR mod_set_long_w(HWND h, int idx, LONG_PTR v) { return SetWindowLongPtrW(h, idx, v); }
__declspec(dllexport) LONG_PTR mod_set_long_a(HWND h, int idx, LONG_PTR v) { return SetWindowLongPtrA(h, idx, v); }
__declspec(dllexport) LONG_PTR mod_get_long_w(HWND h, int idx) { return GetWindowLongPtrW(h, idx); }
__declspec(dllexport) LONG_PTR mod_get_long_a(HWND h, int idx) { return GetWindowLongPtrA(h, idx); }

__declspec(dllexport) bool mod_subclass(HWND h, bool ansi) {
    g_ansi = ansi;
    const auto cur = reinterpret_cast<WNDPROC>(ansi ? GetWindowLongPtrA(h, GWLP_WNDPROC) : GetWindowLongPtrW(h, GWLP_WNDPROC));
    if (!cur) return false;
    if (cur != &ModWndProc) {
        g_prev = cur;
        SetLastError(0);
        const LONG_PTR r = ansi ? SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ModWndProc))
                                : SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ModWndProc));
        if (!r && GetLastError()) return false;
    }
    return true;
}

__declspec(dllexport) bool mod_restore_if_top(HWND h, bool ansi) {
    const auto cur = reinterpret_cast<WNDPROC>(ansi ? GetWindowLongPtrA(h, GWLP_WNDPROC) : GetWindowLongPtrW(h, GWLP_WNDPROC));
    if (cur != &ModWndProc) return false;
    if (ansi) SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prev));
    else SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prev));
    return true;
}

// 1: installed, 2: it was still in, 0: failed.
__declspec(dllexport) int mod_chain_join(HWND h) {
    const WNDPROC front = chain_front(h);
    if (g_chain_window == h) {
        DWORD_PTR answer = 0;
        if (front == &ChainProc) return 2;
        if (!SendMessageTimeoutW(h, chain_question(), reinterpret_cast<WPARAM>(&g_chain_next), 0, SMTO_ABORTIFHUNG, 30, &answer)) return 0;
        if (answer == static_cast<DWORD_PTR>(kChainHere)) return 2;
    }
    g_chain_next = front;
    SetLastError(0);
    if (!SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ChainProc)) && GetLastError()) return 0;
    g_chain_window = h;
    return 1;
}

__declspec(dllexport) bool mod_chain_leave(HWND h) {
    if (chain_front(h) != &ChainProc) return false;
    SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_chain_next));
    g_chain_window = nullptr;
    return true;
}

__declspec(dllexport) void mod_force_restore(HWND h, bool ansi) {
    if (ansi) SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prev));
    else SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prev));
}

__declspec(dllexport) HHOOK mod_install_hook(int kind, DWORD thread, bool ansi) {
    HOOKPROC fn = kind == WH_GETMESSAGE ? &ModMsgHook : &ModCallHook;
    g_hook = ansi ? SetWindowsHookExA(kind, fn, nullptr, thread) : SetWindowsHookExW(kind, fn, nullptr, thread);
    return g_hook;
}

__declspec(dllexport) HHOOK mod_set_hook_raw(int kind, HOOKPROC fn, HINSTANCE inst, DWORD thread, bool ansi) {
    return ansi ? SetWindowsHookExA(kind, fn, inst, thread) : SetWindowsHookExW(kind, fn, inst, thread);
}

__declspec(dllexport) BOOL mod_unhook(HHOOK h) { return UnhookWindowsHookEx(h ? h : g_hook); }

}  // extern "C"
