// SPDX-License-Identifier: MIT
// Window procedures (SetWindowLongPtrA/W, GetWindowLongPtrA/W for GWLP_WNDPROC) and message hooks
// (SetWindowsHookExA/W for WH_GETMESSAGE, UnhookWindowsHookEx): stands between Windows and a mod so input meant for
// Kiln skips the mod and reaches the procedure below it (Kiln, the game, or another mod). Releases follow their press.
#pragma once

#include <windows.h>

#include <cstdint>

namespace kgreeneye::input::window {

LONG_PTR set_window_long_ptr(uint32_t caller_id, HWND hwnd, int index, LONG_PTR value, bool unicode) noexcept;
LONG_PTR get_window_long_ptr(uint32_t caller_id, HWND hwnd, int index, bool unicode) noexcept;

HHOOK set_windows_hook(int hook, HOOKPROC fn, HINSTANCE module, DWORD thread, bool unicode, HMODULE self) noexcept;
BOOL unhook_windows_hook(HHOOK hook) noexcept;

// For tests only: stand-in GetRawInputData (null = real user32) so WM_INPUT records can be driven without hardware.
using RawInputFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
void test_set_raw_input(RawInputFn fn) noexcept;

}  // namespace kgreeneye::input::window
