// SPDX-License-Identifier: MIT
// gate: binder raw (reads kiln.gate.functions' list; no game access)
#include "kiln/names.h"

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
    if (!gf || !gf->count || !gf->at) return;
    const uint32_t n = gf->count();
    by_address_.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        KilnGameFuncInfo info{};
        info.size = sizeof info;
        if (gf->at(i, &info) != KILN_OK || !info.address) continue;
        Function f{text(info.id), text(info.symbol), info.stable_id, info.modes, info.thread,
                   info.state == KILN_GF_STATE_RESOLVED || info.state == KILN_GF_STATE_HOOKED};
        const auto [it, fresh] = by_address_.try_emplace(info.address, f);
        if (!fresh && !(it->second.modes & kHooked) && (f.modes & kHooked)) it->second = std::move(f);
    }
}

const Function* Table::at(uintptr_t address) const {
    const auto it = by_address_.find(address);
    return it == by_address_.end() ? nullptr : &it->second;
}

Table& table() {
    static Table t;
    return t;
}

}  // namespace kgreeneye::names
