// SPDX-License-Identifier: MIT
// Used-function binding (src/kiln/uses.*) with a stand-in KilnApi and KilnGateFunctionsApi under Wine (tests/uses.sh):
// right thread (client world vs server tick vs joined remote client vs dedicated server), right owner, once, wrong side
// never asked, refusals recorded with no side effects, internal functions left out of kiln.log and recorded in the report,
// target address verification, no service / truncated service, failed mods untouched, hot reload binds nothing twice,
// time-spreading over slow prepare_call, and live report file update via report::start.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "kiln/uses.h"
#include "record.h"
#include "report/live.h"
#include "report/report.h"
#include "services/kiln_gate_functions.h"

using namespace kgreeneye;
using json = nlohmann::json;

namespace {

int g_passed = 0, g_failed = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    ok ? ++g_passed : ++g_failed;
}

// ---- Stand-in Kiln + kiln.gate.functions ----
struct FakeFunc {
    std::string id;
    uint32_t stable_id = 0;
    uint32_t side = KILN_GF_SIDE_BOTH;
    uint32_t thread = KILN_GF_THREAD_ANY;
    uint32_t stability = KILN_GF_STABILITY_SERVICE;
    uint32_t modes = KILN_GF_MODE_CALL;
    uint32_t state = KILN_GF_STATE_RESOLVED;
    uintptr_t address = 0;
    uintptr_t prepare_address = 0;  // 0: return `address`; non-zero: simulate mismatch
    KilnResult force_rc = KILN_OK;  // non-OK: force refusal in prepare_call
};

struct CallLog {
    KilnOwner owner = 0;
    uint32_t stable_id = 0;
    DWORD tid = 0;
    KilnResult rc = KILN_OK;
};

struct Sub {
    KilnHandle handle = 0;
    KilnOwner owner = 0;
    uint32_t world_kind = 0;  // KILN_WORLD_SERVER or KILN_WORLD_CLIENT
    KilnTickFn fn = nullptr;
    void* user = nullptr;
    bool active = true;
};

std::mutex g_mu;
std::vector<FakeFunc> g_funcs;
std::vector<CallLog> g_calls;
std::vector<std::string> g_logs;
std::vector<Sub> g_subs;
KilnHandle g_next_handle = 1;
uint32_t g_side = KILN_SIDE_CLIENT;
uint32_t g_session_state = KILN_SESSION_HOST;
uintptr_t g_server_world = 0x1000;
DWORD g_client_tid = 0;
DWORD g_server_tid = 0;
DWORD g_prepare_sleep_ms = 0;
std::map<std::string, KilnOwner> g_owners;

void reset_fake(uint32_t side, uint32_t session_state, uintptr_t server_world) {
    uses::reset();
    report::forget_used();
    std::lock_guard lock(g_mu);
    g_funcs.clear();
    g_calls.clear();
    g_logs.clear();
    g_subs.clear();
    g_next_handle = 1;
    g_side = side;
    g_session_state = session_state;
    g_server_world = server_world;
    g_prepare_sleep_ms = 0;
    g_owners = {{"mod-a", 101}, {"mod-b", 102}, {"failed-mod", 103}, {"air-time", 201}, {"map-teleport", 202},
                {"unlock-map-markers", 203}, {"town-portal", 204}};
}

KilnOwner fake_owner_of(const std::string& mod) {
    std::lock_guard lock(g_mu);
    auto it = g_owners.find(mod);
    return it == g_owners.end() ? 0 : it->second;
}

void fake_log(const std::string& line) {
    std::lock_guard lock(g_mu);
    g_logs.push_back(line);
}

void add_func(FakeFunc f) {
    std::lock_guard lock(g_mu);
    g_funcs.push_back(std::move(f));
}

void fill_info(const FakeFunc& f, KilnGameFuncInfo* out) {
    std::memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->stable_id = f.stable_id;
    out->side = f.side;
    out->thread = f.thread;
    out->stability = f.stability;
    out->modes = f.modes;
    out->state = f.state;
    out->address = f.address;
    std::snprintf(out->id, sizeof out->id, "%s", f.id.c_str());
}

