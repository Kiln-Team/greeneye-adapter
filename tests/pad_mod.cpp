// SPDX-License-Identifier: MIT
// Stand-in Greeneye mod for tests/pad.sh: hooks XInputGetState and ordinal 100 (XInputGetStateEx) through host->hook
// exactly as ref/*/src/input_binds.h InstallPadFilter does, reads via PadReadFn() = hook.next, filters buttons with
// PadHide latching or full-panel hiding, and resolves winmm!joyGetPosEx via its own GetProcAddress import.
#include <windows.h>
#include <mmsystem.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include <greeneye/greeneye.h>

#ifndef PAD_MOD_TAG
#define PAD_MOD_TAG 1
#endif
#ifndef PAD_MOD_FILTER
#define PAD_MOD_FILTER 0x1000
#endif
#ifndef PAD_MOD_DECLINE
#define PAD_MOD_DECLINE 0
#endif
#ifndef PAD_MOD_DROP
#define PAD_MOD_DROP 0
#endif

struct PadGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct PadXState {
    DWORD dwPacketNumber;
    PadGamepad Gamepad;
};
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, PadXState*);
using XInputGetCapsFn = DWORD(WINAPI*)(DWORD, DWORD, void*);
using XInputSetStateFn = DWORD(WINAPI*)(DWORD, void*);

struct PadModObs {
    uint32_t tag;
    uint32_t detour_calls;
    uint32_t detour_ex_calls;
    uint16_t last_seen_buttons;
    uint8_t last_seen_lt;
    uint8_t last_seen_rt;
    DWORD last_seen_packet;
    uint32_t b_edges;  // rising edges of B (0x2000) seen inside detour (as map_key_panel.cpp)
    bool hooked;
    bool hooked_ex;
};

namespace {
const GreeneyeHost* g_host = nullptr;
XInputGetStateFn g_next = nullptr;
XInputGetStateFn g_nextEx = nullptr;
std::atomic<uint16_t> g_filterMask{static_cast<uint16_t>(PAD_MOD_FILTER)};
std::atomic<bool> g_panelOpen{false};
std::atomic<bool> g_hookCaps{false};
XInputGetCapsFn g_nextCaps = nullptr;
std::atomic<uint32_t> g_capsDetourCalls{0};

std::atomic<uint32_t> g_detourCalls{0};
std::atomic<uint32_t> g_detourExCalls{0};
std::atomic<uint16_t> g_lastSeenButtons{0};
std::atomic<uint8_t> g_lastSeenLT{0};
std::atomic<uint8_t> g_lastSeenRT{0};
std::atomic<DWORD> g_lastSeenPacket{0};
std::atomic<uint32_t> g_bEdges{0};
bool g_bWasDown[4]{};
uint16_t g_latched[4]{};

bool StartsWithHookJump(const uint8_t* code) {
    return code[0] == 0xE9 || (code[0] == 0xFF && code[1] == 0x25) ||
           (code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0);
}

DWORD PadFiltered(XInputGetStateFn next, DWORD user, PadXState* st, bool is_ex) {
    const bool active = !g_host || g_host->enter(g_host->token);
    const DWORD r = next(user, st);
    if (active && r == ERROR_SUCCESS && st && user < 4) {
        (is_ex ? g_detourExCalls : g_detourCalls).fetch_add(1, std::memory_order_relaxed);
        g_lastSeenButtons.store(st->Gamepad.wButtons, std::memory_order_relaxed);
        g_lastSeenLT.store(st->Gamepad.bLeftTrigger, std::memory_order_relaxed);
        g_lastSeenRT.store(st->Gamepad.bRightTrigger, std::memory_order_relaxed);
        g_lastSeenPacket.store(st->dwPacketNumber, std::memory_order_relaxed);

        const bool bDown = (st->Gamepad.wButtons & 0x2000u) != 0;
        if (bDown && !g_bWasDown[user]) g_bEdges.fetch_add(1, std::memory_order_relaxed);
        g_bWasDown[user] = bDown;

        if (g_panelOpen.load(std::memory_order_relaxed)) {
            g_latched[user] = st->Gamepad.wButtons;
            std::memset(&st->Gamepad, 0, sizeof(st->Gamepad));
        } else {
            const uint16_t hideNow = g_filterMask.load(std::memory_order_relaxed);
            g_latched[user] = static_cast<uint16_t>((g_latched[user] | hideNow) & st->Gamepad.wButtons);
            st->Gamepad.wButtons &= static_cast<WORD>(~g_latched[user]);
        }
    }
    if (g_host) g_host->leave();
    return r;
}

DWORD WINAPI PadGetStateHook(DWORD user, PadXState* st) { return PadFiltered(g_next, user, st, false); }
DWORD WINAPI PadGetStateExHook(DWORD user, PadXState* st) { return PadFiltered(g_nextEx, user, st, true); }

DWORD WINAPI PadGetCapsHook(DWORD user, DWORD flags, void* caps) {
    g_capsDetourCalls.fetch_add(1, std::memory_order_relaxed);
    return g_nextCaps(user, flags, caps);
}

bool HotPrepare() { return true; }
bool HotReady() { return true; }
void HotResume() {}
const GreeneyeHot kHot{sizeof(GreeneyeHot), &HotPrepare, &HotReady, &HotResume};
}  // namespace

