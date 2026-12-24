// SPDX-License-Identifier: MIT
// The few Windows calls src/imports/bind.cpp uses, for its host test: memory is plain memory, and every call that matters
// is counted in `fake`. __try does not catch anything here.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#define WINAPI
#define NTAPI
#define __try try
#define __except(x) catch (...)
#define EXCEPTION_EXECUTE_HANDLER 1

using BOOL = int;
using BOOLEAN = unsigned char;
using DWORD = uint32_t;
using PDWORD = DWORD*;
using SIZE_T = size_t;
using LONG_PTR = intptr_t;
using HANDLE = void*;
using LPVOID = void*;
using LPCVOID = const void*;
using LPCSTR = const char*;
using LPCWSTR = const wchar_t*;
struct HINSTANCE__;
using HMODULE = HINSTANCE__*;
using HINSTANCE = HMODULE;
using HHOOK = void*;
using HWND = void*;
using HOOKPROC = void (*)();
using FARPROC = void (*)();

constexpr DWORD PAGE_READONLY = 0x02, PAGE_READWRITE = 0x04, PAGE_EXECUTE_READ = 0x20, PAGE_EXECUTE_READWRITE = 0x40;
constexpr DWORD GET_MODULE_HANDLE_EX_FLAG_PIN = 0x1, GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT = 0x2,
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS = 0x4;
constexpr int GWLP_WNDPROC = -4;

struct MEMORY_BASIC_INFORMATION {
    void* BaseAddress;
    size_t RegionSize;
    DWORD State, Protect;
};

struct Fake {
    DWORD error = 0;
    int stopped = 0, protects = 0, flushes = 0, writes = 0, hooks = 0, longs = 0, module_calls = 0;
    DWORD last_protect = 0;
    DWORD last_flags = 0;
    const void* last_name = nullptr;
};
inline Fake fake;
inline HINSTANCE__* const kAdapterModule = reinterpret_cast<HMODULE>(uintptr_t(0xADA0000));
inline HINSTANCE__* const kOtherModule = reinterpret_cast<HMODULE>(uintptr_t(0x0700000));

inline DWORD GetLastError() { return fake.error; }
inline void SetLastError(DWORD e) { fake.error = e; }
inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(intptr_t(-1)); }
inline DWORD GetCurrentProcessId() { return 42; }
inline DWORD GetProcessId(HANDLE h) { return h == GetCurrentProcess() ? 42 : 43; }
inline BOOL VirtualProtectEx(HANDLE, LPVOID, SIZE_T, DWORD how, PDWORD old) {
    ++fake.protects;
    fake.last_protect = how;
    if (old) *old = PAGE_EXECUTE_READ;
    return 1;
}
inline BOOL VirtualProtect(LPVOID at, SIZE_T n, DWORD how, PDWORD old) {
    return VirtualProtectEx(GetCurrentProcess(), at, n, how, old);
}
inline BOOL WriteProcessMemory(HANDLE, LPVOID at, LPCVOID from, SIZE_T n, SIZE_T* written) {
    ++fake.writes;
    std::memcpy(at, from, n);
    if (written) *written = n;
    return 1;
}
inline BOOL ReadProcessMemory(HANDLE, LPCVOID at, LPVOID out, SIZE_T n, SIZE_T* got) {
    if (!at) return 0;
    std::memcpy(out, at, n);
    if (got) *got = n;
    return 1;
}
inline BOOL FlushInstructionCache(HANDLE, LPCVOID, SIZE_T) {
    ++fake.flushes;
    return 1;
}
inline DWORD SuspendThread(HANDLE h) { return h ? static_cast<DWORD>(fake.stopped++) : static_cast<DWORD>(-1); }
inline DWORD ResumeThread(HANDLE h) { return h ? static_cast<DWORD>(fake.stopped--) : static_cast<DWORD>(-1); }
inline HHOOK SetWindowsHookExA(int, HOOKPROC, HINSTANCE, DWORD) { return ++fake.hooks, &fake; }
inline HHOOK SetWindowsHookExW(int, HOOKPROC, HINSTANCE, DWORD) { return ++fake.hooks, &fake; }
inline LONG_PTR SetWindowLongPtrA(HWND, int, LONG_PTR) { return ++fake.longs, 7; }
inline LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR) { return ++fake.longs, 7; }
inline HMODULE GetModuleHandleA(LPCSTR name) { return ++fake.module_calls, fake.last_name = name, kOtherModule; }
inline HMODULE GetModuleHandleW(LPCWSTR name) { return ++fake.module_calls, fake.last_name = name, name ? kOtherModule : nullptr; }
// From an address: the adapter's module; by name: another.
inline BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out) {
    ++fake.module_calls;
    fake.last_flags = flags;
    *out = flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS ? kAdapterModule : kOtherModule;
    fake.last_name = name;
    return 1;
}
inline BOOL GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out) {
    return GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(name), out);
}
inline FARPROC GetProcAddress(HMODULE, LPCSTR) { return nullptr; }
inline size_t VirtualQuery(LPCVOID, MEMORY_BASIC_INFORMATION* info, size_t n) {
    *info = {};
    info->Protect = PAGE_READONLY;
    return n;
}
inline void* InterlockedExchangePointer(void** slot, void* value) {
    void* old = *slot;
    *slot = value;
    return old;
}
