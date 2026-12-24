// SPDX-License-Identifier: MIT
#include "kiln/callgraph.h"

#include <algorithm>
#include <cstring>

namespace kgreeneye::callgraph {

namespace {
struct Targets {
    std::vector<uintptr_t> at;
    uintptr_t low = 0, span = 0;
    // The index of the target that is `v`; -1: none. The range test first: almost every value is outside it.
    int find(uintptr_t v) const {
        if (v - low > span) return -1;
        for (size_t i = 0; i < at.size(); ++i)
            if (at[i] == v) return static_cast<int>(i);
        return -1;
    }
};

int32_t le32(const uint8_t* p) {
    int32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

void pointers(const Bytes& b, const Targets& t, std::vector<Refs>& out) {
    if (b.size < 8) return;
    for (size_t i = 0; i + 8 <= b.size; ++i) {
        uintptr_t v;
        std::memcpy(&v, b.data + i, 8);
        if (const int k = t.find(v); k >= 0) ++out[k].pointers;
    }
}

void code_refs(const Bytes& b, const Targets& t, std::vector<Refs>& out) {
    const uint8_t* d = b.data;
    const size_t n = b.size;
    for (size_t i = 0; i + 5 <= n; ++i) {
        const uint8_t op = d[i];
        if (op == 0xE8 || op == 0xE9) {
            const int k = t.find(b.at + i + 5 + static_cast<intptr_t>(le32(d + i + 1)));
            if (k < 0) continue;
            if (op == 0xE8) ++out[k].calls, out[k].call = b.at + i;
            else ++out[k].jumps;
        } else if (op == 0x0F) {
            if (i + 6 > n || (d[i + 1] & 0xF0) != 0x80) continue;
            if (const int k = t.find(b.at + i + 6 + static_cast<intptr_t>(le32(d + i + 2))); k >= 0) ++out[k].jumps;
        } else if ((op & 0xFB) == 0x48) {  // REX.W, with or without REX.R: lea r64, [rip+x]
            if (i + 7 > n || d[i + 1] != 0x8D || (d[i + 2] & 0xC7) != 0x05) continue;
            if (const int k = t.find(b.at + i + 7 + static_cast<intptr_t>(le32(d + i + 3))); k >= 0) ++out[k].jumps;
        }
    }
}

// Jumps with one byte of distance: only the code right around a target can hold one.
void short_jumps(const Bytes& b, const Targets& t, std::vector<Refs>& out) {
    for (size_t k = 0; k < t.at.size(); ++k) {
        const uintptr_t to = t.at[k];
        for (size_t i = to > b.at + 129 ? to - 129 - b.at : 0; i + 2 <= b.size && b.at + i <= to + 126; ++i) {
            const uint8_t op = b.data[i];
            if (op != 0xEB && (op & 0xF0) != 0x70 && (op & 0xFC) != 0xE0) continue;  // jmp, jcc, loop and jrcxz
            if (b.at + i + 2 + static_cast<intptr_t>(static_cast<int8_t>(b.data[i + 1])) == to) ++out[k].jumps;
        }
    }
}
}  // namespace

std::vector<Refs> references(std::span<const Bytes> code, std::span<const Bytes> data, std::span<const uintptr_t> targets) {
    std::vector<Refs> out(targets.size());
    if (targets.empty()) return out;
    Targets t{{targets.begin(), targets.end()}};
    t.low = *std::min_element(targets.begin(), targets.end());
    t.span = *std::max_element(targets.begin(), targets.end()) - t.low;
    for (const Bytes& b : code) code_refs(b, t, out), short_jumps(b, t, out), pointers(b, t, out);
    for (const Bytes& b : data) pointers(b, t, out);
    return out;
}

const char* only_call(const Refs& r, uintptr_t site) {
    if (r.calls > 1) return "the function has other callers";
    if (r.jumps) return "other code of the game also reaches the function";
    if (r.pointers) return "the function's address is also kept as a pointer";
    if (r.calls != 1 || r.call != site) return "this call was not found as the function's only one";
    return nullptr;
}

}  // namespace kgreeneye::callgraph
