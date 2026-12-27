// SPDX-License-Identifier: MIT
// For the server lab: a native mod that Kiln itself reloads ("reload": true) while Greeneye's mods run. It stands on two
// places they stand on too: world.observerList (Town Portals; the game runs it every step) and the gravity system's one call of
// players.terminalFallSpeed (Air Time). It changes nothing in the game; it counts, per generation, and says the counts once
// a second. It also publishes a service of its own, which nobody asks for until "look". Files in its folder:
//   fail     the start fails after everything is registered
//   decline  it refuses to go
//   quiet    the start doesn't publish the service again
//   nest     two threads for 20 s: one holds a lease nearly all the time and takes a second one inside it whenever the
//            other thread is refused, which is while Kiln closes the mod for a reload
//   look     ask Kiln for the service, call it and say what it answers
//   shroud   say which kinds of Shroud the game takes for cleared, at every change (stays until the file is gone); there at
//            the start, it also says when the game checks a save it read and when it makes a world's Shroud map
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <string_view>
#include <thread>

#include <windows.h>

#include "game_functions/players.g.h"
#include "game_functions/saves.g.h"
#include "game_functions/world.g.h"
#include "kiln_native.h"

namespace {
namespace gf = kiln::gate::functions;
using FallCall = gf::players::gravity::call_terminalSpeed;

struct Counts {
    std::atomic<unsigned> steps[64], list[64], fall[64];
    std::atomic<unsigned> held, closed, inner_yes, inner_no;  // nest: leases held, closings met inside one, second leases
};
const KilnNativeContext* g_ctx = nullptr;
Counts* g_counts = nullptr;
unsigned g_slot = 0;
std::filesystem::path g_folder;
void* (*g_list)(void*, void*, uint8_t) = nullptr;
float (*g_fall)(void*) = nullptr;

// The service: a table per DLL copy, so its answer names the copy that is asked.
constexpr const char* kService = "lab.reload.generation";
struct Service {
    KilnServiceHeader header;
    uint32_t(KILN_CALL* generation)(void);
};
uint32_t KILN_CALL TellGeneration() { return g_ctx->generation; }
Service g_service{};

void say(const char* text) { g_ctx->api->log(g_ctx->owner, KILN_LOG_INFO, KilnStr{text, std::strlen(text)}); }

void* OnList(void* block, void* storage, uint8_t simd) {
    {
        const kiln::NativeLease lease(g_ctx);
        if (lease) g_counts->list[g_slot].fetch_add(1, std::memory_order_relaxed);
    }
    return g_list(block, storage, simd);
}
float OnFall(void* actor) {
    {
        const kiln::NativeLease lease(g_ctx);
        if (lease) g_counts->fall[g_slot].fetch_add(1, std::memory_order_relaxed);
    }
    return g_fall(actor);
}
bool asked(const char* what) {
    std::error_code ec;
    return std::filesystem::exists(g_folder / what, ec);
}
bool asked_once(const char* what) {
    std::error_code ec;
    return std::filesystem::remove(g_folder / what, ec);
}

void look() {
    const auto* found = static_cast<const Service*>(g_ctx->api->service(KilnStr{kService, std::strlen(kService)}, 1));
    char line[160];
    if (found)
        std::snprintf(line, sizeof line, "lab-reload look: the service has version %u and says generation %u; asked from generation %u",
                      found->header.version, found->generation(), g_ctx->generation);
    else
        std::snprintf(line, sizeof line, "lab-reload look: no such service; asked from generation %u", g_ctx->generation);
    say(line);
}

// The game's own result of its last Shroud update: one bit per kind, in the world's mapping. Between two steps nothing
// runs that changes it. The place is the one Deshrouded 1.1.0 reads (src/cleared.h, MIT, Copyright (c) 2026 Greeneye0).
void shroud() {
    static uint64_t last[4];
    static bool said = false;
    const uintptr_t world = g_ctx->api->server_world();
    if (!world) return;
    uintptr_t map = g_ctx->api->singleton(world, KilnStr{"FogVoxelMapping", 15});
    if (!map) map = g_ctx->api->singleton(world, KilnStr{"keen::FogVoxelMapping", 21});
    if (!map) return;
    uint64_t now[4];
    std::memcpy(now, reinterpret_cast<const void*>(map + 0x560), sizeof now);
    if (said && !std::memcmp(now, last, sizeof now)) return;
    std::memcpy(last, now, sizeof now);
    said = true;
    std::string line = "lab-reload shroud: cleared kinds [";
    for (unsigned kind = 0; kind < 256; ++kind)
        if (now[kind / 64] >> (kind % 64) & 1) line += " " + std::to_string(kind);
    say((line + " ]").c_str());
}

// Which save the game reads, and whether that is before or after it made the world's Shroud map.
void* (*g_check)(void*) = nullptr;
void (*g_made)(void*) = nullptr;
void* OnCheck(void* bytes) {
    void* header = g_check(bytes);
    if (const kiln::NativeLease lease(g_ctx); lease && header) {
        const auto* at = static_cast<const char*>(header);
        uint32_t size = 0, table = 0;
        std::memcpy(&size, at + 8, 4), std::memcpy(&table, at + 0x28, 4);
        const char* what = "?";
        if (uint64_t{table} + 0x28 < size && size < 1u << 30) {
            const std::string_view names(at + 0x28 + table, size - table - 0x28);
            what = names.find("world_metadata") != names.npos ? "a world" : "no world";
        }
        char line[128];
        std::snprintf(line, sizeof line, "lab-reload save checked: %s, %u bytes, thread %lu", what, size, GetCurrentThreadId());
        say(line);
    }
    return header;
}
void OnMade(void* map) {
    if (const kiln::NativeLease lease(g_ctx); lease) say("lab-reload mapping made");
    g_made(map);
}

// Started by one generation and ended by it: a copy of the DLL stays loaded, so a late thread runs on valid code.
void nest() {
    using namespace std::chrono_literals;
    static std::atomic<bool> refused;  // the other thread's newest answer
    static std::atomic<bool> over;
    over = false;
    const auto end = std::chrono::steady_clock::now() + 20s;
    std::thread([end] {
        while (!over && std::chrono::steady_clock::now() < end) {
            refused = !g_ctx->enter(g_ctx->token);
            g_ctx->leave();
            std::this_thread::yield();
        }
    }).detach();
    std::thread([end] {
        unsigned idle = 0;
        while (idle < 500 && std::chrono::steady_clock::now() < end) {
            if (g_ctx->enter(g_ctx->token)) {
                idle = 0;
                g_counts->held.fetch_add(1);
                refused = false;
                for (const auto until = std::chrono::steady_clock::now() + 8ms; std::chrono::steady_clock::now() < until;) {
                    if (!refused) {
                        std::this_thread::yield();
                        continue;
                    }
                    g_counts->closed.fetch_add(1);
                    (g_ctx->enter(g_ctx->token) ? g_counts->inner_yes : g_counts->inner_no).fetch_add(1);
                    g_ctx->leave();
                    break;
                }
            } else {
                ++idle;
            }
            g_ctx->leave();
            std::this_thread::sleep_for(1ms);
        }
        over = true;
    }).detach();
}
void KILN_CALL OnStep(const KilnTickInfo*, void*) {
    const kiln::NativeLease lease(g_ctx);
    if (!lease) return;
    const unsigned n = g_counts->steps[g_slot].fetch_add(1, std::memory_order_relaxed) + 1;
    if (n % 8 == 0 && asked("shroud")) shroud();
    if (n % 24) return;
    char line[128];
    std::snprintf(line, sizeof line, "lab-reload gen %u: steps %u list %u fall %u", g_ctx->generation, n,
                  g_counts->list[g_slot].load(), g_counts->fall[g_slot].load());
    say(line);
    if (const unsigned held = g_counts->held) {
        std::snprintf(line, sizeof line, "lab-reload nest: held %u closed %u inner %u refused %u", held, g_counts->closed.load(),
                      g_counts->inner_yes.load(), g_counts->inner_no.load());
        say(line);
    }
    if (asked_once("nest")) nest();
    if (asked_once("look")) look();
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
    KilnHandle list = 0, fall = 0, step = 0;
    const KilnResult a = table->wrap(ctx->owner, gf::world::observerList::kStableId, nullptr, reinterpret_cast<void*>(&OnList),
                                     reinterpret_cast<void**>(&g_list), &list);
    const KilnResult b = FallCall::wrap(ctx->owner, nullptr, reinterpret_cast<void*>(&OnFall), reinterpret_cast<void**>(&g_fall), &fall);
    const KilnResult c = ctx->api->subscribe_tick(ctx->owner, KILN_TICK_PRE, &OnStep, nullptr, &step);
    if (asked("shroud")) {
        KilnHandle check = 0, made = 0;
        const KilnResult e = table->wrap(ctx->owner, gf::saves::checkHeader::kStableId, nullptr, reinterpret_cast<void*>(&OnCheck),
                                         reinterpret_cast<void**>(&g_check), &check);
        const KilnResult f = gf::world::shroudCreate::call_update::wrap(ctx->owner, nullptr, reinterpret_cast<void*>(&OnMade),
                                                                        reinterpret_cast<void**>(&g_made), &made);
        char text[96];
        std::snprintf(text, sizeof text, "lab-reload shroud: save check %d mapping %d", e, f);
        say(text);
    }
    g_service = {{sizeof(Service), ctx->generation}, &TellGeneration};
    const KilnResult d = asked("quiet") ? KILN_OK : ctx->api->register_service(ctx->owner, KilnStr{kService, std::strlen(kService)}, &g_service);
    char line[128];
    std::snprintf(line, sizeof line, "lab-reload start %u: function %d call %d tick %d service %d", ctx->generation, a, b, c, d);
    say(line);
    const bool ok = a == KILN_OK && b == KILN_OK && c == KILN_OK && d == KILN_OK;
    return ok && !asked("fail") ? KILN_NATIVE_INIT_OK : KILN_NATIVE_INIT_FAILED;
}
extern "C" __declspec(dllexport) int KILN_CALL kiln_mod_prepare(char* reason, size_t cap) {
    if (!asked("decline")) return 0;
    std::snprintf(reason, cap, "the lab asked it to stay");
    return 1;
}
extern "C" __declspec(dllexport) void KILN_CALL kiln_mod_ready(const KilnNativeContext*) { say("lab-reload ready"); }
extern "C" __declspec(dllexport) void KILN_CALL kiln_mod_resume(const char*) { say("lab-reload resumed"); }
