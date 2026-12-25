// SPDX-License-Identifier: MIT
#include "report.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace kgreeneye::report {

namespace {

using json = nlohmann::json;
using record::Route;

// kiln_hooks.h's KILN_CODE_ORIGINAL, _MANAGED and _FOREIGN.
constexpr int kOriginal = 0, kManaged = 1, kForeign = 2;

constexpr size_t kMaxWrites = 4096;

std::mutex g_writes_mu;
std::map<uintptr_t, std::vector<uint8_t>> g_writes;  // by address: the bytes before the first write there

// The writes that start in [lo, hi).
using Writes = std::vector<std::pair<uintptr_t, std::vector<uint8_t>>>;
Writes writes_in(uintptr_t lo, uintptr_t hi) {
    std::lock_guard lock(g_writes_mu);
    return Writes(g_writes.lower_bound(lo), g_writes.lower_bound(hi));
}

// "+0x1234" into the game's exe, "other.dll+0x1234" into another module.
std::string offset(uintptr_t at, const Env& env) {
    const uintptr_t base = env.base ? env.base(at) : env.image;
    if (!base) return "outside any module";
    char text[32];
    std::snprintf(text, sizeof text, "+0x%llx", static_cast<unsigned long long>(at - base));
    return base == env.image || !env.module ? std::string(text) : env.module(at) + text;
}

// "in <function>" for an address inside a function Kiln names, else its offset.
std::string where(uintptr_t at, const Env& env) {
    const uintptr_t start = env.start ? env.start(at) : 0;
    const std::string name = start && start != at && env.name ? env.name(start) : std::string();
    return name.empty() ? "at " + offset(at, env) : "in " + name;
}

// Where the jump at `at` leads, its bytes being `code` (n of them); 0: no jump there.
uintptr_t jump_target(uintptr_t at, const uint8_t* code, size_t n, const Env& env) {
    int32_t rel = 0;
    if (n >= 5 && (code[0] == 0xE9 || code[0] == 0xE8)) {
        std::memcpy(&rel, code + 1, 4);
        return at + 5 + static_cast<intptr_t>(rel);
    }
    if (n >= 2 && code[0] == 0xEB) return at + 2 + static_cast<intptr_t>(static_cast<int8_t>(code[1]));
    if (n >= 6 && code[0] == 0xFF && code[1] == 0x25) {  // jmp [rip+d]
        std::memcpy(&rel, code + 2, 4);
        uint64_t to = 0;
        return env.live && env.live(at + 6 + static_cast<intptr_t>(rel), &to, sizeof to) ? static_cast<uintptr_t>(to) : 0;
    }
    uint64_t to = 0;
    if (n >= 12 && code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0) {  // mov rax, imm; jmp rax
        std::memcpy(&to, code + 2, 8);
        return static_cast<uintptr_t>(to);
    }
    return 0;
}

// The module a jump leads into, through the stubs hookers put between; "": memory no module owns.
std::string behind(uintptr_t to, const Env& env) {
    for (int hop = 0; hop < 4 && to; ++hop) {
        std::string name = env.module ? env.module(to) : std::string();
        if (!name.empty()) return name;
        uint8_t code[16];
        if (!env.live || !env.live(to, code, sizeof code)) break;
        to = jump_target(to, code, sizeof code, env);
    }
    return {};
}

bool is_games(uintptr_t at, const std::vector<uint8_t>& bytes, const Env& env) {
    std::vector<uint8_t> file(bytes.size());
    return env.original && env.original(at, file.data(), file.size()) && file == bytes;
}

bool kilns_module(const std::string& name) {
    return name.size() >= 4 && (name[0] | 32) == 'k' && (name[1] | 32) == 'i' && (name[2] | 32) == 'l' && (name[3] | 32) == 'n';
}

// "before": whether the game's own code was at this place before it, and if not, what had patched it.
void before(json& row, const record::Place& p, const Env& env) {
    auto changed = [&](uintptr_t to) {
        row["before"] = "changed";
        row["changedBy"] = behind(to, env);
    };
    if (p.route == Route::Patch) {
        const auto writes = writes_in(p.at, p.at + p.bytes);
        if (writes.empty() || !env.original) return;
        for (const auto& [at, bytes] : writes)
            if (!is_games(at, bytes, env)) return void(row["before"] = "changed");
        row["before"] = "game";
        return;
    }
    // Kiln takes a call only while its bytes are the game's own (or Kiln's), and the adapter writes nothing for it: what a
    // later mod of the adapter wrote over Kiln's call says nothing about this one.
    if (p.route == Route::Call) return void(row["before"] = "game");
    // Where the adapter itself wrote: a call's operand, or the jump at a function.
    const uintptr_t at = p.call ? p.at + 1 : p.at;
    const auto writes = writes_in(at, at + 1);
    if (!writes.empty()) {
        const std::vector<uint8_t>& bytes = writes.front().second;
        if (is_games(at, bytes, env)) return void(row["before"] = "game");
        if (!env.original) return;
        if (p.call && bytes.size() == 4) {
            int32_t rel = 0;
            std::memcpy(&rel, bytes.data(), 4);
            return changed(p.at + 5 + static_cast<intptr_t>(rel));
        }
        return changed(jump_target(at, bytes.data(), bytes.size(), env));
    }
    if (!env.state) return;
    const int state = env.state(p.at, 5);
    if (state == kOriginal || state == kManaged) {
        row["before"] = "game";
    } else if (state == kForeign) {
        uint8_t code[16] = {};
        changed(env.live && env.live(p.at, code, sizeof code) ? jump_target(p.at, code, sizeof code, env) : 0);
        // Where Kiln's own jump sits now, following it leads into Kiln, not to whatever else had written there.
        if ((p.route == Route::Wrap || p.route == Route::Link) && kilns_module(row["changedBy"].get<std::string>()))
            row["changedBy"] = "";
    }
}

json place_row(const record::Place& p, const Env& env) {
    const uintptr_t function = p.function ? p.function : (p.call || p.route == Route::Patch ? 0 : p.at);
    const std::string name = function && env.name ? env.name(function) : std::string();
    json row = {{"route", record::word(p.route)}, {"offset", offset(p.at, env)}};
    if (p.call) {
        const uintptr_t start = env.start ? env.start(p.at) : 0;
        const std::string caller = start && env.name ? env.name(start) : std::string();
        row["call"] = true;
        row["where"] = caller.empty() ? "at " + offset(p.at, env)
                                      : "one call of " + (name.empty() ? std::string("a function Kiln has no name for") : name) +
                                            " in " + caller;
    } else {
        row["where"] = name.empty() ? "at " + offset(p.at, env) : name;
    }
    if (!name.empty()) row["function"] = name;
    if (!p.module.empty()) row["module"] = p.module;
    if (!p.why.empty()) row["why"] = p.why;
    row["generation"] = p.generation;
    before(row, p, env);
    return row;
}

json change_row(const record::Place& p, const Env& env) {
    json row = {{"offset", offset(p.at, env)}, {"where", where(p.at, env)}, {"bytes", p.bytes},
                {"restored", p.restored}, {"times", p.count}};
    before(row, p, env);
    return row;
}

const json* knowledge_of(const json& knowledge, const std::string& id) {
    if (!knowledge.is_array()) return nullptr;
    for (const json& doc : knowledge)
        if (doc.is_object() && doc.value("id", std::string()) == id) return &doc;
    return nullptr;
}

bool on_side(const json& row, bool server) {
    const std::string side = row.value("side", std::string("both"));
    return side == "both" || side == (server ? "server" : "client");
}

// From the knowledge file: the fields the mod writes by itself, and their short names for the log line.
void writes(json& out, const json& doc, bool server) {
    json fields = json::array(), names = json::array();
    std::set<std::string> seen;
    for (const json& feature : doc.value("features", json::array())) {
        if (!on_side(feature, server)) continue;
        for (const json& field : feature.value("fields", json::array())) {
            const std::string ref = field.value("ref", std::string());
            if (field.value("how", std::string()) != "writes in place" || !seen.insert(ref).second) continue;
            fields.push_back({{"ref", ref}, {"for", feature.value("what", std::string())}});
        }
    }
    seen.clear();
    for (const json& w : doc.value("writes", json::array()))
        if (on_side(w, server) && seen.insert(w.value("name", std::string())).second) names.push_back(w.value("name", std::string()));
    out["writesInPlace"] = std::move(fields);
    out["writes"] = std::move(names);
}

// A count and its word: "1 function", "2 functions".
std::string count(size_t n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); }

