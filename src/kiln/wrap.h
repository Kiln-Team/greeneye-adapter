// SPDX-License-Identifier: MIT
// gate: binder raw (reads kiln.gate.functions' table; no game access)
// kiln.gate.functions wrap: a native wrapper on a function Kiln lists, chained like a raw link and taken out with unsubscribe.
// Kiln appends it to the end of its table. The SDK this is built with may not declare it yet: find() then gives null and every
// hook takes a raw link. Nothing else changes when sdk/ has it.
// Relied on, as with raw_detour and revoke: *original is written before the wrapper can be reached, and unsubscribe does not wait
// for calls still inside it (a declined reload takes its hooks out while it holds the mod's gate, which such a call may wait for).
#pragma once

#include "kiln_api.h"
#include "services/kiln_gate_functions.h"
#include "services/kiln_hooks.h"

namespace kgreeneye::wrap {

using Fn = KilnResult(KILN_CALL*)(KilnOwner owner, uint32_t stable_id, const KilnHookOrder* order, void* fn, void** original,
                                  KilnHandle* out);

// Api: KilnGateFunctionsApi (a test hands in a later one). Null: this SDK or this Kiln has no wrap.
template <class Api>
Fn find(const Api* gf) {
    if constexpr (requires { gf->wrap; }) {
        if (gf && reinterpret_cast<const char*>(&gf->wrap) + sizeof gf->wrap <=
                      reinterpret_cast<const char*>(gf) + gf->header.size)
            return gf->wrap;
    }
    return nullptr;
}

}  // namespace kgreeneye::wrap
