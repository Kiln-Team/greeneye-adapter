// SPDX-License-Identifier: MIT
// gate: binder raw (calls kiln.gate.functions prepare_call to record each mod's own calls; no game access of its own)
#include "kiln/uses.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "report/live.h"
#include "report/report.h"
#include "services/kiln_gate_functions.h"

namespace kgreeneye::uses {

namespace {

constexpr auto kTickBudget = std::chrono::microseconds(1000);  // what is left after this waits for the next tick

// The tick a function is asked for in: Kiln takes prepare_call only on the function's own thread.
enum class When : uint8_t {
    Client,  // the client world's tick
    Server,  // the server tick; a game that joined another's world has none and asks in its client world's tick
    Hosted,  // on a client, what the mod's server part calls: once this game hosts a world
};

struct Pending {
    std::string mod, id;
    KilnOwner owner = 0;
    uint32_t stable_id = 0;
    uintptr_t listed = 0;  // the address Kiln lists for it
    When when = When::Client;
    std::string only_noted;  // not empty: Kiln isn't asked, this is why
};

std::mutex g_mu;
Env g_env{};
std::vector<Pending> g_pending;
KilnHandle g_client_tick = 0, g_server_tick = 0;

// The one place that decides which functions Kiln isn't asked for. Kiln writes a line to its log for each mod and function
// below the advanced tier, and it has no quiet way: about 200 internal functions would bury the log. They are in
// greeneye-adapter.json all the same. Once Kiln has a quiet way this function goes.
const char* only_noted(const KilnGameFuncInfo& f) {
    if (f.stability != KILN_GF_STABILITY_INTERNAL) return nullptr;
    if (!(f.modes & KILN_GF_MODE_CALL)) return "Kiln does not allow calling it";
    if (f.state != KILN_GF_STATE_RESOLVED && f.state != KILN_GF_STATE_HOOKED) return "unavailable in this build";
    return "internal function (left out of Kiln's log to keep it readable)";
}

std::string why_refused(KilnResult rc) {
    switch (static_cast<int>(rc)) {
        case KILN_GF_ERR_MODE_DENIED: return "Kiln does not allow calling it";
        case KILN_GF_ERR_WRONG_SIDE: return "wrong side";
        case KILN_GF_ERR_STABILITY_DENIED: return "stability tier not allowed for mods";
        case KILN_GF_ERR_USE_SLOW_CALL: return "Kiln uses a slow call path for it";
        case KILN_GF_ERR_FAULTED: return "the function faulted";
        case KILN_GF_ERR_INCOMPATIBLE_SIGNATURE: return "signature not callable";
        case KILN_ERR_NOT_FOUND: return "not listed by Kiln";
        case KILN_ERR_UNAVAILABLE: return "unavailable in this build";
        case KILN_ERR_WRONG_THREAD: return "wrong thread";
        case KILN_ERR_REVOKED: return "mod owner was revoked";
        case KILN_ERR_INVALID_ARGUMENT: return "rejected by Kiln";
        default: return "Kiln refused prepare_call (" + std::to_string(static_cast<int>(rc)) + ")";
    }
}

// Asks Kiln for one function in its mod's name and writes down what came of it. False: the wrong thread after all.
bool ask(const Env& env, const Pending& p) {
    if (!p.only_noted.empty()) {
        report::note_used({p.mod, p.id, false, p.only_noted, true});
        return true;
    }
    uintptr_t target = 0;
    const KilnResult rc = env.functions->prepare_call(p.owner, p.stable_id, 0, 0, &target);
    if (rc == KILN_ERR_WRONG_THREAD) return false;
    std::string why;
    if (rc != KILN_OK) {
        why = why_refused(rc);
    } else if (!target || (p.listed && target != p.listed)) {
        why = "prepare_call gave another address than Kiln lists";
        if (env.log) env.log(p.mod + ": " + p.id + ": " + why);
    }
    report::note_used({p.mod, p.id, why.empty(), why});
    return true;
}

bool waits(When a, When b) {
    return std::any_of(g_pending.begin(), g_pending.end(), [&](const Pending& p) { return p.when == a || p.when == b; });
}

// Ends the subscriptions with nothing left to do. A server tick stays for Hosted ones: it only runs while a world is hosted.
void drop_idle() {
    KilnHandle client = 0, server = 0;
    const KilnApi* api = nullptr;
    {
        std::lock_guard lock(g_mu);
        api = g_env.api;
        if (!waits(When::Client, When::Server)) client = std::exchange(g_client_tick, 0);
        if (!waits(When::Server, When::Hosted)) server = std::exchange(g_server_tick, 0);
    }
    if (client) api->unsubscribe(client);
    if (server) api->unsubscribe(server);
}

// In a tick: asks for what belongs on this thread, outside the lock, about a millisecond's worth.
void drain(bool server_tick) {
    const auto started = std::chrono::steady_clock::now();
    Env env;
    {
        std::lock_guard lock(g_mu);
        env = g_env;
    }
    bool server_too = server_tick;
    if (!server_tick) {
        KilnSessionInfo s{};
        s.size = sizeof s;
        server_too = env.api->session(&s) == KILN_OK && s.state == KILN_SESSION_REMOTE;
    }
    do {
        Pending p;
        {
            std::lock_guard lock(g_mu);
            const auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](const Pending& x) {
                return x.when == When::Client ? !server_tick : x.when == When::Server ? server_too : server_tick;
            });
            if (it == g_pending.end()) break;
            p = std::move(*it);
            g_pending.erase(it);
        }
        if (!ask(env, p)) {
            if (p.when != When::Server || server_tick) {
                report::note_used({p.mod, p.id, false, why_refused(KILN_ERR_WRONG_THREAD)});
                continue;
            }
            std::lock_guard lock(g_mu);  // a world started here in the middle of this tick: its own tick asks
            g_pending.push_back(std::move(p));
            break;
        }
    } while (std::chrono::steady_clock::now() - started < kTickBudget);
    drop_idle();
}

