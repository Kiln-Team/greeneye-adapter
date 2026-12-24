// SPDX-License-Identifier: MIT
// Stands for a DLL a Greeneye mod hooks, as XInput: functions exported with and without unwind information, and one that is
// not exported. Their first instructions work from anywhere (the test's chain copies them as they are).
#include <windows.h>

#include <cstdint>

// Each returns 3 * rcx + rdx + k. The "leaf" one has no exception table entry, as export stubs don't.
asm(R"(
    .intel_syntax noprefix
    .text
    .macro FRAMED name, k
    .globl \name
    .def \name
    .scl 2
    .type 32
    .endef
    .p2align 4
\name:
    .seh_proc \name
    push rbx
    .seh_pushreg rbx
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    sub rsp, 0x80
    .seh_stackalloc 0x80
    .seh_endprologue
    mov rbx, rcx
    mov rsi, rdx
    lea rax, [rbx+rbx*2]
    add rax, rsi
    add rax, \k
    add rsp, 0x80
    pop rdi
    pop rsi
    pop rbx
    ret
    .seh_endproc
    .endm
    FRAMED dll_plain, 1
    FRAMED dll_two, 4
    FRAMED dll_inner, 3
    FRAMED dll_never, 5
    .globl dll_leaf
    .def dll_leaf
    .scl 2
    .type 32
    .endef
    .p2align 4
dll_leaf:
    mov rax, rcx
    add rax, rcx
    add rax, rcx
    add rax, rdx
    add rax, 2
    ret
    .att_syntax
)");

extern "C" uint64_t dll_inner(uint64_t, uint64_t);
extern "C" __declspec(dllexport) void* dll_inner_address() { return reinterpret_cast<void*>(&dll_inner); }
#pragma comment(linker, "/export:dll_plain")
#pragma comment(linker, "/export:dll_two")
#pragma comment(linker, "/export:dll_never")
#pragma comment(linker, "/export:dll_leaf")

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
