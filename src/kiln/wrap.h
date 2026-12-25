// SPDX-License-Identifier: MIT
// gate: binder raw (reads kiln.gate.functions' table; no game access)
// kiln.gate.functions wrap (Kiln 1.0): a native wrapper on a function Kiln lists, chained like a raw link and taken out with
// unsubscribe. Relied on, and Kiln's promise: *original is written before the wrapper can be reached, and unsubscribe does not
// wait for calls still inside it (a declined reload takes its hooks out while it holds the mod's gate, which such a call may
// wait for).
#pragma once
#include <cstddef>

#include "kiln_api.h"
#include "services/kiln_gate_functions.h"

namespace kgreeneye::wrap {

using Fn = decltype(KilnGateFunctionsApi::wrap);

// Null: this Kiln has no wrap, and every hook takes a raw link.
inline Fn find(const KilnGateFunctionsApi* gf) {
    return gf && gf->header.size >= offsetof(KilnGateFunctionsApi, wrap) + sizeof(gf->wrap) ? gf->wrap : nullptr;
}

}  // namespace kgreeneye::wrap
