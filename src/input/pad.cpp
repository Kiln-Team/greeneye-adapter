// SPDX-License-Identifier: MIT
// Controllers (DESIGN-3.md, LANE-3C-PAD):
// - When a mod hooks XInputGetState or ordinal 100 (XInputGetStateEx) in any loaded XInput DLL on the client with
//   kiln.ui active, hot.cpp places AdapterDetour<I> in the hook chain and hands AdapterOriginal<I> to the mod.
// - While input::captured() is true, AdapterDetour<I> skips the mod's detour and forwards straight to what lies behind
//   this mod (so Kiln on top still reads the real pad), while AdapterOriginal<I> (the mod's own reads) returns a
//   connected pad as idle (buttons, triggers and sticks 0, dwPacketNumber and return code kept).
// - Buttons and triggers held during capture are tracked per pad (0..3) and stay hidden from both the mod's own reads
//   and its detour's view until released, while AdapterDetour<I> restores those tail bits before returning up to Kiln
//   so Kiln's own CaptureTail decides what reaches the game.
// - winmm!joyGetPosEx (resolved via GetProcAddress by the map mod for non-XInput pads) returns every axis at rest and no
//   buttons while captured, and hides held buttons after capture ends until released.
#include "pad.h"

#include <windows.h>
#include <mmsystem.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <utility>

#include "state.h"

