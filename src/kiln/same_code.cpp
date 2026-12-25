// SPDX-License-Identifier: MIT
// gate: binder raw (compares code bytes it is given; no game access)
// The rewrites accepted are the ones Greeneye mods make so that their copy of a function's first instructions can run from
// somewhere else (their host->hook prologue). Each must reach exactly the address the game's instruction reaches:
//   1. the last instruction, a short conditional jump, to a jump through an absolute address: either inverted over one jump
//      (Quick Deposit, Auto Loot: j!cc +14; jmp [target]), or as it is, over the way back first (Find: jcc +14; jmp [next];
//      jmp [target]);
//   2. a float read relative to the code, "movss xmm, [rip+x]", to "mov rax, address; movss xmm, [rax]" (Find), only as the
//      last instruction after pushes and a stack allocation, so that rax holds nothing;
//   3. "lea reg, [rip+x]" to "mov reg, address" (Auto Loot);
//   4. a 64-bit read relative to the code, "mov reg, [rip+x]", to "mov reg, address; mov reg, [reg]" (Continue).
#include "kiln/same_code.h"

#include <cstring>

namespace kgreeneye {

namespace {
// The bytes of a ModRM byte with its SIB and displacement; 0: cut short.
size_t modrm_length(const uint8_t* p, size_t n) {
    if (!n) return 0;
    const unsigned mod = p[0] >> 6;
    unsigned base = p[0] & 7;
    size_t length = 1;
    if (mod == 3) return 1;
    if (base == 4) {
        if (n < 2) return 0;
        base = p[1] & 7;
        length = 2;
    }
    if (mod == 0 && base == 5) length += 4;  // relative to the code, or no base register
    else if (mod == 1) length += 1;
    else if (mod == 2) length += 4;
    return length <= n ? length : 0;
}

bool two_byte_modrm(uint8_t op) {
    return (op >= 0x10 && op <= 0x17) || op == 0x1F || (op >= 0x28 && op <= 0x2F) || (op >= 0x40 && op <= 0x6F) ||
           (op >= 0x74 && op <= 0x76) || op == 0x7E || op == 0x7F || (op >= 0x90 && op <= 0x9F) || op == 0xA3 || op == 0xAB ||
           op == 0xAF || op == 0xB0 || op == 0xB1 || op == 0xB3 || op == 0xB6 || op == 0xB7 || (op >= 0xBB && op <= 0xC1) ||
           (op >= 0xD1 && op <= 0xFE);
}

uint64_t le64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}
int32_t le32(const uint8_t* p) {
    int32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
// "jmp [rip+0]" with the address behind it.
bool jumps_to(const uint8_t* p, uintptr_t to) { return p[0] == 0xFF && p[1] == 0x25 && !le32(p + 2) && le64(p + 6) == to; }

// "mov r64, imm64" of register `reg` (0..15) with `value`: 10 bytes.
bool loads(const uint8_t* p, size_t n, unsigned reg, uintptr_t value) {
    return n >= 10 && p[0] == (reg >= 8 ? 0x49 : 0x48) && p[1] == 0xB8 + (reg & 7) && le64(p + 2) == value;
}

// A push, or "sub rsp, imm": what may come before a load through rax.
bool leaves_rax(const uint8_t* p, size_t n) {
    size_t i = (p[0] & 0xF0) == 0x40 && n > 1 ? 1 : 0;
    if (p[i] >= 0x50 && p[i] <= 0x57) return p[i] != 0x50 || (i && (p[0] & 1));
    return n >= 4 && p[0] == 0x48 && (p[1] == 0x83 || p[1] == 0x81) && p[2] == 0xEC;
}
}  // namespace

namespace {
struct Decoded {
    size_t length = 0;  // 0: not an instruction it knows
    size_t modrm = 0;   // where its ModRM byte is; 0: it has none
    size_t jump = 0;    // bytes of a jump's or call's relative operand, its last ones; 0: none
};

Decoded decode(const uint8_t* code, size_t n) {
    size_t i = 0;
    bool wide = false, narrow = false;
    while (i < n && (code[i] == 0x66 || code[i] == 0xF2 || code[i] == 0xF3 || code[i] == 0x64 || code[i] == 0x65 ||
                     code[i] == 0x2E || code[i] == 0x3E))
        narrow |= code[i++] == 0x66;
    if (i < n && (code[i] & 0xF0) == 0x40) wide = code[i++] & 8;
    if (i >= n) return {};
    const uint8_t op = code[i++];
    const size_t word = narrow && !wide ? 2 : 4;  // an immediate of the operand's size
    bool modrm = false;
    size_t imm = 0, jump = 0, at = 0;
    if (op == 0x0F) {
        if (i >= n) return {};
        const uint8_t second = code[i++];
        if (second >= 0x80 && second <= 0x8F) imm = jump = 4;
        else if (second == 0x70 || second == 0xC2 || second == 0xC6 || second == 0xBA) modrm = true, imm = 1;
        else if (two_byte_modrm(second)) modrm = true;
        else return {};
    } else if (op < 0x40) {  // add, or, adc, sbb, and, sub, xor, cmp
        if ((op & 7) <= 3) modrm = true;
        else if ((op & 7) == 4) imm = 1;
        else if ((op & 7) == 5) imm = word;
        else return {};
    } else if ((op >= 0x50 && op <= 0x5F) || (op >= 0x90 && op <= 0x99) || op == 0x9C || op == 0x9D || op == 0xC3 || op == 0xCC) {
    } else if (op == 0x63 || (op >= 0x84 && op <= 0x8F) || (op >= 0xD0 && op <= 0xD3) || op == 0xFE || op == 0xFF) {
        modrm = true;
    } else if (op == 0x80 || op == 0x83 || op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0x6B) {
        modrm = true, imm = 1;
    } else if (op == 0x81 || op == 0xC7 || op == 0x69) {
        modrm = true, imm = word;
    } else if ((op >= 0x70 && op <= 0x7F) || op == 0xEB) {
        imm = jump = 1;
    } else if (op == 0x6A || op == 0xA8 || (op >= 0xB0 && op <= 0xB7)) {
        imm = 1;
    } else if (op == 0x68 || op == 0xA9) {
        imm = word;
    } else if (op >= 0xB8 && op <= 0xBF) {
        imm = wide ? 8 : word;
    } else if (op == 0xC2) {
        imm = 2;
    } else if (op == 0xE8 || op == 0xE9) {
        imm = jump = 4;
    } else if (op == 0xF6 || op == 0xF7) {
        modrm = true;
        if (i < n && ((code[i] >> 3) & 7) <= 1) imm = op == 0xF6 ? 1 : word;  // test has an immediate
    } else {
        return {};
    }
    if (modrm) {
        const size_t m = modrm_length(code + i, n - i);
        if (!m) return {};
        at = i;
        i += m;
    }
    return i + imm <= n ? Decoded{i + imm, at, jump} : Decoded{};
}
}  // namespace

size_t instruction_length(const uint8_t* code, size_t n) { return decode(code, n).length; }

const char* prologue_reason(const uint8_t* prologue, size_t len, uintptr_t lo, uintptr_t hi) {
    constexpr size_t kMax = 128;  // KILN_HOOKS_PROLOGUE_MAX
    if (!prologue || !len || len > kMax) return "brings its own first instructions, too many of them";
    for (size_t i = 0; i + 8 <= len; ++i)
        if (const uint64_t v = le64(prologue + i); v >= lo && v < hi)
            return "brings its own first instructions, with an address in its own DLL";
    static constexpr const char* kUnknown = "brings its own first instructions, not all of them known";
    static constexpr const char* kLeaves = "brings its own first instructions, which reach out of their own bytes";
    static constexpr const char* kData = "brings its own first instructions, one of which reads or writes among their own bytes";
    const auto inside = [&](int64_t to, size_t bytes) { return to >= 0 && static_cast<uint64_t>(to) + bytes <= len; };
    // Followed the way the processor goes, from the first byte and to where each jump leads: an address or other data between
    // the instructions is never taken for one, where it could hide what stands behind it.
    bool seen[kMax] = {};
    size_t open[kMax + 1], count = 0;  // each place goes on it once at most
    const auto go = [&](size_t to) {
        if (to < len && !seen[to]) seen[to] = true, open[count++] = to;
    };
    go(0);
    while (count) {
        const size_t i = open[--count];
        const uint8_t* p = prologue + i;
        const Decoded d = decode(p, len - i);
        if (!d.length) return kUnknown;
        const auto end = static_cast<int64_t>(i + d.length);
        if (d.jump) {
            const int64_t to = end + (d.jump == 1 ? static_cast<int8_t>(p[d.length - 1]) : le32(p + d.length - 4));
            if (!inside(to, 1)) return kLeaves;
            go(static_cast<size_t>(to));
        }
        // "call r/m" and "jmp r/m" (FF /2, FF /4), with nothing but a REX byte before them
        const bool plain = d.modrm && p[d.modrm - 1] == 0xFF && (d.modrm == 1 || (d.modrm == 2 && (p[0] & 0xF0) == 0x40));
        const unsigned kind = plain ? (p[d.modrm] >> 3) & 7 : 0;
        if (d.modrm && (p[d.modrm] & 0xC7) == 0x05) {  // relative to the code: only the address of such a call or jump
            const int64_t to = end + le32(p + d.modrm + 1);
            const bool address = kind == 2 || kind == 4;
            if (!inside(to, address ? 8 : 1)) return kLeaves;
            if (!address) return kData;
        }
        const bool stops = kind == 4 || p[0] == 0xEB || p[0] == 0xE9 || p[0] == 0xC3 || p[0] == 0xC2;
        if (!stops) go(static_cast<size_t>(end));
    }
    return nullptr;
}

bool same_code(const uint8_t* original, uintptr_t address, size_t len, const uint8_t* prologue, size_t prologue_len) {
    if (!original || !prologue || !len || len > 32 || prologue_len > 64) return false;
    if (prologue_len == len && !std::memcmp(original, prologue, len)) return true;
    size_t p = 0;
    bool rax_free = true;
    for (size_t i = 0; i < len;) {
        const uint8_t* o = original + i;
        const size_t length = instruction_length(o, len - i);
        if (!length) return false;
        const uintptr_t next = address + i + length;
        const bool last = i + length == len;
        const uint8_t* q = prologue + p;
        const size_t left = prologue_len - p;
        // where an operand relative to the code points (instructions of 7 and 8 bytes end in it)
        const uintptr_t read = length >= 7 ? next + static_cast<intptr_t>(le32(o + length - 4)) : 0;

        if (length == 2 && (o[0] & 0xF0) == 0x70 && last) {  // 1: the last instruction is a short conditional jump
            const uintptr_t to = next + static_cast<int8_t>(o[1]);
            if (to >= address && to < address + len) return false;  // back into the bytes the hook takes
            if (left == 16 && q[0] == (o[0] ^ 1) && q[1] == 14 && jumps_to(q + 2, to)) return true;
            if (left == 30 && q[0] == o[0] && q[1] == 14 && jumps_to(q + 2, next) && jumps_to(q + 16, to)) return true;
        }
        size_t used = 0;
        if (length == 8 && o[0] == 0xF3 && o[1] == 0x0F && o[2] == 0x10 && (o[3] & 0xC7) == 0x05 && last && rax_free &&
            left >= 14 && loads(q, left, 0, read) && q[10] == 0xF3 && q[11] == 0x0F && q[12] == 0x10 &&
            q[13] == (o[3] & 0x38)) {  // 2: movss xmm, [rip+x] through rax
            used = 14;
        } else if (length == 7 && (o[0] == 0x48 || o[0] == 0x4C) && (o[2] & 0xC7) == 0x05) {
            const unsigned reg = ((o[2] >> 3) & 7) | (o[0] == 0x4C ? 8u : 0u), low = reg & 7;
            if (o[1] == 0x8D && loads(q, left, reg, read)) {  // 3: lea reg, [rip+x]
                used = 10;
            } else if (o[1] == 0x8B && low != 4 && low != 5 && left >= 13 && loads(q, left, reg, read) &&
                       q[10] == (reg >= 8 ? 0x4D : 0x48) && q[11] == 0x8B && q[12] == (low << 3 | low)) {  // 4: mov reg, [rip+x]
                used = 13;
            }
        }
        if (!used && length <= left && !std::memcmp(o, q, length)) used = length;
        if (!used) return false;
        rax_free = rax_free && leaves_rax(o, length);
        i += length;
        p += used;
    }
    return p == prologue_len;
}

}  // namespace kgreeneye