KilnResult KILN_CALL gf_find(KilnStr id, KilnGameFuncInfo* out) {
    if (!out || out->size < sizeof(KilnGameFuncInfo) || !id.ptr) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_mu);
    const std::string key(id.ptr, id.len);
    for (const auto& f : g_funcs) {
        if (f.id == key) {
            fill_info(f, out);
            return KILN_OK;
        }
    }
    return KILN_ERR_NOT_FOUND;
}

KilnResult KILN_CALL gf_info(uint32_t stable_id, KilnGameFuncInfo* out) {
    if (!out || out->size < sizeof(KilnGameFuncInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_mu);
    for (const auto& f : g_funcs) {
        if (f.stable_id == stable_id) {
            fill_info(f, out);
            return KILN_OK;
        }
    }
    return KILN_ERR_NOT_FOUND;
}

uintptr_t KILN_CALL gf_address(uint32_t stable_id) {
    std::lock_guard lock(g_mu);
    for (const auto& f : g_funcs)
        if (f.stable_id == stable_id && (f.state == KILN_GF_STATE_RESOLVED || f.state == KILN_GF_STATE_HOOKED))
            return f.address;
    return 0;
}

KilnResult KILN_CALL gf_prepare_call(KilnOwner owner, uint32_t stable_id, int32_t below, uint32_t flags,
                                     uintptr_t* out_target) {
    if (!out_target || below != 0 || flags != 0) return KILN_ERR_INVALID_ARGUMENT;
    *out_target = 0;
    const DWORD tid = GetCurrentThreadId();
    DWORD sleep_ms = 0;
    FakeFunc f;
    bool found = false;
    uint32_t side = 0;
    uintptr_t server_world = 0;
    {
        std::lock_guard lock(g_mu);
        sleep_ms = g_prepare_sleep_ms;
        side = g_side;
        server_world = g_server_world;
        for (const auto& item : g_funcs) {
            if (item.stable_id == stable_id) {
                f = item;
                found = true;
                break;
            }
        }
    }
    if (sleep_ms) Sleep(sleep_ms);

    KilnResult rc = KILN_OK;
    if (!owner) {
        rc = KILN_ERR_REVOKED;
    } else if (!found) {
        rc = KILN_ERR_NOT_FOUND;
    } else if (f.force_rc != KILN_OK) {
        rc = f.force_rc;
    } else if ((f.modes & KILN_GF_MODE_CALL) == 0) {
        rc = KILN_GF_ERR_MODE_DENIED;
    } else if ((side == KILN_SIDE_SERVER && (f.side & KILN_GF_SIDE_SERVER) == 0) ||
               (side == KILN_SIDE_CLIENT && (f.side & KILN_GF_SIDE_CLIENT) == 0)) {
        rc = KILN_GF_ERR_WRONG_SIDE;
    } else if (f.thread == KILN_GF_THREAD_CLIENT_MAIN && tid != g_client_tid) {
        rc = KILN_ERR_WRONG_THREAD;
    } else if (f.thread == KILN_GF_THREAD_SERVER_TICK &&
               !(tid == g_server_tid || (server_world == 0 && tid == g_client_tid))) {
        rc = KILN_ERR_WRONG_THREAD;
    } else if (f.state != KILN_GF_STATE_RESOLVED && f.state != KILN_GF_STATE_HOOKED) {
        rc = KILN_ERR_UNAVAILABLE;
    } else if (!f.address) {
        rc = KILN_ERR_UNAVAILABLE;
    } else {
        *out_target = f.prepare_address ? f.prepare_address : f.address;
    }

    std::lock_guard lock(g_mu);
    g_calls.push_back({owner, stable_id, tid, rc});
    return rc;
}

KilnResult KILN_CALL api_subscribe_tick(KilnOwner owner, int32_t, KilnTickFn fn, void* user, KilnHandle* out) {
    if (!fn || !out) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_mu);
    const KilnHandle h = g_next_handle++;
    g_subs.push_back({h, owner, KILN_WORLD_SERVER, fn, user, true});
    *out = h;
    return KILN_OK;
}