namespace kgreeneye::input {
namespace {

// Exact ABI layout of XINPUT_GAMEPAD / XINPUT_STATE (12 and 16 bytes; ordinal 100 uses the same layout with Guide in
// bit 0x0400 of wButtons).
struct XInputGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct XInputState {
    DWORD dwPacketNumber;
    XInputGamepad Gamepad;
};
static_assert(sizeof(XInputGamepad) == 12 && sizeof(XInputState) == 16);

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XInputState*);
using JoyGetPosExFn = MMRESULT(WINAPI*)(UINT, JOYINFOEX*);

constexpr uint8_t kTriggerThreshold = 30;  // XINPUT_GAMEPAD_TRIGGER_THRESHOLD
constexpr uint32_t kBitLT = 1u << 16;
constexpr uint32_t kBitRT = 1u << 17;
constexpr uint32_t kGuide = 0x0400;  // the Guide button: only ordinal 100 tells of it
constexpr size_t kMaxFrames = 64;
constexpr const wchar_t* kXinputDlls[] = {
    L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll", L"xinputuap.dll",
};

struct PadSlot {
    std::atomic<bool> used{false};
    std::atomic<XInputGetStateFn> mod_detour{nullptr};
    std::atomic<XInputGetStateFn> real_next{nullptr};
    std::atomic<uint32_t> blind{0};  // buttons this export never tells of: its reads say nothing about them
};

std::array<PadSlot, kPadSlots> g_slots;
std::atomic<uint32_t> g_tail[4]{};  // buttons + triggers held during capture, per XInput user 0..3

// Active AdapterDetour calls on this thread, so AdapterOriginal can tell a mod detour's own next(user, st) call apart
// from a mod's independent ReadPad() call (different st or empty stack) and save hidden tail bits to restore on return.
struct DetourFrame {
    size_t slot = 0;
    DWORD user = 0;
    XInputState* st = nullptr;
    uint32_t tail_hidden = 0;
    WORD saved_buttons = 0;
    BYTE saved_lt = 0;
    BYTE saved_rt = 0;
    bool saved_all = false;
    XInputGamepad saved_gamepad{};
};
thread_local DetourFrame t_frames[kMaxFrames];
thread_local size_t t_depth = 0;

uint32_t held_of(const XInputGamepad& g) {
    return static_cast<uint32_t>(g.wButtons) |
           (g.bLeftTrigger >= kTriggerThreshold ? kBitLT : 0u) |
           (g.bRightTrigger >= kTriggerThreshold ? kBitRT : 0u);
}

uint32_t update_tail(DWORD user, bool cap, uint32_t held_now, uint32_t blind) {
    if (user >= 4) return 0;
    if (cap) {
        const uint32_t kept = blind ? g_tail[user].load(std::memory_order_relaxed) & blind : 0;
        g_tail[user].store(held_now | kept, std::memory_order_relaxed);
        return held_now;
    }
    const uint32_t cur = g_tail[user].load(std::memory_order_relaxed);
    if (!cur) return 0;
    return g_tail[user].fetch_and(held_now | blind, std::memory_order_relaxed) & held_now;
}

void clear_tail(DWORD user) {
    if (user < 4 && g_tail[user].load(std::memory_order_relaxed))
        g_tail[user].store(0, std::memory_order_relaxed);
}

void hide_tail(uint32_t mask, XInputGamepad& g) {
    g.wButtons = static_cast<WORD>(g.wButtons & ~(mask & 0xFFFFu));
    if (mask & kBitLT) g.bLeftTrigger = 0;
    if (mask & kBitRT) g.bRightTrigger = 0;
}

DWORD detour_call(size_t index, DWORD user, XInputState* st) {
    const XInputGetStateFn next = g_slots[index].real_next.load(std::memory_order_acquire);
    const XInputGetStateFn fn = g_slots[index].mod_detour.load(std::memory_order_acquire);
    const uint32_t blind = g_slots[index].blind.load(std::memory_order_relaxed);
    const bool cap = captured();
    if (cap || !fn) {
        if (!next) return ERROR_DEVICE_NOT_CONNECTED;
        const DWORD r = next(user, st);
        if (r == ERROR_SUCCESS && st) {
            if (cap) update_tail(user, true, held_of(st->Gamepad), blind);
        } else {
            clear_tail(user);
        }
        return r;
    }
    DetourFrame* frame = nullptr;
    if (t_depth < kMaxFrames) {
        frame = &t_frames[t_depth++];
        *frame = DetourFrame{};
        frame->slot = index;
        frame->user = user;
        frame->st = st;
    }
    const DWORD r = fn(user, st);
    if (frame) {
        if (r == ERROR_SUCCESS && st) {
            if (frame->saved_all) {
                st->Gamepad = frame->saved_gamepad;
            } else if (frame->tail_hidden) {
                st->Gamepad.wButtons |= frame->saved_buttons;
                if (frame->tail_hidden & kBitLT) st->Gamepad.bLeftTrigger = frame->saved_lt;
                if (frame->tail_hidden & kBitRT) st->Gamepad.bRightTrigger = frame->saved_rt;
            }
        }
        --t_depth;
    }
    return r;
}

DWORD original_call(size_t index, DWORD user, XInputState* st) {
    const XInputGetStateFn next = g_slots[index].real_next.load(std::memory_order_acquire);
    if (!next) return ERROR_DEVICE_NOT_CONNECTED;
    const DWORD r = next(user, st);
    const DWORD err = GetLastError();
    if (r != ERROR_SUCCESS || !st) {
        clear_tail(user);
        SetLastError(err);
        return r;
    }
    const bool cap = captured();
    const uint32_t blind = g_slots[index].blind.load(std::memory_order_relaxed);
    DetourFrame* frame = (t_depth > 0 && t_frames[t_depth - 1].slot == index &&
                          t_frames[t_depth - 1].user == user && t_frames[t_depth - 1].st == st)
                             ? &t_frames[t_depth - 1]
                             : nullptr;
    if (cap) {
        update_tail(user, true, held_of(st->Gamepad), blind);
        if (frame) {
            frame->saved_all = true;
            frame->tail_hidden = 0;
            frame->saved_gamepad = st->Gamepad;
        }
        std::memset(&st->Gamepad, 0, sizeof(st->Gamepad));
    } else {
        const uint32_t mask = update_tail(user, false, held_of(st->Gamepad), blind);
        if (mask) {
            if (frame) {
                frame->saved_all = false;
                frame->tail_hidden = mask;
                frame->saved_buttons = static_cast<WORD>(st->Gamepad.wButtons & (mask & 0xFFFFu));
                frame->saved_lt = (mask & kBitLT) ? st->Gamepad.bLeftTrigger : 0;
                frame->saved_rt = (mask & kBitRT) ? st->Gamepad.bRightTrigger : 0;
            }
            hide_tail(mask, st->Gamepad);
        } else if (frame) {
            frame->saved_all = false;
            frame->tail_hidden = 0;
        }
    }
    SetLastError(err);
    return r;
}

template <size_t I>
DWORD WINAPI AdapterDetour(DWORD user, XInputState* st) {
    return detour_call(I, user, st);
}

template <size_t I>
DWORD WINAPI AdapterOriginal(DWORD user, XInputState* st) {
    return original_call(I, user, st);
}

template <size_t... I>
constexpr std::array<XInputGetStateFn, sizeof...(I)> make_detours(std::index_sequence<I...>) {
    return {&AdapterDetour<I>...};
}
template <size_t... I>
constexpr std::array<XInputGetStateFn, sizeof...(I)> make_originals(std::index_sequence<I...>) {
    return {&AdapterOriginal<I>...};
}

constexpr auto kDetours = make_detours(std::make_index_sequence<kPadSlots>{});
constexpr auto kOriginals = make_originals(std::make_index_sequence<kPadSlots>{});

bool is_xinput_dll_name(const wchar_t* name) {
    if (!name) return false;
    for (const wchar_t* dll : kXinputDlls)
        if (_wcsicmp(name, dll) == 0) return true;
    return false;
}

enum class Export { None, GetState, GetStateEx };  // GetStateEx: ordinal 100

Export export_of(HMODULE mod, const void* target) {
    if (!mod) return Export::None;
    if (reinterpret_cast<const void*>(GetProcAddress(mod, MAKEINTRESOURCEA(100))) == target) return Export::GetStateEx;
    if (reinterpret_cast<const void*>(GetProcAddress(mod, "XInputGetState")) == target) return Export::GetState;
    return Export::None;
}

Export xinput_export(const void* target) {
    if (!target) return Export::None;
    const DWORD err = GetLastError();
    Export found = Export::None;
    for (const wchar_t* dll : kXinputDlls) {
        found = export_of(GetModuleHandleW(dll), target);
        if (found != Export::None) break;
    }
    if (found == Export::None) {
        HMODULE mod = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(target), &mod) &&
            mod) {
            wchar_t path[1024]{};
            const DWORD n = GetModuleFileNameW(mod, path, static_cast<DWORD>(std::size(path)));
            if (n && n < std::size(path)) {
                const wchar_t* base = path;
                for (DWORD i = 0; i < n; ++i)
                    if (path[i] == L'\\' || path[i] == L'/') base = path + i + 1;
                if (is_xinput_dll_name(base)) found = export_of(mod, target);
            }
        }
    }
    SetLastError(err);
    return found;
}