std::string list(const std::vector<std::string>& items, const char* last) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) out += (i == 0 ? "" : i + 1 == items.size() ? last : ", ") + items[i];
    return out;
}

json mod_row(const Header& header, const Mod& mod, const record::Snapshot& record, const json& knowledge, const Env& env) {
    json out = {{"id", mod.id}, {"name", mod.name}, {"version", mod.version}, {"status", mod.status}};
    if (!mod.reason.empty()) out["reason"] = mod.reason;
    if (mod.generation) out["generation"] = mod.generation;

    json places = json::array(), changes = json::array(), missing = json::array(), notes = json::array();
    for (const record::Place& p : record.places) {
        if (p.mod != mod.id) continue;
        // What a generation before the running one hooked and it did not take again passes through since the reload.
        if (p.route == Route::Patch) changes.push_back(change_row(p, env));
        else if (p.generation >= mod.generation) places.push_back(place_row(p, env));
    }
    size_t found = 0;
    for (const record::Lookup& l : record.lookups) {
        if (l.mod != mod.id) continue;
        if (l.at) ++found;
        else missing.push_back({{"pattern", l.pattern}, {"times", l.count}});
    }
    std::set<std::string> calls;  // functions Kiln names among the calls the mod read out of the code
    for (const record::CallRead& c : record.calls) {
        if (c.mod != mod.id || !env.name) continue;
        if (std::string name = env.name(c.function); !name.empty()) calls.insert(std::move(name));
    }
    for (const record::Note& n : record.notes)
        if (n.mod == mod.id) notes.push_back(n.text);
    out["places"] = std::move(places);
    out["codeChanges"] = std::move(changes);
    out["found"] = found;
    out["notFound"] = std::move(missing);
    if (!calls.empty()) out["readCalls"] = calls;
    if (!notes.empty()) out["notes"] = std::move(notes);

    if (const json* doc = knowledge_of(knowledge, mod.id)) {
        const std::string read = doc->value("version", std::string());
        out["readVersion"] = read;
        out["sameVersion"] = read == mod.version;
        writes(out, *doc, header.server);
    }
    return out;
}

}  // namespace