KilnResult KILN_CALL api_subscribe_world_tick(KilnOwner owner, uint32_t kind, int32_t, KilnTickFn fn, void* user,
                                              KilnHandle* out) {
    if (!fn || !out) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_mu);
    const KilnHandle h = g_next_handle++;
    g_subs.push_back({h, owner, kind, fn, user, true});
    *out = h;
    return KILN_OK;
}

KilnResult KILN_CALL api_unsubscribe(KilnHandle h) {
    std::lock_guard lock(g_mu);
    for (auto& s : g_subs) {
        if (s.handle == h && s.active) {
            s.active = false;
            return KILN_OK;
        }
    }
    return KILN_ERR_NOT_FOUND;
}

uintptr_t KILN_CALL api_world(uint32_t kind) {
    std::lock_guard lock(g_mu);
    return kind == KILN_WORLD_SERVER ? g_server_world : (g_side == KILN_SIDE_CLIENT ? 0x2000 : 0);
}

KilnResult KILN_CALL api_session(KilnSessionInfo* out) {
    if (!out || out->size < sizeof(KilnSessionInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_mu);
    out->state = g_session_state;
    out->side = g_side;
    out->worlds[KILN_WORLD_SERVER] = g_server_world;
    return KILN_OK;
}

KilnStr KILN_CALL api_version() { return {"1.0.0-test", 10}; }

KilnApi make_api() {
    KilnApi api{};
    api.size = sizeof api;
    api.version = &api_version;
    api.subscribe_tick = &api_subscribe_tick;
    api.subscribe_world_tick = &api_subscribe_world_tick;
    api.unsubscribe = &api_unsubscribe;
    api.world = &api_world;
    api.session = &api_session;
    return api;
}

KilnGateFunctionsApi make_gf() {
    KilnGateFunctionsApi gf{};
    gf.header = {sizeof gf, KILN_GATE_FUNCTIONS_VERSION};
    gf.find = &gf_find;
    gf.info = &gf_info;
    gf.address = &gf_address;
    gf.prepare_call = &gf_prepare_call;
    return gf;
}

// Run one tick of `world_kind` on a dedicated Windows thread, storing its TID in `*tid_out`.
void fire_tick_on_thread(uint32_t world_kind, DWORD* tid_out) {
    struct Ctx {
        uint32_t kind;
        DWORD* tid_out;
    } ctx{world_kind, tid_out};
    HANDLE th = CreateThread(nullptr, 0, [](void* raw) -> DWORD {
        auto* c = static_cast<Ctx*>(raw);
        *c->tid_out = GetCurrentThreadId();
        std::vector<Sub> active;
        {
            std::lock_guard lock(g_mu);
            for (const auto& s : g_subs)
                if (s.active && s.world_kind == c->kind) active.push_back(s);
        }
        KilnTickInfo info{};
        info.size = sizeof info;
        info.world_kind = c->kind;
        info.step = 1;
        for (const auto& s : active) s.fn(&info, s.user);
        return 0;
    }, &ctx, 0, nullptr);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
}

size_t active_subs(uint32_t world_kind) {
    std::lock_guard lock(g_mu);
    size_t n = 0;
    for (const auto& s : g_subs) n += (s.active && s.world_kind == world_kind);
    return n;
}

size_t total_subs(uint32_t world_kind) {
    std::lock_guard lock(g_mu);
    size_t n = 0;
    for (const auto& s : g_subs) n += (s.world_kind == world_kind);
    return n;
}

const report::UsedFunction* find_used(const std::vector<report::UsedFunction>& snap, const std::string& mod,
                                      const std::string& fn) {
    for (const auto& u : snap)
        if (u.mod == mod && u.function == fn) return &u;
    return nullptr;
}

void populate_standard_catalog() {
    add_func({"ui.dispatchCommand", 101, KILN_GF_SIDE_CLIENT, KILN_GF_THREAD_CLIENT_MAIN, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14001000});
    add_func({"queries.voxelRay", 102, KILN_GF_SIDE_BOTH, KILN_GF_THREAD_SERVER_TICK, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14002000});
    add_func({"weather.sampleAt", 103, KILN_GF_SIDE_BOTH, KILN_GF_THREAD_SERVER_TICK, KILN_GF_STABILITY_ADVANCED,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14003000});
    add_func({"vfx.fxLookup", 104, KILN_GF_SIDE_CLIENT, KILN_GF_THREAD_ANY, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14004000});
    add_func({"world.readOther", 105, KILN_GF_SIDE_BOTH, KILN_GF_THREAD_JOB_WORKER, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14005000});
    add_func({"render.view", 106, KILN_GF_SIDE_CLIENT, KILN_GF_THREAD_RENDER, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14006000});
    add_func({"ui.button", 107, KILN_GF_SIDE_CLIENT, KILN_GF_THREAD_CLIENT_MAIN, KILN_GF_STABILITY_INTERNAL,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x14007000});
    add_func({"vfx.createInstance", 108, KILN_GF_SIDE_CLIENT, KILN_GF_THREAD_ANY, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER, KILN_GF_STATE_RESOLVED, 0x14008000});
    add_func({"world.broken", 109, KILN_GF_SIDE_BOTH, KILN_GF_THREAD_ANY, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_UNAVAILABLE, 0});
    add_func({"server.onlyFn", 110, KILN_GF_SIDE_SERVER, KILN_GF_THREAD_SERVER_TICK, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x1400A000});
    add_func({"world.mismatch", 111, KILN_GF_SIDE_BOTH, KILN_GF_THREAD_ANY, KILN_GF_STABILITY_SERVICE,
              KILN_GF_MODE_CALL, KILN_GF_STATE_RESOLVED, 0x1400B000, 0x1400DEAD});
    add_func({"ui.uiScopeClose", 112, KILN_GF_SIDE_CLIENT, KILN_GF_THREAD_CLIENT_MAIN, KILN_GF_STABILITY_INTERNAL,
              KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER, KILN_GF_STATE_RESOLVED, 0x1400C000});
}

// 1. Hosting client: right thread, right owner, once, wrong side never asked, internal skipped, refusal & mismatch
// recorded, failed mod untouched, hot reload binds nothing twice.
void test_hosting_client() {
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_HOST, 0x1000);
    populate_standard_catalog();
    const KilnApi api = make_api();
    const KilnGateFunctionsApi gf = make_gf();
    const uses::Env env{&api, &gf, /*self=*/1, /*server=*/false, &fake_owner_of, &fake_log};

    uses::start_calls(env, {
        {"mod-a", {"ui.dispatchCommand", "queries.voxelRay", "vfx.fxLookup", "world.readOther",
                   "render.view", "ui.button", "vfx.createInstance", "world.broken", "server.onlyFn", "world.mismatch",
                   "ui.uiScopeClose", "no.such.fn"}},
        {"mod-b", {"weather.sampleAt", "ui.dispatchCommand"}},
    });

    check(active_subs(KILN_WORLD_CLIENT) == 1 && active_subs(KILN_WORLD_SERVER) == 1,
          "hosting client subscribes to both client world tick and server tick");
    check(g_calls.empty(), "nothing prepared before the first tick");

    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    check(active_subs(KILN_WORLD_SERVER) == 1, "server tick stays for serverTick functions");
    {
        std::lock_guard lock(g_mu);
        bool all_on_client = !g_calls.empty();
        bool no_server_tick_yet = true;
        for (const auto& c : g_calls) {
            all_on_client &= (c.tid == g_client_tid);
            no_server_tick_yet &= (c.stable_id != 102 && c.stable_id != 103);
        }
        check(all_on_client && no_server_tick_yet, "clientMain/any/render/jobWorker prepared on client thread only");
    }

    fire_tick_on_thread(KILN_WORLD_SERVER, &g_server_tid);
    check(active_subs(KILN_WORLD_CLIENT) == 0 && active_subs(KILN_WORLD_SERVER) == 0,
          "both subscriptions go once nothing is left to ask");

    // Extra ticks do nothing.
    const size_t after_first = g_calls.size();
    DWORD extra_tid = 0;
    fire_tick_on_thread(KILN_WORLD_CLIENT, &extra_tid);
    fire_tick_on_thread(KILN_WORLD_SERVER, &extra_tid);
    check(g_calls.size() == after_first, "later ticks call prepare_call nothing more");

    // Check every call: right owner, right thread, once, wrong side / internal / missing / failed mod never asked.
    std::map<std::pair<KilnOwner, uint32_t>, int> counts;
    bool threads_ok = true, owners_ok = true, skipped_never_called = true;
    for (const auto& c : g_calls) {
        ++counts[{c.owner, c.stable_id}];
        owners_ok &= (c.owner == 101 || c.owner == 102);  // never adapter owner 1, never failed-mod 103, never 0
        if (c.stable_id == 102 || c.stable_id == 103) threads_ok &= (c.tid == g_server_tid);
        else threads_ok &= (c.tid == g_client_tid);
        // 107 = INTERNAL callable, 110 = server-only wrong side, 112 = INTERNAL non-call
        if (c.stable_id == 107 || c.stable_id == 110 || c.stable_id == 112) skipped_never_called = false;
    }
    bool all_once = !counts.empty();
    for (const auto& [k, n] : counts) all_once &= (n == 1);
    check(threads_ok, "every prepare_call ran on the expected thread");
    check(owners_ok, "every prepare_call used the mod's own owner (never adapter or failed mod)");
    check(all_once, "every (owner, function) prepared at most once");
    check(skipped_never_called, "wrong side and internal functions never passed to prepare_call");
    check(counts[{101, 101}] == 1 && counts[{101, 102}] == 1 && counts[{101, 104}] == 1 && counts[{101, 105}] == 1 &&
              counts[{101, 106}] == 1 && counts[{102, 103}] == 1 && counts[{102, 101}] == 1,
          "all advanced and service functions prepared");

    // Verify report snapshot records every bound, refused, mismatched, wrong-side, missing, and internal entry.
    const auto snap = report::used_snapshot();
    const auto bound_ok = [&](const char* mod, const char* fn) {
        const auto* u = find_used(snap, mod, fn);
        return u && u->bound && u->why.empty();
    };
    const auto refused_ok = [&](const char* mod, const char* fn, const char* substr) {
        const auto* u = find_used(snap, mod, fn);
        return u && !u->bound && u->why.find(substr) != std::string::npos;
    };
    check(bound_ok("mod-a", "ui.dispatchCommand") && bound_ok("mod-a", "queries.voxelRay") &&
              bound_ok("mod-a", "vfx.fxLookup") && bound_ok("mod-a", "world.readOther") &&
              bound_ok("mod-a", "render.view") && bound_ok("mod-b", "weather.sampleAt") &&
              bound_ok("mod-b", "ui.dispatchCommand"),
          "all bound functions recorded as bound");
    check(refused_ok("mod-a", "vfx.createInstance", "allow calling"), "mode-denied refusal written down");
    check(refused_ok("mod-a", "world.broken", "unavailable"), "unavailable refusal written down");
    check(refused_ok("mod-a", "server.onlyFn", "wrong side"), "wrong-side refusal written down");
    check(refused_ok("mod-a", "no.such.fn", "not listed"), "unknown function written down");
    check(refused_ok("mod-a", "world.mismatch", "address"), "address mismatch written down");
    check(refused_ok("mod-a", "ui.button", "internal"), "internal function left out of kiln.log is written down");
    check(refused_ok("mod-a", "ui.uiScopeClose", "allow calling"), "non-callable internal function notes mode denied");
    check(find_used(snap, "failed-mod", "ui.dispatchCommand") == nullptr, "failed mod has no entries");
}

