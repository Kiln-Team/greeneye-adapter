// SPDX-License-Identifier: MIT
// The stand-in mod of record_win_test.cpp: it does to the game what mods do, through its own import table.
#include <windows.h>

#include <cstddef>
#include <cstdint>

// Writes a byte of code with `thread` stopped, as The Worst Map Mod does with all of them.
extern "C" __declspec(dllexport) bool mod_stopped(HANDLE thread, uint8_t* at) {
    if (SuspendThread(thread) == static_cast<DWORD>(-1)) return false;
    CONTEXT context{};
    context.ContextFlags = CONTEXT_CONTROL;
    GetThreadContext(thread, &context);  // waits until it has stopped
    DWORD old = 0;
    const bool open = VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old);
    if (open) {
        *static_cast<volatile uint8_t*>(at) = static_cast<uint8_t>(~*at);
        FlushInstructionCache(GetCurrentProcess(), at, 1);
        VirtualProtect(at, 1, old, &old);
    }
    ResumeThread(thread);
    return open;
}

// Writes a byte of `inside` with the protection changed around it, one of `whole` through WriteProcessMemory, takes over
// the window procedure (of no window), looks a pattern up, reads the call at `call_site` and asks for the bridge's module.
extern "C" __declspec(dllexport) HMODULE mod_run(uint8_t* inside, uint8_t* whole, const void* call_site,
                                                 uint8_t* (*find)(const char*, void*),
                                                 void (*read)(const void*, void*, size_t)) {
    DWORD old = 0;
    if (!VirtualProtect(inside, 1, PAGE_EXECUTE_READWRITE, &old)) return nullptr;
    *static_cast<volatile uint8_t*>(inside) = static_cast<uint8_t>(~*inside);
    VirtualProtect(inside, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), inside, 1);
    const uint8_t other = static_cast<uint8_t>(~*whole);
    if (!WriteProcessMemory(GetCurrentProcess(), whole, &other, 1, nullptr)) return nullptr;
    SetWindowLongPtrW(nullptr, GWLP_WNDPROC, 0);
    find("48 89 5C 24", nullptr);
    uint8_t call[5] = {};
    read(call_site, call, sizeof call);
    return GetModuleHandleW(L"kiln-greeneye.dll");
}
