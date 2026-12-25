// SPDX-License-Identifier: MIT
#include "kiln/place.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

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

KilnStr str(const std::string& s) { return KilnStr{s.data(), s.size()}; }

// Greeneye's order: newest first, and before Kiln's own links (priority 0).
KilnHookOrder link_order(int32_t priority, const std::string& label) {
    KilnHookOrder order{};
    order.size = sizeof order;
    order.priority = priority;
    order.label = str(label);
    order.flags = KILN_HOOK_NEWEST_FIRST;
    return order;
}

bool reads_registers(std::string_view mod, std::string_view call) {
    for (const RegisterReader& r : kRegisterReaders)
        if (r.mod == mod && r.call == call) return true;
    return false;
}

std::string label_of(const std::string& mod_id) { return "greeneye:" + (mod_id.empty() ? std::string("loader") : mod_id); }
}  // namespace

const char* whole_reason(const names::Table& names, uintptr_t callee) {
    if (!callee || !names.own(callee)) return "Kiln lists no function there";
    for (const std::string_view id : kWhole)
        if (names.address_of(id) == callee) return nullptr;
    return "the function is not on the list of those a hook may replace the call for";
}

KilnResult Placer::place_call(KilnOwner owner, const std::string& mod_id, const Spot& spot, void* fn, void** original,
                              Chained* out) {
    const names::Table* names = kiln_.names;
    const char* name = names ? names->call_at(spot.site) : nullptr;
    if (!name) return out->why = "Kiln names no call here", KILN_ERR_NOT_FOUND;
    const KilnGateFunctionsApi* gf = kiln_.gf;
    if (!gf || gf->header.size < offsetof(KilnGateFunctionsApi, find_call) + sizeof(gf->find_call) || !gf->wrap_call ||
        !gf->find_call || !gf->unsubscribe)
        return out->why = "this Kiln has no wrapper for a single call", KILN_ERR_UNAVAILABLE;

    const std::string call = name;
    KilnGameCallPointInfo info{};
    info.size = sizeof info;
    if (gf->find_call(str(call), &info) != KILN_OK)
        return out->why = "Kiln does not know its call " + call, KILN_ERR_NOT_FOUND;
    if (!info.available)
        return out->why = "Kiln's " + call + " is not available: " + std::string(info.reason, strnlen(info.reason, sizeof info.reason)),
               KILN_ERR_UNAVAILABLE;
    // The name is looked up by a symbol, so it is checked before anything is touched: Kiln's callee has to be the very function
    // the mod's call goes to (by address: folded functions share one, a stub of the linker is followed).
    const std::string callee(info.callee, strnlen(info.callee, sizeof info.callee));
    const names::Function* theirs = names->at(spot.target);
    if (!theirs || theirs != names->own(names->address_of(callee)))
        return out->why = "Kiln's " + call + " is a call of another function", KILN_ERR_UNAVAILABLE;

    const std::string label = label_of(mod_id) + " " + call;
    const KilnHookOrder order = link_order(reads_registers(mod_id, call) ? INT32_MAX : 1, label);
    const KilnResult rc = gf->wrap_call(owner, str(call), &order, fn, original, &out->handle);
    if (rc == KILN_OK) {
        // The names came with the adapter, and a later Kiln may give this one to another call of the same function: then the
        // game's own bytes are still here. A Kiln that cannot say is believed.
        if (state_at(spot.site, 5) == KILN_CODE_ORIGINAL) {
            gf->unsubscribe(out->handle);
            out->handle = 0;
            return out->why = "Kiln's " + call + " is a call at another place", KILN_ERR_UNAVAILABLE;
        }
        return out->route = record::Route::Call, KILN_OK;
    }
    if (rc == KILN_ERR_REVOKED) return out->why = kRevoked, rc;
    // the reason may have come up only now
    out->why = "Kiln's wrap_call refused " + call;
    info = {};
    info.size = sizeof info;
    if (gf->find_call(str(call), &info) == KILN_OK && info.reason[0])
        out->why += ": " + std::string(info.reason, strnlen(info.reason, sizeof info.reason));
    return rc;
}

// The tries for a write Kiln could not check (a thread stood in the bytes, or one could not be read).
constexpr int kTries = 5;