// 2. Joined remote client: no server world, server tick never runs; serverTick client/both functions bind on client
// world thread, while host-only server-world calls stay unbound until a server world starts.
void test_remote_client() {
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_REMOTE, /*server_world=*/0);
    populate_standard_catalog();
    const KilnApi api = make_api();
    const KilnGateFunctionsApi gf = make_gf();
    const uses::Env env{&api, &gf, 1, false, &fake_owner_of, &fake_log};

    uses::start_calls(env, {{"mod-a", {"ui.dispatchCommand", "queries.voxelRay", "weather.sampleAt"}}});
    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);

    check(active_subs(KILN_WORLD_CLIENT) == 0 && active_subs(KILN_WORLD_SERVER) == 0,
          "remote client unsubscribes both handles once client tick binds serverTick functions");
    const auto snap = report::used_snapshot();
    check(find_used(snap, "mod-a", "ui.dispatchCommand") && find_used(snap, "mod-a", "ui.dispatchCommand")->bound &&
              find_used(snap, "mod-a", "queries.voxelRay") && find_used(snap, "mod-a", "queries.voxelRay")->bound &&
              find_used(snap, "mod-a", "weather.sampleAt") && find_used(snap, "mod-a", "weather.sampleAt")->bound,
          "remote client binds both clientMain and serverTick functions on client world thread");

    // Host-only server-world calls (e.g. map-teleport's travel.cpp): NOT bound on a joined remote client,
    // bound only when a server world actually runs (hosting client).
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_REMOTE, /*server_world=*/0);
    populate_standard_catalog();
    uses::start_calls(env, {{"map-teleport", {"ui.dispatchCommand"}, {"queries.voxelRay"}}});
    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    const auto remote_snap = report::used_snapshot();
    check(find_used(remote_snap, "map-teleport", "ui.dispatchCommand") &&
              find_used(remote_snap, "map-teleport", "ui.dispatchCommand")->bound &&
              find_used(remote_snap, "map-teleport", "queries.voxelRay") == nullptr,
          "joined remote client leaves host-only server-world calls unbound");

    // Later the player hosts a world in the same process: server tick runs and binds the host-only call.
    {
        std::lock_guard lock(g_mu);
        g_session_state = KILN_SESSION_HOST;
        g_server_world = 0x1000;
    }
    fire_tick_on_thread(KILN_WORLD_SERVER, &g_server_tid);
    const auto host_snap = report::used_snapshot();
    check(find_used(host_snap, "map-teleport", "queries.voxelRay") &&
              find_used(host_snap, "map-teleport", "queries.voxelRay")->bound && active_subs(KILN_WORLD_SERVER) == 0,
          "hosting server tick later binds host-only call and unsubscribes");

    // The mod's server part calls an internal function: written down with the rest of that part, and Kiln isn't asked.
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_HOST, 0x1000);
    populate_standard_catalog();
    uses::start_calls(env, {{"map-teleport", {"ui.dispatchCommand"}, {"ui.button"}}});
    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    const bool early = find_used(report::used_snapshot(), "map-teleport", "ui.button") != nullptr;
    fire_tick_on_thread(KILN_WORLD_SERVER, &g_server_tid);
    const auto hosted = report::used_snapshot();
    const auto* internal = find_used(hosted, "map-teleport", "ui.button");
    check(!early && internal && !internal->bound && internal->internal && g_calls.size() == 1,
          "an internal function of the hosted part is noted once a world is hosted, Kiln isn't asked");

    // The session still says joined, but a world runs here already (it started in the middle of the tick): Kiln says wrong
    // thread, and the function waits for the server tick.
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_REMOTE, /*server_world=*/0x1000);
    populate_standard_catalog();
    uses::start_calls(env, {{"mod-a", {"ui.dispatchCommand", "queries.voxelRay"}}});
    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    const auto between = report::used_snapshot();
    check(find_used(between, "mod-a", "queries.voxelRay") == nullptr && active_subs(KILN_WORLD_SERVER) == 1,
          "a serverTick function asked for on the wrong thread is no refusal, it waits");
    fire_tick_on_thread(KILN_WORLD_SERVER, &g_server_tid);
    const auto after = report::used_snapshot();
    check(find_used(after, "mod-a", "queries.voxelRay") && find_used(after, "mod-a", "queries.voxelRay")->bound &&
              active_subs(KILN_WORLD_CLIENT) == 0 && active_subs(KILN_WORLD_SERVER) == 0,
          "and the server tick binds it");
}

