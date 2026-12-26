// SPDX-License-Identifier: MIT
// For the server lab: a native mod that Kiln itself reloads ("reload": true) while Greeneye's mods run. It stands on two
// places they stand on too: world.groundQuery (Town Portals, Embervale Teleport) and the gravity system's one call of
// players.terminalFallSpeed (Air Time). It changes nothing in the game; it counts, per generation, and says the counts once
// a second. A file "fail" in its folder: the start fails after everything is registered. "decline": it refuses to go.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

#include "game_functions/players.g.h"
#include "game_functions/world.g.h"
#include "kiln_native.h"

namespace {
namespace gf = kiln::gate::functions;
using FallCall = gf::players::gravity::call_terminalSpeed;

struct Counts {
    std::atomic<unsigned> steps[64], ground[64], fall[64];
};
const KilnNativeContext* g_ctx = nullptr;
Counts* g_counts = nullptr;
unsigned g_slot = 0;
std::filesystem::path g_folder;
void* (*g_ground)(void*, void*, const void*) = nullptr;
float (*g_fall)(void*) = nullptr;

void say(const char* text) { g_ctx->api->log(g_ctx->owner, KILN_LOG_INFO, KilnStr{text, std::strlen(text)}); }

void* OnGround(void* out, void* material, const void* descriptors) {
    {
        const kiln::NativeLease lease(g_ctx);
        if (lease) g_counts->ground[g_slot].fetch_add(1, std::memory_order_relaxed);
    }
    return g_ground(out, material, descriptors);
}
float OnFall(void* actor) {
    {
        const kiln::NativeLease lease(g_ctx);
        if (lease) g_counts->fall[g_slot].fetch_add(1, std::memory_order_relaxed);
    }
    return g_fall(actor);
}
void KILN_CALL OnStep(const KilnTickInfo*, void*) {
    const kiln::NativeLease lease(g_ctx);
    if (!lease) return;
    const unsigned n = g_counts->steps[g_slot].fetch_add(1, std::memory_order_relaxed) + 1;
    if (n % 24) return;
    char line[128];
    std::snprintf(line, sizeof line, "lab-reload gen %u: steps %u ground %u fall %u", g_ctx->generation, n,
                  g_counts->ground[g_slot].load(), g_counts->fall[g_slot].load());
    say(line);
}
bool asked(const char* what) {
    std::error_code ec;
    return std::filesystem::exists(g_folder / what, ec);
}
}  // namespace

extern "C" __declspec(dllexport) int KILN_CALL kiln_native_init(const KilnNativeContext* ctx) {
    if (!KILN_NATIVE_CONTEXT_HAS(ctx, keep) || !ctx->reload_enabled || !ctx->hooks_enabled) return KILN_NATIVE_INIT_UNSUPPORTED;
    g_ctx = ctx;
    g_slot = ctx->generation % 64;
    g_folder = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(ctx->directory.ptr), ctx->directory.len));
    void* kept = nullptr;
    size_t size = 0;
    if (ctx->keep("lab-reload.counts", sizeof(Counts), &kept, &size) != KILN_OK) return KILN_NATIVE_INIT_FAILED;
    g_counts = static_cast<Counts*>(kept);  // zeroed by Kiln at the first start, then the same block for every generation
    const KilnGateFunctionsApi* table = gf::bind_from(ctx->api);
    if (!table) return KILN_NATIVE_INIT_UNSUPPORTED;
    KilnHandle ground = 0, fall = 0, step = 0;
    const KilnResult a = table->wrap(ctx->owner, gf::world::groundQuery::kStableId, nullptr, reinterpret_cast<void*>(&OnGround),
                                     reinterpret_cast<void**>(&g_ground), &ground);
    const KilnResult b = FallCall::wrap(ctx->owner, nullptr, reinterpret_cast<void*>(&OnFall), reinterpret_cast<void**>(&g_fall), &fall);
    const KilnResult c = ctx->api->subscribe_tick(ctx->owner, KILN_TICK_PRE, &OnStep, nullptr, &step);
    char line[128];
    std::snprintf(line, sizeof line, "lab-reload start %u: function %d call %d tick %d", ctx->generation, a, b, c);
    say(line);
    return asked("fail") || a != KILN_OK || b != KILN_OK || c != KILN_OK ? KILN_NATIVE_INIT_FAILED : KILN_NATIVE_INIT_OK;
}
extern "C" __declspec(dllexport) int KILN_CALL kiln_mod_prepare(char* reason, size_t cap) {
    if (!asked("decline")) return 0;
    std::snprintf(reason, cap, "the lab asked it to stay");
    return 1;
}
extern "C" __declspec(dllexport) void KILN_CALL kiln_mod_ready(const KilnNativeContext*) { say("lab-reload ready"); }
extern "C" __declspec(dllexport) void KILN_CALL kiln_mod_resume(const char*) { say("lab-reload resumed"); }
