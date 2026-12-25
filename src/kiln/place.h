// SPDX-License-Identifier: MIT
// gate: binder hooks (behaviour, D7: where a Greeneye hook sits in Kiln; no game data)
// gate: raw-function dynamic Greeneye mod detour chain placement wired into kiln.gate.functions overlap map
// Where a hook on a whole function goes in Kiln (DESIGN.md part 3): a wrapper on a function Kiln lists, else a raw link in
// kiln.hooks' chain, also for a function of another DLL. Where a redirected call goes: a wrapper on that one call when Kiln
// names it (wrap_call), and which others may become a hook on the whole function (kWhole). No Windows here: the host tests run
// it with a fake Kiln.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "kiln_api.h"
#include "kiln/names.h"
#include "kiln/wrap.h"
#include "record.h"
#include "services/kiln_hooks.h"

namespace kgreeneye::place {

// Target slots (of kiln.hooks' 512) kept for Kiln's own hooks, which are placed as the game runs: once fewer than this many
// are free, a Greeneye hook on a function no Kiln detour is on yet keeps Greeneye's own jump.
constexpr uint32_t kChainReserve = 128;

// Functions whose one call a mod may redirect and get a hook on the function instead: every mod's detour for it was read and
// does the same either way (none reads the caller's registers, no mod calls the function itself past the detour). Nobody's
// guess goes on this list. Which call is the only one is checked in the exe at start (callgraph.h). Not on it:
// render.instanceStage, which Worst Map calls itself from the detour on its call.
inline constexpr std::string_view kWhole[] = {
    "vfx.fxUpdate",             // Air Time
    "items.areaDeposit",        // Quick Deposit
    "creatureFlight.flyingStep",  // Air Time
    "rules.glideStep",          // Air Time
    "players.outsideZoneTick",  // Air Time
    "players.equipmentVisibility",  // Air Time and Town Portals: the original first, then both only add "hidden"
    "ui.mapMarkerMenu",         // Hollow Halls Progression (the map mod hooks its start)
    "world.shroudClear",        // Deshrouded
    "players.travelRefusal",    // Air Time, Deshrouded and Map Teleport: the server's one call
    "ui.menuButton",            // Hollow Halls Progression (Worst Map hooks its start)
    "render.passRecord",        // Town Portals and Worst Map
    "render.sceneMesher",       // Worst Map
    "render.brickFocus",        // Worst Map
    "render.veinProcess",       // Worst Map
    "vfx.effectTick",           // Town Portals
    "render.waterRaster",       // Town Portals
    "render.preWater",          // Town Portals
    "render.glowPre",           // Town Portals
    "render.hideThreshold",     // Town Portals
};

// Detours that read registers the game holds for the function around the call they redirect (the audit read every mod's):
// only the wrapper that runs first on a call is sure of those, so these go in front of every other wrapper there, whoever
// came first.
struct RegisterReader {
    std::string_view mod, call;
};
inline constexpr RegisterReader kRegisterReaders[] = {
    {"air-time", "players.controlLocomotion#glidingCheck"},           // r13, rbp, rdi, r15
    {"air-time", "world.actorRotation#gliderItem"},                   // rbp
    {"air-time", "visuals.animationPose#poseSubmit"},                 // rsi
    {"quick-deposit", "players.useInteraction#useEvent"},             // edi
    {"unlock-map-markers", "render.viewCulling#cameraPixelScale"},    // r15; its development build only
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
    uintptr_t site = 0;  // not 0: only the call here, by Kiln's name for it (wrap_call); `target` is the function it goes to
    // Not empty: the mod's own first instructions, more than a copy of the game's and able to run anywhere (same_code.h).
    // They do what the first `replaced` bytes of the function did; Kiln runs them behind the chain (raw_detour_ex).
    std::vector<uint8_t> prologue{};
    size_t replaced = 0;
};

// What Kiln took.
struct Chained {
    KilnHandle handle = 0;
    record::Route route = record::Route::Refused;  // Wrap, Call, Link or Foreign
    std::string why;                               // why not a better route; refused: why Kiln took none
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
    // A hook of mod `mod_id` ("": the adapter's safe point) on `spot`, `fn` its entry, as `owner`. With spot.site it is a
    // wrapper on that one call (Call) or nothing, and the caller goes on to the other ways. KILN_OK: *original (the
    // continuation) is written before the hook can be reached, *out says what it is. KILN_ERR_REVOKED: the owner was
    // revoked. Anything else: Kiln takes no hook there, out->why saying why.
    KilnResult place(KilnOwner owner, const std::string& mod_id, const Spot& spot, void* fn, void** original, Chained* out);
    void remove(const Chained& c);
    // Every byte in [at, at + n) that differs from the exe file's is a hook or patch of Kiln's. False when Kiln cannot say.
    bool kilns(uintptr_t at, size_t n) const;

private:
    int state_at(uintptr_t at, size_t n) const;  // KILN_CODE_*; -1: Kiln cannot say
    KilnResult place_call(KilnOwner owner, const std::string& mod_id, const Spot& spot, void* fn, void** original, Chained* out);
    KilnResult place_brought(KilnOwner owner, const Spot& spot, const KilnHookOrder& order, bool listed, void* fn, void** original,
                             Chained* out);

    Kiln kiln_;
};

}  // namespace kgreeneye::place