// 3. Dedicated server: never subscribes to client world tick, binds server functions on server tick, never asks client-only.
void test_dedicated_server() {
    reset_fake(KILN_SIDE_SERVER, KILN_SESSION_DEDICATED, 0x1000);
    populate_standard_catalog();
    const KilnApi api = make_api();
    const KilnGateFunctionsApi gf = make_gf();
    const uses::Env env{&api, &gf, 1, /*server=*/true, &fake_owner_of, &fake_log};

    uses::start_calls(env, {{"mod-a", {"queries.voxelRay", "server.onlyFn", "ui.dispatchCommand"}}});
    check(total_subs(KILN_WORLD_CLIENT) == 0 && active_subs(KILN_WORLD_SERVER) == 1,
          "dedicated server subscribes only to server tick");

    fire_tick_on_thread(KILN_WORLD_SERVER, &g_server_tid);
    check(active_subs(KILN_WORLD_SERVER) == 0, "dedicated server unsubscribes after first tick");

    bool client_fn_asked = false;
    for (const auto& c : g_calls) client_fn_asked |= (c.stable_id == 101);
    check(!client_fn_asked && g_calls.size() == 2, "dedicated server never asks for client-only function");
    const auto snap = report::used_snapshot();
    const auto* u1 = find_used(snap, "mod-a", "queries.voxelRay");
    const auto* u2 = find_used(snap, "mod-a", "server.onlyFn");
    const auto* u3 = find_used(snap, "mod-a", "ui.dispatchCommand");
    check(u1 && u1->bound && u2 && u2->bound && u3 && !u3->bound && u3->why.find("wrong side") != std::string::npos,
          "dedicated server binds server functions and notes wrong-side client function");
}

