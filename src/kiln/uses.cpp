// SPDX-License-Identifier: MIT
// gate: binder raw (calls kiln.gate.functions prepare_call to record each mod's own calls; no game access of its own)
#include "kiln/uses.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "report/live.h"
#include "report/report.h"
#include "services/kiln_gate_functions.h"

namespace kgreeneye::uses {

namespace {

constexpr auto kTickBudget = std::chrono::microseconds(1000);  // spread binding across ticks past ~1 ms

struct Pending {
    std::string mod;
    std::string id;
    KilnOwner owner = 0;
    uint32_t stable_id = 0;
    uint32_t stability = 0;
    uint32_t modes = 0;
    uint32_t state = 0;
    uintptr_t expected = 0;  // address Kiln listed in info()
    bool host_only = false;  // client process, server-world-only feature: run only on subscribe_tick
};

std::mutex g_mu;
Env g_env{};
std::set<std::pair<std::string, std::string>> g_seen;  // (mod, id) already accepted or noted; survives hot reload
std::deque<Pending> g_client_q;                        // clientMain / any / render / jobWorker on client
std::deque<Pending> g_server_q;                        // serverTick on client, and everything on dedicated server
std::deque<Pending> g_host_q;                          // client process server-world-only calls (subscribe_tick only)
KilnHandle g_client_handle = 0;
KilnHandle g_server_handle = 0;
uint64_t g_epoch = 0;  // bumped by reset() so stale callbacks from earlier tests are ignored

KilnStr str(const std::string& s) { return KilnStr{s.data(), s.size()}; }

bool has_prepare_call(const KilnGateFunctionsApi* gf) {
    return gf && gf->find &&
           gf->header.size >= offsetof(KilnGateFunctionsApi, prepare_call) + sizeof(gf->prepare_call) &&
           gf->prepare_call;
}

bool has_address(const KilnGateFunctionsApi* gf) {
    return gf && gf->header.size >= offsetof(KilnGateFunctionsApi, address) + sizeof(gf->address) && gf->address;
}

bool has_session(const KilnApi* api) {
    return api && api->size >= offsetof(KilnApi, session) + sizeof(api->session) && api->session;
}

bool has_world(const KilnApi* api) {
    return api && api->size >= offsetof(KilnApi, world) + sizeof(api->world) && api->world;
}

bool has_world_tick(const KilnApi* api) {
    return api && api->size >= offsetof(KilnApi, subscribe_world_tick) + sizeof(api->subscribe_world_tick) &&
           api->subscribe_world_tick;
}

// Joined remote client (no server world in this process): Kiln accepts serverTick prepare_call on the client world thread.
bool is_remote_client(const KilnApi* api) {
    if (has_session(api)) {
        KilnSessionInfo s{};
        s.size = sizeof s;
        if (api->session(&s) == KILN_OK) return s.state == KILN_SESSION_REMOTE;
    }
    if (has_world(api)) return api->world(KILN_WORLD_SERVER) == 0;
    return false;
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

// Record an internal-tier function without calling prepare_call: Kiln logs one info line per (mod, function) for
// non-advanced entries and has no quiet mode, so skipping ~200 internal UI/render helpers keeps kiln.log readable while
// still listing every one in greeneye-adapter.json.
void note_internal(const std::string& mod, const std::string& id, uint32_t modes, uint32_t state) {
    if ((modes & KILN_GF_MODE_CALL) == 0) {
        report::note_used({mod, id, false, "Kiln does not allow calling it"});
    } else if (state != KILN_GF_STATE_RESOLVED && state != KILN_GF_STATE_HOOKED) {
        report::note_used({mod, id, false, "unavailable in this build"});
    } else {
        report::note_used({mod, id, false, "internal function (left out of Kiln's log to keep it readable)"});
    }
}

// Runs one prepare_call outside g_mu and notes the outcome (unless `retry_later` asks to requeue it for the server tick).
void bind_one(const Env& env, const Pending& item, bool allow_wrong_thread_retry, bool* retry_later) {
    if (retry_later) *retry_later = false;
    if (item.stability == KILN_GF_STABILITY_INTERNAL) {
        note_internal(item.mod, item.id, item.modes, item.state);
        return;
    }
    const KilnGateFunctionsApi* gf = env.functions;
    uintptr_t target = 0;
    const KilnResult rc = gf->prepare_call(item.owner, item.stable_id, 0, 0, &target);
    if (rc == KILN_ERR_WRONG_THREAD && allow_wrong_thread_retry) {
        if (retry_later) *retry_later = true;
        return;
    }
    if (rc != KILN_OK) {
        report::note_used({item.mod, item.id, false, why_refused(rc)});
        return;
    }
    uintptr_t listed = item.expected;
    if (!listed && has_address(gf)) listed = gf->address(item.stable_id);
    if (!listed && gf->info) {
        KilnGameFuncInfo fresh{};
        fresh.size = sizeof fresh;
        if (gf->info(item.stable_id, &fresh) == KILN_OK) listed = fresh.address;
    }
    if (!target) {
        report::note_used({item.mod, item.id, false, "Kiln returned a null call address"});
        if (env.log) env.log(item.mod + ": prepare_call for " + item.id + " returned a null address");
        return;
    }
    if (listed && target != listed) {
        report::note_used({item.mod, item.id, false, "prepare_call target address did not match Kiln's listed address"});
        if (env.log) env.log(item.mod + ": prepare_call target for " + item.id + " did not match Kiln's listed address");
        return;
    }
    report::note_used({item.mod, item.id, true, {}});
}

void drop_handles(const KilnApi* api, KilnHandle h1, KilnHandle h2) {
    if (!api || !api->unsubscribe) return;
    if (h1) api->unsubscribe(h1);
    if (h2) api->unsubscribe(h2);
}

void KILN_CALL on_client_tick(const KilnTickInfo*, void* user) {
    try {
        const auto epoch = reinterpret_cast<uintptr_t>(user);
        const auto started = std::chrono::steady_clock::now();
        Env env{};
        {
            std::lock_guard lock(g_mu);
            if (epoch != g_epoch) return;
            env = g_env;
        }
        if (!has_prepare_call(env.functions)) return;

        const bool remote = is_remote_client(env.api);
        size_t done = 0;
        bool stop_server_q = false;
        for (;;) {
            if (done > 0 && std::chrono::steady_clock::now() - started >= kTickBudget) break;
            Pending item;
            bool from_server_q = false;
            bool has_server_sub = false;
            {
                std::lock_guard lock(g_mu);
                if (epoch != g_epoch) return;
                if (!g_client_q.empty()) {
                    item = std::move(g_client_q.front());
                    g_client_q.pop_front();
                } else if (remote && !stop_server_q && !g_server_q.empty()) {
                    item = std::move(g_server_q.front());
                    g_server_q.pop_front();
                    from_server_q = true;
                    has_server_sub = (g_server_handle != 0);
                } else {
                    break;
                }
            }
            bool retry_later = false;
            bind_one(env, item, from_server_q && has_server_sub, &retry_later);
            if (retry_later) {
                std::lock_guard lock(g_mu);
                if (epoch == g_epoch) g_server_q.push_front(std::move(item));
                stop_server_q = true;
                break;
            }
            ++done;
        }

        KilnHandle drop_c = 0, drop_s = 0;
        {
            std::lock_guard lock(g_mu);
            if (epoch != g_epoch) return;
            // On a hosting client (remote == false), the server tick handles g_server_q, so client tick can stop once
            // g_client_q is empty. On a remote client, keep going until g_server_q finishes too (unless a server world
            // appeared mid-tick and asked us to hand g_server_q back).
            if (g_client_q.empty() && (!remote || stop_server_q || g_server_q.empty())) {
                drop_c = g_client_handle;
                g_client_handle = 0;
            }
            if (g_server_q.empty() && g_host_q.empty()) {
                drop_s = g_server_handle;
                g_server_handle = 0;
            }
        }
        drop_handles(env.api, drop_c, drop_s);
    } catch (...) {
    }
}

void KILN_CALL on_server_tick(const KilnTickInfo*, void* user) {
    try {
        const auto epoch = reinterpret_cast<uintptr_t>(user);
        const auto started = std::chrono::steady_clock::now();
        Env env{};
        {
            std::lock_guard lock(g_mu);
            if (epoch != g_epoch) return;
            env = g_env;
        }
        if (!has_prepare_call(env.functions)) return;

        size_t done = 0;
        for (;;) {
            if (done > 0 && std::chrono::steady_clock::now() - started >= kTickBudget) break;
            Pending item;
            {
                std::lock_guard lock(g_mu);
                if (epoch != g_epoch) return;
                if (!g_server_q.empty()) {
                    item = std::move(g_server_q.front());
                    g_server_q.pop_front();
                } else if (!g_host_q.empty()) {
                    item = std::move(g_host_q.front());
                    g_host_q.pop_front();
                } else {
                    break;
                }
            }
            bind_one(env, item, false, nullptr);
            ++done;
        }

        KilnHandle drop_c = 0, drop_s = 0;
        {
            std::lock_guard lock(g_mu);
            if (epoch != g_epoch) return;
            if (g_server_q.empty() && g_host_q.empty()) {
                drop_s = g_server_handle;
                g_server_handle = 0;
                if (g_client_q.empty()) {
                    drop_c = g_client_handle;
                    g_client_handle = 0;
                }
            }
        }
        drop_handles(env.api, drop_c, drop_s);
    } catch (...) {
    }
}

void drain_as_failed(std::deque<Pending>& q, const char* why) {
    while (!q.empty()) {
        const Pending p = std::move(q.front());
        q.pop_front();
        if (!p.host_only) report::note_used({p.mod, p.id, false, why});
    }
}

}  // namespace

void start_calls(const Env& env, const std::vector<ModCalls>& mods) {
    try {
        if (mods.empty()) return;

        // No kiln.gate.functions service, or an older build without prepare_call: record why and subscribe to nothing.
        if (!has_prepare_call(env.functions)) {
            const char* why = !env.functions ? "kiln.gate.functions service is not available"
                                             : "this Kiln does not support prepare_call";
            for (const ModCalls& m : mods) {
                for (const std::string& id : m.ids) {
                    bool fresh = false;
                    {
                        std::lock_guard lock(g_mu);
                        fresh = g_seen.emplace(m.mod, id).second;
                    }
                    if (fresh) report::note_used({m.mod, id, false, why});
                }
            }
            return;
        }

        const KilnGateFunctionsApi* gf = env.functions;
        const uint32_t need_side = env.server ? KILN_GF_SIDE_SERVER : KILN_GF_SIDE_CLIENT;

        std::vector<Pending> add_client, add_server, add_host;
        auto consider = [&](const std::string& mod, const std::string& id, bool host_only) {
            if (mod.empty() || id.empty()) return;
            {
                std::lock_guard lock(g_mu);
                if (!g_seen.emplace(mod, id).second) return;  // already bound or noted (e.g. duplicate or hot reload)
            }
            KilnGameFuncInfo info{};
            info.size = sizeof info;
            const KilnResult rc = gf->find(str(id), &info);
            if (rc != KILN_OK) {
                if (!host_only) report::note_used({mod, id, false, "not listed by Kiln"});
                return;
            }
            if (info.side && (info.side & need_side) == 0) {
                if (!host_only) report::note_used({mod, id, false, "wrong side"});
                return;
            }
            if (!host_only && info.stability == KILN_GF_STABILITY_INTERNAL) {
                note_internal(mod, id, info.modes, info.state);
                return;
            }
            const KilnOwner owner = env.owner_of ? env.owner_of(mod) : 0;
            if (!owner) {
                if (!host_only) report::note_used({mod, id, false, "no Kiln owner for mod"});
                return;
            }
            Pending p{mod, id, owner, info.stable_id, info.stability, info.modes, info.state, info.address, host_only};
            if (host_only) {
                add_host.push_back(std::move(p));
            } else if (env.server || info.thread == KILN_GF_THREAD_SERVER_TICK) {
                add_server.push_back(std::move(p));
            } else {
                add_client.push_back(std::move(p));
            }
        };

        for (const ModCalls& m : mods) {
            for (const std::string& id : m.ids) consider(m.mod, id, false);
            if (!env.server)
                for (const std::string& id : m.host_ids) consider(m.mod, id, true);
        }

        if (add_client.empty() && add_server.empty() && add_host.empty()) return;

        bool need_client_sub = false, need_server_sub = false;
        uint64_t epoch = 0;
        {
            std::lock_guard lock(g_mu);
            g_env = env;
            epoch = g_epoch;
            for (auto& p : add_client) g_client_q.push_back(std::move(p));
            for (auto& p : add_server) g_server_q.push_back(std::move(p));
            for (auto& p : add_host) g_host_q.push_back(std::move(p));
            // On a client, subscribe_world_tick(CLIENT) also handles g_server_q when joined to a remote server
            // (where no server world exists and subscribe_tick never runs).
            need_client_sub = !env.server && !g_client_handle && (!g_client_q.empty() || !g_server_q.empty());
            need_server_sub = !g_server_handle && (!g_server_q.empty() || !g_host_q.empty());
        }

        const KilnApi* api = env.api;
        void* tag = reinterpret_cast<void*>(static_cast<uintptr_t>(epoch));
        KilnHandle ch = 0, sh = 0;
        bool c_ok = !need_client_sub, s_ok = !need_server_sub;
        if (need_client_sub && has_world_tick(api))
            c_ok = api->subscribe_world_tick(env.self, KILN_WORLD_CLIENT, KILN_TICK_PRE, &on_client_tick, tag, &ch) == KILN_OK && ch != 0;
        if (need_server_sub && api && api->subscribe_tick)
            s_ok = api->subscribe_tick(env.self, KILN_TICK_PRE, &on_server_tick, tag, &sh) == KILN_OK && sh != 0;

        KilnHandle drop_c = 0, drop_s = 0;
        std::deque<Pending> failed_q;
        {
            std::lock_guard lock(g_mu);
            if (epoch != g_epoch) {
                drop_c = ch;
                drop_s = sh;
            } else {
                if (ch) g_client_handle = ch;
                if (sh) g_server_handle = sh;
                if (!c_ok && !g_client_handle) {
                    while (!g_client_q.empty()) {
                        failed_q.push_back(std::move(g_client_q.front()));
                        g_client_q.pop_front();
                    }
                }
                if (!s_ok && !g_server_handle) {
                    // On a dedicated server, or on a client that also lacks a client world tick, server queue cannot run.
                    if (env.server || !g_client_handle) {
                        while (!g_server_q.empty()) {
                            failed_q.push_back(std::move(g_server_q.front()));
                            g_server_q.pop_front();
                        }
                    }
                    g_host_q.clear();
                }
            }
        }
        drop_handles(api, drop_c, drop_s);
        drain_as_failed(failed_q, "could not subscribe to Kiln tick");
    } catch (...) {
    }
}

void start(const Env& env, const std::vector<std::string>& mods) {
    try {
        if (mods.empty()) return;
        const nlohmann::json& knowledge = report::knowledge();
        std::vector<ModCalls> list;
        list.reserve(mods.size());
        for (const std::string& id : mods) {
            ModCalls m;
            m.mod = id;
            m.ids = report::calls_of(knowledge, id, env.server);
            if (!env.server) {
                // On a client, a mod's server-world-only calls (for single-player / co-op host) bind only if a server
                // world actually runs (subscribe_tick), never on a joined remote client.
                const std::set<std::string> client_ids(m.ids.begin(), m.ids.end());
                for (const std::string& sid : report::calls_of(knowledge, id, true))
                    if (!client_ids.count(sid)) m.host_ids.push_back(sid);
            }
            if (!m.ids.empty() || !m.host_ids.empty()) list.push_back(std::move(m));
        }
        start_calls(env, list);
    } catch (...) {
    }
}

void reset() {
    try {
        const KilnApi* api = nullptr;
        KilnHandle drop_c = 0, drop_s = 0;
        {
            std::lock_guard lock(g_mu);
            ++g_epoch;
            api = g_env.api;
            drop_c = g_client_handle;
            drop_s = g_server_handle;
            g_client_handle = 0;
            g_server_handle = 0;
            g_client_q.clear();
            g_server_q.clear();
            g_host_q.clear();
            g_seen.clear();
            g_env = {};
        }
        drop_handles(api, drop_c, drop_s);
    } catch (...) {
    }
}

}  // namespace kgreeneye::uses