int claim(const void* target, void** detour_out, void** orig_out) {
    const Export which = available() ? xinput_export(target) : Export::None;
    if (which == Export::None) return -1;
    for (size_t i = 0; i < kPadSlots; ++i) {
        if (!g_slots[i].used.exchange(true, std::memory_order_acq_rel)) {
            g_slots[i].mod_detour.store(nullptr, std::memory_order_relaxed);
            g_slots[i].real_next.store(nullptr, std::memory_order_relaxed);
            g_slots[i].blind.store(which == Export::GetState ? kGuide : 0, std::memory_order_relaxed);
            *detour_out = reinterpret_cast<void*>(kDetours[i]);
            *orig_out = reinterpret_cast<void*>(kOriginals[i]);
            return static_cast<int>(i);
        }
    }
    return -1;
}

void* detour_of(int slot) {
    return slot >= 0 && static_cast<size_t>(slot) < kPadSlots ? reinterpret_cast<void*>(kDetours[static_cast<size_t>(slot)])
                                                              : nullptr;
}

void bind_next(int slot, void* real_next) {
    if (slot >= 0 && static_cast<size_t>(slot) < kPadSlots)
        g_slots[static_cast<size_t>(slot)].real_next.store(reinterpret_cast<XInputGetStateFn>(real_next),
                                                           std::memory_order_release);
}

void activate(int slot, void* mod_detour) {
    if (slot >= 0 && static_cast<size_t>(slot) < kPadSlots)
        g_slots[static_cast<size_t>(slot)].mod_detour.store(reinterpret_cast<XInputGetStateFn>(mod_detour),
                                                            std::memory_order_release);
}

void release(int slot) {
    if (slot >= 0 && static_cast<size_t>(slot) < kPadSlots) {
        auto& s = g_slots[static_cast<size_t>(slot)];
        s.mod_detour.store(nullptr, std::memory_order_relaxed);
        s.real_next.store(nullptr, std::memory_order_relaxed);
        s.used.store(false, std::memory_order_release);
    }
}