// 4. No service at all, and an older truncated service table without prepare_call.
void test_no_service() {
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_HOST, 0x1000);
    const KilnApi api = make_api();
    const uses::Env none{&api, nullptr, 1, false, &fake_owner_of, &fake_log};
    uses::start_calls(none, {{"mod-a", {"ui.dispatchCommand"}}});
    check(total_subs(KILN_WORLD_CLIENT) == 0 && total_subs(KILN_WORLD_SERVER) == 0,
          "no service subscribes to nothing");
    auto snap = report::used_snapshot();
    const auto* u = find_used(snap, "mod-a", "ui.dispatchCommand");
    check(u && !u->bound && !u->why.empty(), "no service records the reason");

    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_HOST, 0x1000);
    KilnGateFunctionsApi old_gf{};
    old_gf.header = {static_cast<uint32_t>(offsetof(KilnGateFunctionsApi, prepare_call)), KILN_GATE_FUNCTIONS_VERSION};
    old_gf.find = &gf_find;
    const uses::Env old_env{&api, &old_gf, 1, false, &fake_owner_of, &fake_log};
    uses::start_calls(old_env, {{"mod-a", {"ui.dispatchCommand"}}});
    snap = report::used_snapshot();
    u = find_used(snap, "mod-a", "ui.dispatchCommand");
    check(total_subs(KILN_WORLD_CLIENT) == 0 && u && !u->bound && !u->why.empty(),
          "truncated service without prepare_call subscribes to nothing and records reason");
}

