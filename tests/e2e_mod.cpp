// SPDX-License-Identifier: MIT
// The Greeneye mod of e2e_test.cpp, written as the real ones are: it finds its places by pattern, hooks a function, redirects
// a call, changes a byte of code by itself and asks for the bridge. Built three times: with E2E_CRASH it closes the game
// instead, with E2E_FAIL its start says no.
#include <greeneye/greeneye.h>

#include <cstdio>
#include <cstring>

#include "kiln_greeneye.h"

using StepFn = uint64_t (*)(uint64_t, const char*);
using LeafFn = uint32_t (*)(uint32_t);
static StepFn g_step = nullptr;
static LeafFn g_leaf = nullptr;

// Reads the text the game passes, as a mod does that looks at chat lines.
static uint64_t on_step(uint64_t a, const char* text) {
    greeneye::Lease lease;
    if (!lease) return g_step(a, text);
    char seen[16];
    greeneye::Host()->read(text, seen, sizeof seen);
    return g_step(a, text) + (seen[0] == 'e' ? 1000 : 0);
}
static uint32_t on_leaf(uint32_t a) {
    greeneye::Lease lease;
    return g_leaf(a) + (lease ? 100 : 0);
}

GREENEYE_MOD_START {
#ifdef E2E_CRASH
    TerminateProcess(GetCurrentProcess(), 77);
    return false;
#endif
#ifdef E2E_FAIL
    return false;
#endif
    if (!greeneye::HostHasHooks(host)) return false;
    greeneye::UseHost(host);
    uint8_t* step = host->find("53 56 57 48 81 EC 80 00 00 00 48 89 CB 48 89 D6 41 B8 2A 7B 11 00", nullptr);
    uint8_t* frame = host->find("B9 44 33 22 11 E8 ?? ?? ?? ??", nullptr);
    uint8_t* flag = host->find("B8 01 77 66 55 C3", nullptr);
    if (host->find("0F 0B 0F 0B 12 34 56 78 9A", nullptr) || !step || !frame || !flag) return false;
    g_step = reinterpret_cast<StepFn>(host->hook(step, reinterpret_cast<void*>(&on_step), 16, nullptr, 0));
    g_leaf = reinterpret_cast<LeafFn>(host->redirectCall(frame + 5, reinterpret_cast<void*>(&on_leaf)));
    if (!g_step || !g_leaf) return false;

    DWORD old = 0;
    if (!VirtualProtect(flag + 1, 1, PAGE_EXECUTE_READWRITE, &old)) return false;
    flag[1] = 2;
    VirtualProtect(flag + 1, 1, old, &old);

    HMODULE kiln = GetModuleHandleW(L"kiln-greeneye.dll");
    const auto bridge = reinterpret_cast<KilnGreeneyeBridgeFn>(
        kiln ? reinterpret_cast<void*>(GetProcAddress(kiln, KILN_GREENEYE_BRIDGE_EXPORT)) : nullptr);
    KilnGreeneyeBridge b{};
    b.size = sizeof b;
    if (bridge && bridge(host->token, &b) == KILN_OK) b.api->log(b.owner, KILN_LOG_INFO, KilnStr{"over the bridge", 15});
    char loader[128];
    snprintf(loader, sizeof loader, "e2e mod runs under %s", greeneye::LoaderName(host));
    host->log(loader);
    host->log("e2e mod is up");
    return true;
}
