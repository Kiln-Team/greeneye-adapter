// SPDX-License-Identifier: MIT
// Stand-in winmm DLL for tests/pad.sh: exports joyGetPosEx, another named export, and an ordinal export so the
// GetProcAddress wrapper in src/imports/bind.cpp can be tested end-to-end.
#include <windows.h>
#include <mmsystem.h>

#include <cstdint>

namespace {
struct JoySlot {
    MMRESULT result = JOYERR_UNPLUGGED;
    JOYINFOEX info{};
};
SRWLOCK g_lock = SRWLOCK_INIT;
JoySlot g_joys[16]{};
}  // namespace

extern "C" MMRESULT WINAPI pad_joyGetPosEx(UINT uJoyID, JOYINFOEX* pji) {
    if (!pji || pji->dwSize < sizeof(JOYINFOEX)) return JOYERR_PARMS;
    if (uJoyID >= 16) return JOYERR_UNPLUGGED;
    AcquireSRWLockShared(&g_lock);
    const JoySlot s = g_joys[uJoyID];
    ReleaseSRWLockShared(&g_lock);
    if (s.result != JOYERR_NOERROR) return s.result;
    const DWORD size = pji->dwSize, flags = pji->dwFlags;
    *pji = s.info;
    pji->dwSize = size;
    pji->dwFlags = flags;
    return JOYERR_NOERROR;
}

extern "C" int WINAPI OtherProc(int x) { return x * 11 + 3; }
extern "C" int WINAPI OrdinalProc(int x) { return x * 13 + 7; }

extern "C" void PadJoySetState(UINT id, MMRESULT r, DWORD x, DWORD y, DWORD z, DWORD rpos, DWORD u, DWORD v,
                               DWORD buttons, DWORD btn_num, DWORD pov) {
    if (id >= 16) return;
    AcquireSRWLockExclusive(&g_lock);
    g_joys[id].result = r;
    g_joys[id].info = {};
    g_joys[id].info.dwSize = sizeof(JOYINFOEX);
    g_joys[id].info.dwXpos = x;
    g_joys[id].info.dwYpos = y;
    g_joys[id].info.dwZpos = z;
    g_joys[id].info.dwRpos = rpos;
    g_joys[id].info.dwUpos = u;
    g_joys[id].info.dwVpos = v;
    g_joys[id].info.dwButtons = buttons;
    g_joys[id].info.dwButtonNumber = btn_num;
    g_joys[id].info.dwPOV = pov;
    ReleaseSRWLockExclusive(&g_lock);
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