GREENEYE_MOD_START {
    g_host = host;
    greeneye::UseHost(host);
#if PAD_MOD_DROP
    return true;
#else
    HMODULE module = LoadLibraryW(L"xinput1_4.dll");
    if (!module) return false;
    auto starts = [&](uint8_t* fn, const uint8_t* bytes, size_t n) {
        uint8_t have[32]{};
        host->read(fn, have, n);
        return std::memcmp(have, bytes, n) == 0 || StartsWithHookJump(have);
    };
    static const uint8_t kPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30};
    static const uint8_t kPrologueEx[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};
    auto* fn = reinterpret_cast<uint8_t*>(GetProcAddress(module, "XInputGetState"));
    auto* fnEx = reinterpret_cast<uint8_t*>(GetProcAddress(module, MAKEINTRESOURCEA(100)));
    if (!fn || !starts(fn, kPrologue, sizeof(kPrologue))) return false;
    g_next = reinterpret_cast<XInputGetStateFn>(host->hook(fn, reinterpret_cast<void*>(&PadGetStateHook), sizeof(kPrologue), nullptr, 0));
    if (!g_next) return false;
    if (fnEx && starts(fnEx, kPrologueEx, sizeof(kPrologueEx)))
        g_nextEx = reinterpret_cast<XInputGetStateFn>(
            host->hook(fnEx, reinterpret_cast<void*>(&PadGetStateExHook), sizeof(kPrologueEx), nullptr, 0));
    if (g_hookCaps.load()) {
        auto* fnCaps = reinterpret_cast<uint8_t*>(GetProcAddress(module, "XInputGetCapabilities"));
        if (fnCaps)
            g_nextCaps = reinterpret_cast<XInputGetCapsFn>(
                host->hook(fnCaps, reinterpret_cast<void*>(&PadGetCapsHook), 13, nullptr, 0));
    }
#if PAD_MOD_DECLINE
    return false;
#else
    return true;
#endif
#endif
}

GREENEYE_MOD_HOT { return &kHot; }

extern "C" __declspec(dllexport) void PadModSetFilter(uint16_t mask, bool panel_open) {
    g_filterMask.store(mask, std::memory_order_relaxed);
    g_panelOpen.store(panel_open, std::memory_order_relaxed);
}

extern "C" __declspec(dllexport) void PadModResetObs() {
    g_detourCalls.store(0);
    g_detourExCalls.store(0);
    g_lastSeenButtons.store(0);
    g_lastSeenLT.store(0);
    g_lastSeenRT.store(0);
    g_lastSeenPacket.store(0);
    g_bEdges.store(0);
    std::memset(g_bWasDown, 0, sizeof(g_bWasDown));
    std::memset(g_latched, 0, sizeof(g_latched));
}

extern "C" __declspec(dllexport) void PadModGetObs(PadModObs* out) {
    out->tag = PAD_MOD_TAG;
    out->detour_calls = g_detourCalls.load();
    out->detour_ex_calls = g_detourExCalls.load();
    out->last_seen_buttons = g_lastSeenButtons.load();
    out->last_seen_lt = g_lastSeenLT.load();
    out->last_seen_rt = g_lastSeenRT.load();
    out->last_seen_packet = g_lastSeenPacket.load();
    out->b_edges = g_bEdges.load();
    out->hooked = g_next != nullptr;
    out->hooked_ex = g_nextEx != nullptr;
}

extern "C" __declspec(dllexport) DWORD PadModRead(DWORD user, PadXState* st) {
    return g_next ? g_next(user, st) : ERROR_DEVICE_NOT_CONNECTED;
}

extern "C" __declspec(dllexport) DWORD PadModReadEx(DWORD user, PadXState* st) {
    return g_nextEx ? g_nextEx(user, st) : ERROR_DEVICE_NOT_CONNECTED;
}

extern "C" __declspec(dllexport) void* PadModGetOrigPtr() { return reinterpret_cast<void*>(g_next); }

// Calls GetProcAddress through this DLL's own IAT (which src/imports/bind.cpp rebinds).
extern "C" __declspec(dllexport) MMRESULT PadModCallJoy(HMODULE winmm, UINT id, JOYINFOEX* ji, void** out_joy,
                                                        void** out_ord, void** out_other, void** out_missing,
                                                        DWORD* out_missing_err, DWORD* out_joy_err) {
    SetLastError(0x1234);
    FARPROC p_joy = GetProcAddress(winmm, "joyGetPosEx");
    if (out_joy_err) *out_joy_err = GetLastError();
    FARPROC p_ord = GetProcAddress(winmm, MAKEINTRESOURCEA(100));
    FARPROC p_other = GetProcAddress(winmm, "OtherProc");
    SetLastError(0);
    FARPROC p_missing = GetProcAddress(winmm, "NoSuchExportHere");
    if (out_missing_err) *out_missing_err = GetLastError();
    if (out_joy) *out_joy = reinterpret_cast<void*>(p_joy);
    if (out_ord) *out_ord = reinterpret_cast<void*>(p_ord);
    if (out_other) *out_other = reinterpret_cast<void*>(p_other);
    if (out_missing) *out_missing = reinterpret_cast<void*>(p_missing);
    if (!p_joy || !ji) return JOYERR_UNPLUGGED;
    auto fn = reinterpret_cast<MMRESULT(WINAPI*)(UINT, JOYINFOEX*)>(p_joy);
    return fn(id, ji);
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