int Placer::state_at(uintptr_t at, size_t n) const {
    const KilnHooksApi* h = kiln_.hooks;
    uint32_t state = 0;
    uint64_t generation = 0;
    const bool told = h && h->header.size >= offsetof(KilnHooksApi, code_state) + sizeof(h->code_state) && h->code_state &&
                      h->code_state(at, n, &state, &generation) == KILN_OK;
    return told ? static_cast<int>(state) : -1;
}

bool Placer::kilns(uintptr_t at, size_t n) const { return state_at(at, n) == KILN_CODE_MANAGED; }

KilnResult Placer::place_brought(KilnOwner owner, const Spot& spot, const KilnHookOrder& order, bool listed, void* fn,
                                 void** original, Chained* out) {
    const KilnHooksApi* h = kiln_.hooks;
    if (h->header.size < offsetof(KilnHooksApi, last_refusal) + sizeof(h->last_refusal) || !h->raw_detour_ex || !h->last_refusal)
        return out->why = "brings its own first instructions, and this Kiln does not take them", KILN_ERR_UNAVAILABLE;
    // A function Kiln already hooks keeps its own instructions, and so does one that has any jump on it under Greeneye's own
    // hooks: the call goes on through the hook that is there.
    const bool hooked = kilns(spot.target, spot.replaced);
    KilnResult rc = KILN_OK;
    for (int i = 0; i < kTries; ++i) {
        rc = h->raw_detour_ex(owner, spot.target, &order, fn, original, spot.prologue.data(), spot.prologue.size(), spot.replaced,
                              &out->handle);
        if (static_cast<int>(rc) != KILN_HOOKS_ERR_UNCHECKED || i + 1 == kTries) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1 << i));
    }
    if (rc == KILN_OK) {
        out->route = record::Route::Link;
        out->why = hooked   ? "a hook of Kiln is on this function already, so the mod's own first instructions are not run"
                   : listed ? "brings its own first instructions, which a wrapper does not take"
                            : "Kiln lists no function here";
        return rc;
    }
    if (rc == KILN_ERR_REVOKED) return out->why = kRevoked, rc;
    char said[256] = {};
    size_t length = 0;
    out->why = "brings its own first instructions, and kiln.hooks refused them";
    const KilnResult told = h->last_refusal(said, sizeof said, &length);
    if ((told == KILN_OK || told == KILN_ERR_BUFFER_TOO_SMALL) && said[0])
        out->why += ": " + std::string(said, strnlen(said, sizeof said));
    return rc;
}

KilnResult Placer::place(KilnOwner owner, const std::string& mod_id, const Spot& spot, void* fn, void** original, Chained* out) {
    *out = Chained{};
    if (spot.site) return place_call(owner, mod_id, spot, fn, original, out);
    const KilnHooksApi* h = kiln_.hooks;
    out->why = "kiln.hooks v2 is not available";
    if (!h || !h->raw_detour) return KILN_ERR_UNAVAILABLE;

    if (spot.module)  // another DLL: opened (Kiln keeps the list), then a link like any other
        if (const char* why = open_module(h, owner, spot)) return out->why = why, KILN_ERR_UNAVAILABLE;

    const names::Function* f = !spot.module && kiln_.names ? kiln_.names->own(spot.target) : nullptr;
    std::string label = label_of(mod_id);
    if (f) label += " " + f->id;
    // 1 as every hosted engine's mod links: before Kiln's own (0), and the newest first. A redirected call's detour ran at the
    // call, before anything at the function's start, whichever mod came first: it stays in front of those.
    const KilnHookOrder order = link_order(spot.call ? 2 : 1, label);

    const char* why = "";
    if (!chain_room(h, spot.target, &why)) return out->why = why, KILN_ERR_UNAVAILABLE;
    if (!spot.prologue.empty()) return place_brought(owner, spot, order, f != nullptr, fn, original, out);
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
    if (c.route == record::Route::Wrap || c.route == record::Route::Call) {
        if (kiln_.gf && kiln_.gf->unsubscribe) kiln_.gf->unsubscribe(c.handle);
    } else if (c.route != record::Route::Refused && kiln_.hooks && kiln_.hooks->revoke) {
        kiln_.hooks->revoke(c.handle);
    }
}

}  // namespace kgreeneye::place
