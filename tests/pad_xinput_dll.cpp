// SPDX-License-Identifier: MIT
// Stand-in xinput1_4.dll for tests/pad.sh: exports XInputGetState and ordinal 100 (XInputGetStateEx) with Windows
// xinput1_4.dll's real first bytes (13 and 15 bytes) and proper Win64 unwind info, plus XInputGetCapabilities and
// XInputSetState. No real controller hardware is touched.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

struct FakeGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct FakeState {
    DWORD dwPacketNumber;
    FakeGamepad Gamepad;
};
struct FakeCaps {
    BYTE Type;
    BYTE SubType;
    WORD Flags;
    FakeGamepad Gamepad;
    WORD LeftMotorSpeed;
    WORD RightMotorSpeed;
};
struct FakeVibration {
    WORD wLeftMotorSpeed;
    WORD wRightMotorSpeed;
};

namespace {
struct SlotData {
    DWORD result = ERROR_DEVICE_NOT_CONNECTED;
    FakeState state{};
};
SRWLOCK g_lock = SRWLOCK_INIT;
SlotData g_slots[4]{};
std::atomic<uint32_t> g_calls[4]{};  // 0: GetState, 1: GetStateEx, 2: GetCapabilities, 3: SetState
}  // namespace

extern "C" DWORD pad_xinput_state_impl(DWORD user, FakeState* st, DWORD is_ex) {
    g_calls[is_ex ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
    if (!st) return ERROR_BAD_ARGUMENTS;
    if (user >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&g_lock);
    const SlotData d = g_slots[user];
    ReleaseSRWLockShared(&g_lock);
    if (d.result != ERROR_SUCCESS) return d.result;
    *st = d.state;
    if (!is_ex) st->Gamepad.wButtons &= static_cast<WORD>(~0x0400u);  // Guide bit is ordinal 100 only
    return ERROR_SUCCESS;
}

extern "C" DWORD pad_xinput_caps_impl(DWORD user, DWORD, FakeCaps* caps) {
    g_calls[2].fetch_add(1, std::memory_order_relaxed);
    if (!caps) return ERROR_BAD_ARGUMENTS;
    if (user >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&g_lock);
    const DWORD r = g_slots[user].result;
    ReleaseSRWLockShared(&g_lock);
    if (r != ERROR_SUCCESS) return r;
    std::memset(caps, 0, sizeof(*caps));
    caps->Type = 1;
    caps->SubType = 1;
    caps->Gamepad.wButtons = 0xF3FF;
    return ERROR_SUCCESS;
}

extern "C" DWORD pad_xinput_set_impl(DWORD user, FakeVibration* vib) {
    g_calls[3].fetch_add(1, std::memory_order_relaxed);
    if (!vib) return ERROR_BAD_ARGUMENTS;
    if (user >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&g_lock);
    const DWORD r = g_slots[user].result;
    ReleaseSRWLockShared(&g_lock);
    return r;
}

// Exact first bytes of Windows xinput1_4.dll:
//   XInputGetState:    48 89 5C 24 08 56 57 41 56 48 83 EC 30       (13 bytes)
//   XInputGetStateEx:  48 89 5C 24 08 48 89 6C 24 10 57 48 83 EC 30 (15 bytes)
//   XInputGetCapabilities: 48 89 5C 24 20 56 57 41 56 48 83 EC 60   (13 bytes)
asm(R"(
    .intel_syntax noprefix
    .text
    .globl XInputGetState
    .def XInputGetState
    .scl 2
    .type 32
    .endef
    .p2align 4
XInputGetState:
    .seh_proc XInputGetState
    mov [rsp + 8], rbx
    .seh_savereg rbx, 0x50
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    push r14
    .seh_pushreg r14
    sub rsp, 0x30
    .seh_stackalloc 0x30
    .seh_endprologue
    mov r8d, 0
    call pad_xinput_state_impl
    add rsp, 0x30
    pop r14
    pop rdi
    pop rsi
    mov rbx, [rsp + 8]
    ret
    .seh_endproc

    .globl XInputGetStateEx
    .def XInputGetStateEx
    .scl 2
    .type 32
    .endef
    .p2align 4
XInputGetStateEx:
    .seh_proc XInputGetStateEx
    mov [rsp + 8], rbx
    .seh_savereg rbx, 0x40
    mov [rsp + 0x10], rbp
    .seh_savereg rbp, 0x48
    push rdi
    .seh_pushreg rdi
    sub rsp, 0x30
    .seh_stackalloc 0x30
    .seh_endprologue
    mov r8d, 1
    call pad_xinput_state_impl
    add rsp, 0x30
    pop rdi
    mov rbp, [rsp + 0x10]
    mov rbx, [rsp + 8]
    ret
    .seh_endproc

    .globl XInputGetCapabilities
    .def XInputGetCapabilities
    .scl 2
    .type 32
    .endef
    .p2align 4
XInputGetCapabilities:
    .seh_proc XInputGetCapabilities
    mov [rsp + 0x20], rbx
    .seh_savereg rbx, 0x98
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    push r14
    .seh_pushreg r14
    sub rsp, 0x60
    .seh_stackalloc 0x60
    .seh_endprologue
    call pad_xinput_caps_impl
    add rsp, 0x60
    pop r14
    pop rdi
    pop rsi
    mov rbx, [rsp + 0x20]
    ret
    .seh_endproc

    .globl XInputSetState
    .def XInputSetState
    .scl 2
    .type 32
    .endef
    .p2align 4
XInputSetState:
    .seh_proc XInputSetState
    mov [rsp + 8], rbx
    .seh_savereg rbx, 0x40
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    call pad_xinput_set_impl
    add rsp, 0x28
    pop rdi
    pop rsi
    mov rbx, [rsp + 8]
    ret
    .seh_endproc
    .att_syntax
)");

extern "C" void PadTestSetState(DWORD user, DWORD result, DWORD packet, uint16_t buttons, uint8_t lt, uint8_t rt,
                                int16_t lx, int16_t ly, int16_t rx, int16_t ry) {
    if (user >= 4) return;
    AcquireSRWLockExclusive(&g_lock);
    g_slots[user].result = result;
    g_slots[user].state.dwPacketNumber = packet;
    g_slots[user].state.Gamepad = {buttons, lt, rt, lx, ly, rx, ry};
    ReleaseSRWLockExclusive(&g_lock);
}

extern "C" uint32_t PadTestGetCalls(DWORD which) {
    return which < 4 ? g_calls[which].load(std::memory_order_relaxed) : 0;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