void wrote(uintptr_t at, const uint8_t* before_bytes, size_t n) {
    if (!before_bytes || !n || n > 4096) return;
    try {
        std::lock_guard lock(g_writes_mu);
        if (g_writes.size() < kMaxWrites) g_writes.try_emplace(at, before_bytes, before_bytes + n);
    } catch (...) {
    }
}

void forget_writes() {
    std::lock_guard lock(g_writes_mu);
    g_writes.clear();
}

json build(const Header& header, const std::vector<Mod>& mods, const record::Snapshot& record, const json& knowledge,
           const Env& env) {
    json rows = json::array();
    for (const Mod& mod : mods) rows.push_back(mod_row(header, mod, record, knowledge, env));
    json doc = {{"format", 1},
                {"adapter", header.adapter},
                {"kiln", header.kiln},
                {"game", {{"exe", header.exe}, {"verified", header.verified}}},
                {"side", header.server ? "server" : "client"},
                {"steppedAside", false},
                {"updatedUnixMs", header.now},
                {"mods", std::move(rows)}};
    if (record.dropped) doc["notKept"] = record.dropped;
    return doc;
}

std::vector<std::string> in_place(const json& knowledge, const std::string& id, bool server) {
    std::vector<std::string> refs;
    if (const json* doc = knowledge_of(knowledge, id))
        for (const json& x : doc->value("inPlace", json::array()))
            if (const std::string side = x.value("side", std::string()); side == "both" || side == (server ? "server" : "client"))
                refs.push_back(x.value("ref", std::string()));
    return refs;
}

std::string declare_in_place(const KilnGateApi& gate, KilnOwner owner, const std::vector<std::string>& refs) {
    std::string refused;
    for (const std::string& ref : refs)
        if (const KilnResult rc = gate.declare_in_place(owner, KilnStr{ref.data(), ref.size()}); rc != KILN_OK)
            refused += (refused.empty() ? "" : ", ") + ref + " (" + std::to_string(static_cast<int>(rc)) + ")";
    return refused.empty() ? refused : "Kiln did not take its own writes of " + refused;
}

std::string line(const json& mod) {
    size_t all = 0, named = 0, functions = 0, hooks = 0, calls = 0, jumps = 0, refused = 0;
    for (const json& p : mod.value("places", json::array())) {
        const std::string route = p.value("route", std::string());
        if (route == "refused") {
            ++refused;
            continue;
        }
        ++all;
        if (!p.contains("function")) continue;
        ++named;
        if (p.value("call", false)) ++calls;
        else if (route == "function") ++functions;
        else if (route == "own jump") ++jumps;
        else ++hooks;
    }
    std::string text = mod.value("name", std::string()) + " " + mod.value("version", std::string()) + ": " +
                       std::to_string(named) + " of " + count(all, "place") + " by Kiln name";
    std::vector<std::string> kinds;
    if (functions) kinds.push_back(count(functions, "function"));
    if (hooks) kinds.push_back(count(hooks, "hook"));
    if (calls) kinds.push_back(count(calls, "single call"));
    if (jumps) kinds.push_back(count(jumps, "own jump"));
    if (!kinds.empty()) text += " (" + list(kinds, ", ") + ")";
    if (const size_t n = mod.value("codeChanges", json::array()).size())
        text += "; " + std::to_string(n) + (n == 1 ? " code patch" : " code patches");
    if (refused) text += "; " + std::to_string(refused) + " refused";
    if (std::vector<std::string> names = mod.value("writes", std::vector<std::string>()); !names.empty())
        text += (mod.value("sameVersion", false) ? "; writes " : "; version " + mod.value("readVersion", std::string()) + " writes ") +
                list(names, " and ") + " itself";
    return text;
}

}  // namespace kgreeneye::report
