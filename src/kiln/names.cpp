// SPDX-License-Identifier: MIT
// gate: binder raw (reads kiln.gate.functions' list, and code through set_code; no game access of its own)
#include "kiln/names.h"

#include <cstddef>
#include <cstring>
#include <utility>

namespace kgreeneye::names {

namespace {
template <size_t N>
std::string text(const char (&s)[N]) {
    return std::string(s, strnlen(s, N));
}
constexpr uint32_t kHooked = KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_OVERRIDE;
}  // namespace

void Table::read(const KilnGateFunctionsApi* gf) {
    by_address_.clear();
    addresses_.clear();
    if (!gf || !gf->count || !gf->at) return;
    const uint32_t n = gf->count();
    by_address_.reserve(n);
    addresses_.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        KilnGameFuncInfo info{};
        info.size = sizeof info;
        if (gf->at(i, &info) != KILN_OK || !info.address) continue;
        Function f{text(info.id), text(info.symbol), info.stable_id, info.modes, info.thread,
                   info.state == KILN_GF_STATE_RESOLVED || info.state == KILN_GF_STATE_HOOKED};
        addresses_.emplace(f.id, info.address);
        const auto [it, fresh] = by_address_.try_emplace(info.address, f);
        if (!fresh && !(it->second.modes & kHooked) && (f.modes & kHooked)) it->second = std::move(f);
    }
}

const Function* Table::own(uintptr_t address) const {
    const auto it = by_address_.find(address);
    return it == by_address_.end() ? nullptr : &it->second;
}

const Function* Table::at(uintptr_t address) const {
    if (const Function* f = own(address)) return f;
    // A stub: at the 16-byte boundary a function starts on, "jmp rel32" and nothing but int3 up to the next one.
    uint8_t b[16];
    if (!code_ || address % 16 || !code_(address, b, sizeof b) || b[0] != 0xE9) return nullptr;
    for (size_t i = 5; i < sizeof b; ++i)
        if (b[i] != 0xCC) return nullptr;
    int32_t to;
    std::memcpy(&to, b + 1, 4);
    return own(address + 5 + static_cast<intptr_t>(to));
}

uintptr_t Table::address_of(std::string_view id) const {
    const auto it = addresses_.find(std::string(id));
    return it == addresses_.end() ? 0 : it->second;
}

void Table::read_calls(const KilnGateFunctionsApi* gf, Symbol symbol) {
    calls_.clear();
    if (!symbol || !gf || gf->header.size < offsetof(KilnGateFunctionsApi, call_at) + sizeof(gf->call_at)) return;
    if (!gf->count || !gf->at || !gf->call_at) return;
    const uint32_t n = gf->count();
    for (uint32_t i = 0; i < n; ++i) {
        KilnGameFuncInfo info{};
        info.size = sizeof info;
        if (gf->at(i, &info) != KILN_OK) continue;
        for (uint32_t c = 0;; ++c) {
            KilnGameCallPointInfo call{};
            call.size = sizeof call;
            if (gf->call_at(info.stable_id, c, &call) != KILN_OK) break;
            const std::string place = text(call.symbol);
            uintptr_t address = 0;
            if (!place.empty() && symbol(KilnStr{place.data(), place.size()}, &address) == KILN_OK && address)
                calls_.emplace(address, text(call.name));
        }
    }
}

const char* Table::call_at(uintptr_t address) const {
    const auto it = calls_.find(address);
    return it == calls_.end() ? nullptr : it->second.c_str();
}

Table& table() {
    static Table t;
    return t;
}

}  // namespace kgreeneye::names