void KILN_CALL on_client_tick(const KilnTickInfo*, void*) {
    try {
        drain(false);
    } catch (...) {
    }
}

void KILN_CALL on_server_tick(const KilnTickInfo*, void*) {
    try {
        drain(true);
    } catch (...) {
    }
}

}  // namespace

void start_calls(const Env& env, const std::vector<ModCalls>& mods) {
    try {
        const KilnGateFunctionsApi* gf = env.functions;
        const bool can_ask = gf && gf->find &&
                             gf->header.size >= offsetof(KilnGateFunctionsApi, prepare_call) + sizeof(gf->prepare_call) &&
                             gf->prepare_call;
        std::vector<Pending> list;
        // Why `id` won't be asked for; null: it is in the list, or written down already.
        auto refusal = [&](const std::string& mod, const std::string& id, bool hosted) -> const char* {
            if (!can_ask) return "this Kiln does not take the functions a mod calls";
            KilnGameFuncInfo f{};
            f.size = sizeof f;
            if (gf->find(KilnStr{id.data(), id.size()}, &f) != KILN_OK) return "not listed by Kiln";
            if (f.side && !(f.side & (env.server ? KILN_GF_SIDE_SERVER : KILN_GF_SIDE_CLIENT))) return "wrong side";
            const char* noted = only_noted(f);
            if (noted && !hosted) {
                report::note_used({mod, id, false, noted, true});
                return nullptr;
            }
            const KilnOwner owner = env.owner_of ? env.owner_of(mod) : 0;
            if (!owner) return "no Kiln owner for the mod";
            const When when = hosted ? When::Hosted
                              : env.server || f.thread == KILN_GF_THREAD_SERVER_TICK ? When::Server
                                                                                     : When::Client;
            list.push_back({mod, id, owner, f.stable_id, f.address, when, noted ? noted : ""});
            return nullptr;
        };
        for (const ModCalls& m : mods) {
            for (const std::string& id : m.ids)
                if (const char* why = refusal(m.mod, id, false)) report::note_used({m.mod, id, false, why});
            // No row for what is refused here: on this client it may never matter.
            for (const std::string& id : m.host_ids) refusal(m.mod, id, true);
        }
        if (list.empty()) return;

        bool client = false, server = false;
        {
            std::lock_guard lock(g_mu);
            g_env = env;
            g_pending = std::move(list);
            client = !env.server && waits(When::Client, When::Server);
            server = waits(When::Server, When::Hosted);
        }
        KilnHandle c = 0, s = 0;
        const bool client_in = client && env.api->subscribe_world_tick(env.self, KILN_WORLD_CLIENT, KILN_TICK_PRE,
                                                                       &on_client_tick, nullptr, &c) == KILN_OK;
        const bool server_in = server && env.api->subscribe_tick(env.self, KILN_TICK_PRE, &on_server_tick, nullptr, &s) == KILN_OK;
        std::vector<Pending> never;
        {
            std::lock_guard lock(g_mu);
            g_client_tick = client_in ? c : 0;
            g_server_tick = server_in ? s : 0;
            std::erase_if(g_pending, [&](Pending& p) {
                const bool comes = p.when == When::Client ? client_in : p.when == When::Server ? client_in || server_in : server_in;
                if (!comes) never.push_back(std::move(p));
                return !comes;
            });
        }
        for (const Pending& p : never)
            if (p.when != When::Hosted) report::note_used({p.mod, p.id, false, "Kiln gave the adapter no tick"});
        drop_idle();  // the first tick may have run, on another thread, before its handle was known here
    } catch (...) {
    }
}

void start(const Env& env, const std::vector<std::string>& mods) {
    try {
        const nlohmann::json& knowledge = report::knowledge();
        std::vector<ModCalls> list;
        for (const std::string& id : mods) {
            ModCalls m{id, report::calls_of(knowledge, id, env.server), {}};
            if (!env.server) {
                for (std::string& fn : report::calls_of(knowledge, id, true))
                    if (std::find(m.ids.begin(), m.ids.end(), fn) == m.ids.end()) m.host_ids.push_back(std::move(fn));
            }
            list.push_back(std::move(m));
        }
        start_calls(env, list);
    } catch (...) {
    }
}

#ifdef GREENEYE_USES_TEST
void reset() {
    {
        std::lock_guard lock(g_mu);
        g_pending.clear();
    }
    drop_idle();
}
#endif

}  // namespace kgreeneye::uses
