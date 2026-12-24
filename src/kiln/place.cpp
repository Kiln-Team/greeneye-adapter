// SPDX-License-Identifier: MIT
#include "kiln/place.h"

#include <cstddef>
#include <cstring>

#include "services/kiln_gate_functions.h"

namespace kgreeneye::place {

namespace {
// Why `f` takes no wrapper; null: it may.
const char* no_wrap(const names::Function* f, wrap::Fn wrap) {
    if (!f) return "Kiln lists no function here";
    if (!wrap) return "this Kiln has no wrap for listed functions";
    if (!f->usable) return "Kiln does not offer this function on this game build";
    if (!(f->modes & (KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_OVERRIDE)))
        return "Kiln lists this function without before, after or override";
    return nullptr;
}

const char* refused_wrap(KilnResult rc) {
    switch (static_cast<int>(rc)) {
        case KILN_GF_ERR_FAULTED: return "Kiln's wrap refused it: the function faulted";
        case KILN_GF_ERR_MODE_DENIED: return "Kiln's wrap refused it: mode denied";
        case KILN_GF_ERR_WRONG_SIDE: return "Kiln's wrap refused it: wrong side";
        case KILN_GF_ERR_STABILITY_DENIED: return "Kiln's wrap refused it: stability not allowed for mods";
        default: return "Kiln's wrap refused it";
    }
}

// May a hook on `target` take a target slot? A function Kiln already hooks takes none (code_state: MANAGED). When the
// registry does not say how many are used, it decides itself.
bool chain_room(const KilnHooksApi* h, uintptr_t target, const char** why) {
    KilnHooksStats st{};
    st.size = sizeof st;
    if (!h->stats || h->stats(&st) != KILN_OK || !st.targets_cap || st.targets + kChainReserve < st.targets_cap) return true;
    uint32_t state = 0;
    uint64_t generation = 0;
    if (h->header.size >= offsetof(KilnHooksApi, code_state) + sizeof(h->code_state) && h->code_state &&
        h->code_state(target, 16, &state, &generation) == KILN_OK && state == KILN_CODE_MANAGED)
        return true;
    *why = st.targets >= st.targets_cap ? "kiln.hooks has no free target slot"
                                        : "the last target slots of kiln.hooks are kept for Kiln's own hooks";
    return false;
}

// Opens the DLL of `spot` for hooks, by its path: another DLL of the same name may be loaded (a proxy in the game's folder and
// the system's own). By its name only when Kiln does not find the path. Null: open; else why not.
const char* open_module(const KilnHooksApi* h, KilnOwner owner, const Spot& spot) {
    if (h->header.size < offsetof(KilnHooksApi, open_module) + sizeof(h->open_module) || !h->open_module)
        return "this Kiln does not hook other DLLs";
    KilnHooksModule m{};
    m.size = sizeof m;
    KilnResult rc = KILN_ERR_NOT_FOUND;
    if (spot.module_path) rc = h->open_module(owner, KilnStr{spot.module_path, std::strlen(spot.module_path)}, &m);
    if (rc == KILN_ERR_NOT_FOUND) rc = h->open_module(owner, KilnStr{spot.module, std::strlen(spot.module)}, &m);
    if (rc != KILN_OK) return "Kiln does not open that DLL for hooks";
    return m.base == spot.module_base ? nullptr : "Kiln opened another DLL of that name";
}

constexpr const char* kRevoked = "the mod's owner was revoked";
}  // namespace

const char* whole_reason(const names::Table& names, uintptr_t callee) {
    if (!callee || !names.own(callee)) return "Kiln lists no function there";
    for (const std::string_view id : kWhole)
        if (names.address_of(id) == callee) return nullptr;
    return "the function is not on the list of those a hook may replace the call for";
}

KilnResult Placer::place(KilnOwner owner, const std::string& mod_id, const Spot& spot, void* fn, void** original, Chained* out) {
    *out = Chained{};
    const KilnHooksApi* h = kiln_.hooks;
    out->why = "kiln.hooks v2 is not available";
    if (!h || !h->raw_detour) return KILN_ERR_UNAVAILABLE;

    if (spot.module)  // another DLL: opened (Kiln keeps the list), then a link like any other
        if (const char* why = open_module(h, owner, spot)) return out->why = why, KILN_ERR_UNAVAILABLE;

    const names::Function* f = !spot.module && kiln_.names ? kiln_.names->own(spot.target) : nullptr;
    std::string label = "greeneye:" + (mod_id.empty() ? std::string("loader") : mod_id);
    if (f) label += " " + f->id;
    KilnHookOrder order{};
    order.size = sizeof order;
    // 1 as every hosted engine's mod links: before Kiln's own (0), and the newest first. A redirected call's detour ran at the
    // call, before anything at the function's start, whichever mod came first: it stays in front of those.
    order.priority = spot.call ? 2 : 1;
    order.label = KilnStr{label.data(), label.size()};
    order.flags = KILN_HOOK_NEWEST_FIRST;

    const char* why = "";
    if (!chain_room(h, spot.target, &why)) return out->why = why, KILN_ERR_UNAVAILABLE;
    if (!spot.module) {
        why = no_wrap(f, kiln_.wrap);
        if (!why) {
            const KilnResult rc = kiln_.wrap(owner, f->stable_id, &order, fn, original, &out->handle);
            if (rc == KILN_OK) return out->route = record::Route::Wrap, out->why = "", KILN_OK;
            if (rc == KILN_ERR_REVOKED) return out->why = kRevoked, rc;
            why = refused_wrap(rc);
        }
    } else {
        why = "";
    }
    const KilnResult rc = h->raw_detour(owner, spot.target, &order, fn, original, &out->handle);
    if (rc != KILN_OK) {
        out->why = rc == KILN_ERR_REVOKED ? kRevoked
                                          : "kiln.hooks refused it (protected code, no free link slot, or its entry check)";
        return rc;
    }
    out->route = spot.module ? record::Route::Foreign : record::Route::Link;
    out->why = why;
    return rc;
}

void Placer::remove(const Chained& c) {
    if (c.route == record::Route::Wrap) {
        if (kiln_.gf && kiln_.gf->unsubscribe) kiln_.gf->unsubscribe(c.handle);
    } else if (c.route != record::Route::Refused && kiln_.hooks && kiln_.hooks->revoke) {
        kiln_.hooks->revoke(c.handle);
    }
}

}  // namespace kgreeneye::place