// ---- winmm!joyGetPosEx (resolved via GetProcAddress for non-XInput pads) -------------------------------------------
std::atomic<JoyGetPosExFn> g_real_joy{nullptr};
std::atomic<uint32_t> g_joy_tail[16]{};

// Where each joystick's axes stood when it was first read since it was plugged in. Only the pad knows its resting place:
// sticks rest in the middle, the triggers of many pads at one end. The map mod takes its own first reading as "at rest" too
// and any axis far from it as a pad in use, so this is what "nobody touches it" looks like to a mod.
struct JoyRest {
    std::atomic<bool> known{false};
    std::atomic<DWORD> axis[6]{};
};
JoyRest g_joy_rest[16];
constexpr DWORD JOYINFOEX::* kJoyAxes[6] = {&JOYINFOEX::dwXpos, &JOYINFOEX::dwYpos, &JOYINFOEX::dwZpos,
                                            &JOYINFOEX::dwRpos, &JOYINFOEX::dwUpos, &JOYINFOEX::dwVpos};

MMRESULT WINAPI joy_get_pos_ex_hook(UINT uJoyID, JOYINFOEX* pji) {
    const JoyGetPosExFn real = g_real_joy.load(std::memory_order_acquire);
    if (!real) return JOYERR_UNPLUGGED;
    const MMRESULT r = real(uJoyID, pji);
    const DWORD err = GetLastError();
    if (r != JOYERR_NOERROR || !pji || pji->dwSize < sizeof(JOYINFOEX)) {
        if (uJoyID < 16) {
            if (g_joy_tail[uJoyID].load(std::memory_order_relaxed)) g_joy_tail[uJoyID].store(0, std::memory_order_relaxed);
            if (r != JOYERR_NOERROR) g_joy_rest[uJoyID].known.store(false, std::memory_order_relaxed);
        }
        SetLastError(err);
        return r;
    }
    if (uJoyID < 16 && (pji->dwFlags & JOY_RETURNALL) == JOY_RETURNALL && !g_joy_rest[uJoyID].known.load(std::memory_order_acquire)) {
        for (int i = 0; i < 6; ++i) g_joy_rest[uJoyID].axis[i].store(pji->*kJoyAxes[i], std::memory_order_relaxed);
        g_joy_rest[uJoyID].known.store(true, std::memory_order_release);
    }
    if (captured()) {
        if (uJoyID < 16) {
            g_joy_tail[uJoyID].store(pji->dwButtons, std::memory_order_relaxed);
            const bool known = g_joy_rest[uJoyID].known.load(std::memory_order_acquire);  // not if it asks for single axes
            for (int i = 0; i < 6; ++i)
                pji->*kJoyAxes[i] = known ? g_joy_rest[uJoyID].axis[i].load(std::memory_order_relaxed) : 0x8000u;
        }
        pji->dwButtons = 0;
        pji->dwButtonNumber = 0;
        pji->dwPOV = JOY_POVCENTERED;
    } else if (uJoyID < 16) {
        const uint32_t cur = g_joy_tail[uJoyID].load(std::memory_order_relaxed);
        if (cur) {
            const uint32_t mask = g_joy_tail[uJoyID].fetch_and(pji->dwButtons, std::memory_order_relaxed) & pji->dwButtons;
            if (mask) {
                pji->dwButtons &= ~mask;
                uint32_t v = pji->dwButtons;
                DWORD count = 0;
                while (v) {
                    v &= v - 1;
                    ++count;
                }
                pji->dwButtonNumber = count;
            }
        }
    }
    SetLastError(err);
    return r;
}

void* wrap_joy_get_pos_ex(void* real) {
    if (!real || !available()) return real;
    g_real_joy.store(reinterpret_cast<JoyGetPosExFn>(real), std::memory_order_release);
    return reinterpret_cast<void*>(&joy_get_pos_ex_hook);
}

struct Registrar {
    Registrar() {
        g_pad_hook = {&claim, &detour_of, &bind_next, &activate, &release};
        g_wrap_joy_get_pos_ex = &wrap_joy_get_pos_ex;
    }
} g_registrar;

}  // namespace
}  // namespace kgreeneye::input