// 5. Spreading work across ticks when prepare_call takes more than ~1 ms.
void test_spread_across_ticks() {
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_HOST, 0x1000);
    populate_standard_catalog();
    g_prepare_sleep_ms = 3;
    const KilnApi api = make_api();
    const KilnGateFunctionsApi gf = make_gf();
    const uses::Env env{&api, &gf, 1, false, &fake_owner_of, &fake_log};

    uses::start_calls(env, {{"mod-a", {"ui.dispatchCommand", "vfx.fxLookup", "world.readOther"}}});
    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    const size_t after1 = g_calls.size();
    check(after1 >= 1 && after1 < 3 && active_subs(KILN_WORLD_CLIENT) == 1,
          "slow prepare_call spreads work over more than one tick");
    for (int i = 0; i < 5 && active_subs(KILN_WORLD_CLIENT) > 0; ++i)
        fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    check(g_calls.size() == 3 && active_subs(KILN_WORLD_CLIENT) == 0,
          "all three finish over subsequent ticks and unsubscribe");
}

// 6. Real embedded knowledge + live report update (report::start rewrites greeneye-adapter.json after first tick).
void test_real_knowledge_and_live_report() {
    reset_fake(KILN_SIDE_CLIENT, KILN_SESSION_HOST, 0x1000);
    populate_standard_catalog();
    const KilnApi api = make_api();
    const KilnGateFunctionsApi gf = make_gf();
    const uses::Env env{&api, &gf, 1, false, &fake_owner_of, &fake_log};

    // Only air-time and unlock-map-markers started; town-portal failed to start (not passed to uses::start).
    uses::start(env, {"air-time", "unlock-map-markers"});

    const std::filesystem::path file = std::filesystem::current_path() / L"uses-adapter.json";
    std::error_code ec;
    std::filesystem::remove(file, ec);

    report::Source src;
    src.api = &api;
    src.file = file;
    src.server = false;
    src.adapter = "uses-test";
    src.mods = []() -> std::vector<report::Mod> {
        return {
            {"air-time", "Air Time", "1.0.3", "started", "", 1, 0},
            {"unlock-map-markers", "The Worst Map Mod", "1.5.12", "started", "", 1, 1},
            {"town-portal", "Town Portal", "1.0.5", "failed", "simulated failure", 0, -1},
        };
    };
    src.log = &fake_log;
    report::start(src);

    fire_tick_on_thread(KILN_WORLD_CLIENT, &g_client_tid);
    fire_tick_on_thread(KILN_WORLD_SERVER, &g_server_tid);

    // Wait for report::start's watcher thread to see report::used_revision() change and rewrite the file.
    json doc;
    bool updated = false;
    for (int i = 0; i < 40 && !updated; ++i) {
        Sleep(200);
        std::ifstream f(file, std::ios::binary);
        doc = json::parse(f, nullptr, false);
        if (doc.is_object() && doc.contains("mods") && doc["mods"].size() == 3) {
            const json& air = doc["mods"][0];
            for (const auto& u : air.value("usedFunctions", json::array()))
                if (u.value("function", "") == "queries.voxelRay" && u.value("bound", false)) updated = true;
        }
    }
    check(updated, "live report rewrites greeneye-adapter.json after first ticks bind used functions");
    if (doc.is_object() && doc["mods"].size() == 3) {
        const json& air = doc["mods"][0];
        const json& map = doc["mods"][1];
        const json& failed = doc["mods"][2];
        bool air_vfx = false, air_btn_internal = false, map_weather = false;
        for (const auto& u : air.value("usedFunctions", json::array())) {
            if (u.value("function", "") == "vfx.fxLookup" && u.value("bound", false)) air_vfx = true;
            if (u.value("function", "") == "ui.button" && !u.value("bound", true) &&
                u.value("why", "").find("internal") != std::string::npos)
                air_btn_internal = true;
        }
        for (const auto& u : map.value("usedFunctions", json::array()))
            if (u.value("function", "") == "weather.sampleAt" && u.value("bound", false)) map_weather = true;
        check(air_vfx && air_btn_internal && map_weather, "real knowledge binds service/advanced and notes internal");
        check(!failed.contains("usedFunctions"), "failed mod has no usedFunctions in report");
    }
    std::filesystem::remove(file, ec);
}

}  // namespace

int main() {
    test_hosting_client();
    test_remote_client();
    test_dedicated_server();
    test_no_service();
    test_spread_across_ticks();
    test_real_knowledge_and_live_report();
    std::printf("uses_test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
