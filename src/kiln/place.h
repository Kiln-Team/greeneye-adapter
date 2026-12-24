// SPDX-License-Identifier: MIT
// gate: binder hooks (behaviour, D7: where a Greeneye hook sits in Kiln; no game data)
// gate: raw-function dynamic Greeneye mod detour chain placement wired into kiln.gate.functions overlap map
// Where a hook on a whole function goes in Kiln (DESIGN.md part 3): a wrapper on a function Kiln lists, else a raw link in
// kiln.hooks' chain, also for a function of another DLL. Which redirected calls may become such a hook (kWhole). No Windows
// here: the host tests run it with a fake Kiln.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "kiln_api.h"
#include "kiln/names.h"
#include "kiln/wrap.h"
#include "record.h"
#include "services/kiln_hooks.h"

namespace kgreeneye::place {

// Target slots (of kiln.hooks' 512) kept for Kiln's own hooks, which are placed as the game runs: once fewer than this many
// are free, a Greeneye hook on a function no Kiln detour is on yet keeps Greeneye's own jump.
constexpr uint32_t kChainReserve = 128;

// Functions whose one call a mod may redirect and get a hook on the function instead: every mod's detour for it was read in
// the audit and does the same either way (none reads the caller's registers, no mod calls the function itself past the
// detour). Nobody's guess goes on this list. Which call is the only one is checked in the exe at start (callgraph.h).
inline constexpr std::string_view kWhole[] = {
    "vfx.fxUpdate",             // Air Time
    "items.areaDeposit",        // Quick Deposit
    "creatureFlight.flyingStep",  // Air Time
    "rules.glideStep",          // Air Time
    "players.outsideZoneTick",  // Air Time
    "players.equipmentVisibility",  // Air Time and Town Portals: the original first, then both only add "hidden"
    "ui.mapMarkerMenu",         // Hollow Halls Progression (the map mod hooks its start)
    "world.shroudClear",        // Deshrouded
};

// Why the function at `callee` is not one a redirected call may become a hook on; null: it is listed and on kWhole.
const char* whole_reason(const names::Table& names, uintptr_t callee);

// A hook's place: the function, and for another DLL its file name, load address and full path (UTF-8).
struct Spot {
    uintptr_t target = 0;
    const char* module = nullptr;  // null: the game
    uintptr_t module_base = 0;
    const char* module_path = nullptr;
    bool call = false;  // stands for the function's only call, which the mod asked for (kWhole): runs before the hooks at its start
};

// What Kiln took.
struct Chained {
    KilnHandle handle = 0;
    record::Route route = record::Route::Refused;  // Wrap, Link or Foreign
    const char* why = "";                          // why not a better route; refused: why Kiln took none. Static text.
};

struct Kiln {
    const KilnHooksApi* hooks = nullptr;
    const KilnGateFunctionsApi* gf = nullptr;
    wrap::Fn wrap = nullptr;  // wrap::find(gf)
    const names::Table* names = nullptr;
};

class Placer {
public:
    void use(const Kiln& kiln) { kiln_ = kiln; }
    // A hook of mod `mod_id` ("": the adapter's safe point) on `spot`, `fn` its entry, as `owner`. KILN_OK: *original (the
    // continuation) is written before the hook can be reached, *out says what it is. KILN_ERR_REVOKED: the owner was
    // revoked. Anything else: Kiln takes no hook there.
    KilnResult place(KilnOwner owner, const std::string& mod_id, const Spot& spot, void* fn, void** original, Chained* out);
    void remove(const Chained& c);

private:
    Kiln kiln_;
};

}  // namespace kgreeneye::place
