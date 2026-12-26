// SPDX-License-Identifier: MIT
// Greeneye Adapter: hosts the Greeneye mods in kiln-greeneye's place (native.json "hosts"): finds them, takes Greeneye Loader's
// per-process claim and starts them (phase boot: after Kiln's services and plugins, before the game's entry point, the moment Greeneye's own loader starts them too).
// From kiln-greeneye's plugin.cpp (Kiln, MIT). Same profile rules, folders, log file and status file as kiln-greeneye, so
// that a player can swap one for the other.
#include <windows.h>
#include <share.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "chat/lines.h"
#include "compat/compat.h"
#include "compat/game_functions_compat.h"
#include "compat/gate_owner.h"
#include "compat/start_guard.h"
#include "host/bridge.h"
#include "host/greeneye_internal.h"
#include "host/greeneye_json.h"
#include "imports/bind.h"
#include "input/keys.h"
#include "input/state.h"
#include "kiln/names.h"
#include "kiln/place.h"
#include "kiln/uses.h"
#include "kiln_greeneye.h"
#include "kiln_hook.hpp"
#include "kiln_native.h"
#include "record.h"
#include "report/live.h"
#include "services/kiln_ui.h"
#include "services/kiln_ui_widgets.h"

namespace kgreeneye {
namespace {
namespace fs = std::filesystem;
using kcompat::path_utf8;
using kcompat::to_utf8;
using kcompat::to_wide;

kcompat::Host H{nullptr, 0, "greeneye"};
uint32_t g_side = KILN_SIDE_SERVER;
bool g_hot = false;
fs::path g_state;
bool g_host = false;  // Kiln chose this mod to host the Greeneye mods; kiln-greeneye has stood aside
std::string g_idle;   // why the adapter starts nothing; empty = it runs the mods

std::mutex g_file_mu;
FILE* g_file = nullptr;  // logs/greeneye-loader.log, as Greeneye Loader and kiln-greeneye write it
fs::path g_log_file;     // its path; empty = it could not be rolled over and grows until the next start

std::mutex g_mod_ids_mu;
std::vector<std::string> g_mod_ids;  // by ModInfo.index

struct Entry {
    std::string id, manifest_id, name, version, side, origin, status, reason;
    int api = 1;
    fs::path dir, dll;
};
std::vector<Entry> g_entries;

// ---- owners in Kiln's Gate ----
const KilnGateFunctionsApi* g_gf = nullptr;
const KilnHooksApi* g_hooks = nullptr;
std::mutex g_gate_mu;
std::map<std::string, KilnOwner> g_gate_owners;  // mod id -> "greeneye:<id>"

KilnOwner gate_owner_of(const std::string& id) {
    std::lock_guard lock(g_gate_mu);
    auto it = g_gate_owners.find(id);
    if (it == g_gate_owners.end()) it = g_gate_owners.emplace(id, kcompat::gate::sub_owner(H.api, H.owner, "greeneye", id)).first;
    return it->second;
}

// Bytes of the game's code that `id` or the adapter for it wrote, as `id`'s in the Gate. The owner they are noted for; 0: none.
KilnOwner note_code(const std::string& id, uintptr_t at, const uint8_t* before, const uint8_t* after, size_t n, const char* source) {
    static const KilnHooksApi* const hooks = kcompat::gate::hooks_with_note(H.api);
    const KilnOwner o = hooks ? gate_owner_of(id) : 0;
    if (o) kcompat::gate::note_write(hooks, o, at, before, after, n, KILN_GATE_REMOVAL_KEEP, source);
    return o;
}

place::Placer g_placer;  // hooks and wraps, over kiln/place.h

KilnResult chain_place(const std::string& id, const place::Spot& spot, void* fn, void** original, place::Chained* out) {
    const KilnOwner owner = id.empty() ? 0 : gate_owner_of(id);
    return g_placer.place(owner ? owner : H.owner, id, spot, fn, original, out);
}
void chain_remove(const place::Chained& link) { g_placer.remove(link); }
bool chain_kilns(uintptr_t at, size_t n) { return g_placer.kilns(at, n); }
const hot::ChainFns g_chain_fns{&chain_place, &chain_remove, &chain_kilns};

// One generation's own owner (bridge.h): the sub-owner's name, but its own lifetime.
KilnOwner generation_owner(const std::string& id) { return kcompat::gate::plain_owner(H.api, "greeneye", id); }

bridge::IdleRevokes g_idle_revokes;
void retry_idle() { g_idle_revokes.retry(H.owner); }

const char* revoke_generation(KilnOwner owner, const void* successor, bool direct) {
    const KilnHooksApi* hooks =
        g_hooks && g_hooks->header.size >= offsetof(KilnHooksApi, revoke_owner) + sizeof(g_hooks->revoke_owner) ? g_hooks : nullptr;
    if (successor) {
        KilnOwner next = 0;
        hot::OwnerOfToken(successor, &next, &generation_owner);  // before the old one goes: Kiln then sees a reload, not an unload
    }
    switch (bridge::release(H.api, hooks, H.owner, owner, direct, &g_idle_revokes)) {
        case bridge::Revoked::now: return "its Kiln owner was revoked";
        case bridge::Revoked::at_tick: return "its hooks were removed; its Kiln owner is revoked at Kiln's next tick";
        case bridge::Revoked::kept: return "its hooks were removed; its Kiln owner could not be handed to Kiln's tick and stays";
        case bridge::Revoked::none: break;
    }
    return "its Kiln owner stays (no Kiln API)";
}

bool kiln_code(uintptr_t at, void* out, size_t n) { return g_hooks->read_original(at, out, n) == KILN_OK; }
bool (*kiln_code_reader())(uintptr_t, void*, size_t) {
    const KilnHooksApi* h = g_hooks;
    return h && h->header.size >= offsetof(KilnHooksApi, read_original) + sizeof(void*) && h->read_original ? &kiln_code : nullptr;
}

// ---- log and status ----
// A long session keeps its last 10 to 20 MB: the full file becomes greeneye-loader.old.log (Greeneye Loader 1.2.3: a server
// mod that logged every tick left 503 MB). Under g_file_mu.
void roll_log() {
    constexpr long long kFull = 10ll * 1024 * 1024;
    if (g_log_file.empty() || _ftelli64(g_file) <= kFull) return;
    const fs::path old = g_log_file.parent_path() / L"greeneye-loader.old.log";
    std::fclose(g_file);
    const bool moved = MoveFileExW(g_log_file.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    g_file = _wfsopen(g_log_file.c_str(), moved ? L"w" : L"a", _SH_DENYWR);
    if (g_file && moved) std::fputs("[log continued: the earlier part is in greeneye-loader.old.log]\n", g_file);
    if (!moved) g_log_file.clear();
}

void file_line(const std::string& text) {
    std::lock_guard lock(g_file_mu);
    if (!g_file) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g_file, "[%02d:%02d:%02d.%03d] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text.c_str());
    std::fflush(g_file);
    roll_log();
}

std::wstring with_slash(fs::path p) {
    std::wstring w = p.make_preferred().wstring();
    if (w.empty() || w.back() != L'\\') w += L'\\';
    return w;
}

void write_status() {
    using json = nlohmann::json;
    std::map<std::string, hot::ModState> live;
    if (g_idle.empty())
        for (auto& st : hot::Describe()) live[st.id] = st;
    json mods = json::array();
    size_t started = 0, failed = 0;
    for (const auto& e : g_entries) {
        started += e.status == "started";
        failed += e.status == "failed" || e.status == "rejected";
        json j = {{"id", e.id},   {"name", e.name},     {"version", e.version}, {"side", e.side},    {"api", e.api},
                  {"origin", e.origin}, {"status", e.status}, {"reason", e.reason},   {"folder", path_utf8(e.dir)}};
        if (!e.dll.empty()) j["dll"] = path_utf8(e.dll);
        if (auto it = live.find(e.id); it != live.end()) {
            j["generation"] = it->second.generation;
            j["generations"] = it->second.generations;
            j["hooks"] = it->second.hooks;
            j["chained"] = it->second.chained;
            j["hotReloadApi"] = it->second.hotApi;
        }
        mods.push_back(std::move(j));
    }
    json doc = {{"format", 1},
                {"plugin", kPluginId},
                {"version", kPluginVersion},
                {"greeneyeApi", kGreeneyeApiVersion},
                {"greeneyeLoader", kUpstreamVersion},
                {"side", g_side == KILN_SIDE_SERVER ? "server" : "client"},
                {"status", !g_idle.empty() ? "stepped aside" : started ? "running" : failed ? "failed" : "idle"},
                {"pid", static_cast<uint64_t>(GetCurrentProcessId())},
                {"started", started},
                {"failed", failed},
                {"steppedAside", !g_idle.empty()},
                {"steppedAsideReason", g_idle},
                {"hotReload", g_hot},
                {"updatedUnixMs", kcompat::unix_ms()},
                {"mods", mods}};
    // greeneye.json is what the launcher and the in-game Mods page read, and the host's to write: also when it starts nothing,
    // since kiln-greeneye has already written there that the mods are the host's. While somebody else hosts them the file is
    // theirs, and the adapter's own says why it does nothing.
    const auto file = g_state / (g_host ? L"greeneye.json" : L"greeneye-adapter.json");
    // A mod.json that is not UTF-8 must not stop the start.
    const std::string text = doc.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    if (!kcompat::write_file_atomic(file, text)) Log("cannot write %s", path_utf8(file).c_str());
}

// ---- what each mod does (imports/, report/) ----
// A mod's hook as the adapter wrote it: not a change of the mod's own, and the report keeps what was there before.
void hook_written(const std::string& id, uintptr_t at, const uint8_t* before, const uint8_t* after, size_t n,
                  const char* source) {
    patches::ours(at, n);
    report::wrote(at, before, n);
    if (const KilnOwner o = note_code(id, at, before, after, n, source))
        kcompat::gf::log_overlap_if_registered(H.api, o, g_gf, "greeneye", at, id.c_str());
}

// A change a mod made to the game's code by itself: into Kiln's Gate as the mod's, and into the record. Not into the log: a
// mod may switch the same bytes back and forth all day.
void code_changed(const std::string& id, unsigned generation, const patches::Change& c) {
    note_code(id, c.at, c.before.data(), c.after.data(), c.before.size(), "greeneye: code change");
    report::wrote(c.at, c.before.data(), c.before.size());
    record::Place p;
    p.mod = id;
    p.generation = generation;
    p.route = record::Route::Patch;
    p.at = c.at;
    p.bytes = c.before.size();
    p.restored = c.restored;
    record::placed(p);
}

bool kiln_bytes(uintptr_t at, size_t n) {
    uint32_t state = 0;
    uint64_t generation = 0;
    return g_hooks && g_hooks->header.size >= offsetof(KilnHooksApi, code_state) + sizeof(void*) && g_hooks->code_state &&
           g_hooks->code_state(at, n, &state, &generation) == KILN_OK && state == KILN_CODE_MANAGED;
}

// From here on every mod's DLL is watched (imports/bind.h).
void watch_mods() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    imports::Watch watch;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (std::memcmp(section->Name, ".text", 6) != 0) continue;
        watch.text = reinterpret_cast<uintptr_t>(base) + section->VirtualAddress;
        watch.text_size = section->Misc.VirtualSize;
        break;
    }
    watch.original = kiln_code_reader();
    watch.kilns = &kiln_bytes;
    watch.changed = &code_changed;
    watch.log = [](const std::string& line) { Log("%s", line.c_str()); };
    imports::install(watch);
}

std::vector<report::Mod> report_mods() {
    std::map<std::string, unsigned> generations;
    for (const auto& st : hot::Describe()) generations[st.id] = st.generation;
    std::lock_guard lock(g_mod_ids_mu);
    std::vector<report::Mod> out;
    for (const Entry& e : g_entries) {
        report::Mod m{e.id, e.name, e.version, e.status, e.reason};
        if (auto it = generations.find(e.id); it != generations.end()) m.generation = it->second;
        if (auto it = std::find(g_mod_ids.begin(), g_mod_ids.end(), e.id); it != g_mod_ids.end())
            m.index = static_cast<int>(it - g_mod_ids.begin());
        out.push_back(std::move(m));
    }
    return out;
}

// What this mod's own code writes of the game's things (knowledge/), said to Kiln's Gate once it has started.
void declare_writes(const std::string& id) {
    const std::vector<std::string> refs = report::in_place(report::knowledge(), id, g_side == KILN_SIDE_SERVER);
    const auto* gate = H.service<KilnGateApi>(KILN_GATE_SERVICE, KILN_GATE_VERSION);
    if (refs.empty() || !gate ||
        gate->header.size < offsetof(KilnGateApi, declare_in_place) + sizeof(gate->declare_in_place) ||
        !gate->declare_in_place)
        return;
    const KilnOwner owner = gate_owner_of(id);
    if (!owner) return;
    if (const std::string refused = report::declare_in_place(*gate, owner, refs); !refused.empty())
        Log("%s: %s", id.c_str(), refused.c_str());
}

void start_report() {
    report::Source source;
    source.api = H.api;
    source.hooks = g_hooks;
    source.file = g_state / L"greeneye-adapter.json";
    source.server = g_side == KILN_SIDE_SERVER;
    source.adapter = kPluginVersion;
    source.reloads = g_hot;
    source.mods = &report_mods;
    // kiln-greeneye writes its file again when Kiln unloads it. Nothing unloads a native mod, so each reload does it.
    source.reloaded = [] {
        write_status();
        hot::WriteHookList();
    };
    source.log = [](const std::string& line) { Log("%s", line.c_str()); };
    report::start(source);
}

// ---- finding the mods ----
// One mod folder: status "candidate", or "disabled"/"skipped"/"rejected" with a reason.
Entry read_mod(const fs::path& dir, const std::string& profile_id, bool profile_enabled, const std::string& origin) {
    Entry e;
    e.dir = dir;
    e.origin = origin;
    std::string json;
    const std::string folder = to_utf8(dir.filename().wstring());
    if (!kcompat::read_file(dir / L"mod.json", &json)) {
        e.id = e.name = profile_id.empty() ? folder : profile_id;
        e.status = "rejected";
        e.reason = "no mod.json in " + path_utf8(dir);
        return e;
    }
    e.manifest_id = JsonString(json, "id", folder);
    e.id = profile_id.empty() ? e.manifest_id : profile_id;
    e.name = JsonString(json, "name", e.id);
    e.version = JsonString(json, "version", "?");
    e.side = JsonString(json, "side", "client");
    e.api = JsonInt(json, "api", 1);
    e.dll = dir / to_wide(JsonString(json, "dll", e.manifest_id + ".dll"));
    const char* side_name = g_side == KILN_SIDE_SERVER ? "server" : "client";
    kcompat::CheckedDll checked;
    if (!profile_enabled) {
        e.status = "disabled";
        e.reason = "switched off in the profile";
    } else if (!JsonBool(json, "enabled", true)) {
        e.status = "disabled";
        e.reason = "disabled in mod.json";
    } else if (e.side != "both" && e.side != side_name) {
        e.status = "skipped";
        e.reason = e.side + " only";
    } else if (e.api > static_cast<int>(kGreeneyeApiVersion)) {
        e.status = "rejected";
        e.reason = "needs a newer Greeneye Loader (API " + std::to_string(e.api) + ", this is " + std::to_string(kGreeneyeApiVersion) + ")";
    } else if (!kcompat::exists(e.dll)) {
        e.status = "rejected";
        e.reason = "its DLL is missing (" + path_utf8(e.dll) + ")";
    } else if (!checked.open(dir, e.dll, "GreeneyeModStart")) {
        e.status = "rejected";
        e.reason = checked.error.find("GreeneyeModStart") != std::string::npos
                       ? "no GreeneyeModStart in " + path_utf8(e.dll)
                       : "DLL must stay inside the mod folder without symlinks: " + checked.error;
    } else {
        e.status = "candidate";
    }
    return e;
}

void find_mods(const kcompat::EnginePlan& plan, const fs::path& folder) {
    std::set<std::string> seen;
    for (const auto& r : plan.listed) {
        Entry e = read_mod(r.path, r.id, r.enabled, "profile");
        if (seen.insert(kcompat::lower(e.id)).second) g_entries.push_back(std::move(e));
    }
    if (!plan.read_folder || !kcompat::exists(folder)) return;
    std::vector<fs::path> dirs;
    std::error_code ec;
    for (const auto& d : fs::directory_iterator(folder, ec))
        if (d.is_directory(ec) && d.path().filename().wstring()[0] != L'.' && kcompat::contained_path(folder, d.path()))
            dirs.push_back(d.path());
    std::sort(dirs.begin(), dirs.end());
    const auto ids = kcompat::listed_ids(plan);
    for (const auto& d : dirs) {
        if (!kcompat::exists(d / L"mod.json") || !kcompat::library_copy_of(d, "greeneye", ids).empty()) continue;
        Entry e = read_mod(d, {}, true, "folder");
        if (!seen.insert(kcompat::lower(e.id)).second) {
            Log("%s: also in the profile, whose copy is used (%s skipped)", e.id.c_str(), path_utf8(d).c_str());
            continue;
        }
        g_entries.push_back(std::move(e));
    }
}

// Did Kiln choose this mod to host the Greeneye mods? Empty: yes. Two mods may ask for it (native.json "hosts"); Kiln takes one.
std::string ask_to_host() {
    if (H.api->size < offsetof(KilnApi, engine_host) + sizeof(H.api->engine_host) || !H.api->engine_host)
        return "this Kiln does not hand the Greeneye mods over to a mod";
    KilnEngineHostInfo host{};
    host.size = sizeof host;
    if (H.api->engine_host(KilnStr{"greeneye", 8}, &host) != KILN_OK) return "Kiln did not choose a mod to host the Greeneye mods";
    if (std::string_view(host.id.ptr, host.id.len) != kPluginId)
        return "another mod hosts the Greeneye mods: " + std::string(host.name.ptr, host.name.len);
    return {};
}

// Greeneye Loader's claim on this process, a named mutex: whoever finds it taken starts nothing. Kept until the process ends.
// Empty: it is ours.
std::string take_claim() {
    wchar_t name[64];
    swprintf_s(name, L"Local\\Greeneye-Loader-%lu", GetCurrentProcessId());
    HANDLE claim = CreateMutexW(nullptr, FALSE, name);
    if (!claim) return "could not take Greeneye Loader's per-process claim";
    if (GetLastError() != ERROR_ALREADY_EXISTS) return {};
    CloseHandle(claim);
    return "Greeneye Loader runs in this process and starts the Greeneye mods";
}

void KILN_CALL on_client_pre(const KilnTickInfo*, void*) { hot::PollFromKiln(); }

// Kiln calls after the game's UI frame, including in the main menu, outside its
// subscriber lock. The client's world step remains a second safe point in play.
void KILN_CALL on_ui_frame(const KilnUiScreen*, void*) {
    input::keys::step();
    hot::PollFromKiln();
}
void KILN_CALL on_client_step(const KilnTickInfo*, void*) {
    input::keys::step();
    hot::PollFromKiln();
}

void watch_frames(const KilnUiApi* ui) {
    if (!input::available() && !g_hot) return;
    KilnHandle h = 0;
    const bool frame = ui && ui->header.size >= offsetof(KilnUiApi, subscribe_ui_tick) + sizeof(ui->subscribe_ui_tick) &&
                       ui->subscribe_ui_tick && ui->subscribe_ui_tick(H.owner, &on_ui_frame, nullptr, &h) == KILN_OK;
    if (frame && !g_hot) return;
    const bool tick = H.api->subscribe_world_tick &&
                      H.api->subscribe_world_tick(H.owner, KILN_WORLD_CLIENT, KILN_TICK_PRE,
                                                  frame ? &on_client_pre : &on_client_step, nullptr, &h) == KILN_OK;
    if (g_hot)
        Log("hot reload: Kiln UI frame %s, client-world tick %s, mods can also poll",
            frame ? "subscribed" : "unavailable", tick ? "subscribed" : "unavailable");
}

void start(bool hooks) {
    const fs::path game = H.path(KILN_PATH_GAME);
    const fs::path folder = game / L"greeneye";
    g_state = H.state_dir();
    std::error_code ec;
    fs::create_directories(H.path(KILN_PATH_LOGS), ec);
    fs::create_directories(g_state, ec);

    g_idle = ask_to_host();
    g_host = g_idle.empty();
    if (g_host) g_idle = hooks ? take_claim() : "Kiln hooks nothing in this start (safe idle)";
    if (!g_idle.empty()) {
        H.logf(KILN_LOG_WARN, "Greeneye Adapter %s starts nothing: %s", kPluginVersion, g_idle.c_str());
        write_status();
        return;
    }
    const kcompat::EnginePlan plan = kcompat::plan_engine(H, "greeneye");
    find_mods(plan, folder);
    if (g_entries.empty()) {
        Log("Greeneye Adapter %s: no Greeneye mods (%s)", kPluginVersion, plan.note.c_str());
        write_status();
        start_report();  // so that no report of an earlier start stays
        return;
    }
    {
        std::lock_guard lock(g_file_mu);
        g_log_file = H.path(KILN_PATH_LOGS) / L"greeneye-loader.log";
        g_file = _wfsopen(g_log_file.c_str(), L"w", _SH_DENYWR);
    }
    // what a later copy of Greeneye Loader (1.2.4 and newer) says it leaves the mods to
    SetEnvironmentVariableA("GREENEYE_LOADER", (std::string(kUpstreamVersion) + " as " + kPluginId).c_str());
    g_hot = kcompat::exists(folder / L"hotreload.enable");
    Log("Greeneye Adapter %s (GreeneyeHost API %u, as Greeneye Loader %s) on %s: %s; %zu mod(s)%s", kPluginVersion,
        kGreeneyeApiVersion, kUpstreamVersion, g_side == KILN_SIDE_SERVER ? "the server" : "the client", plan.note.c_str(),
        g_entries.size(), g_hot ? "; hot reload on (greeneye\\hotreload.enable)" : "");

    g_hooks = kiln::hooks_v2(H.api);
    g_gf = kcompat::gf::bind(H.api);
    names::table().read(g_gf);
    if (H.api->size >= offsetof(KilnApi, symbol) + sizeof(H.api->symbol)) names::table().read_calls(g_gf, H.api->symbol);
    Log("Kiln lists %zu functions of this game by name, and %zu single calls", names::table().size(), names::table().calls());
    g_placer.use({g_hooks, g_gf, wrap::find(g_gf), &names::table()});
    const auto say = [](const std::string& line) { Log("%s", line.c_str()); };
    const KilnUiApi* ui = nullptr;
    if (g_side == KILN_SIDE_CLIENT) {
        ui = static_cast<const KilnUiApi*>(H.api->service(kcompat::kstr(KILN_UI_SERVICE), 1));
        input::use(ui, static_cast<const KilnUiWidgetsApi*>(H.api->service(kcompat::kstr(KILN_UI_WIDGETS_SERVICE), 1)));
        lines::start({H.api, g_gf, H.owner, &gate_owner_of, say});
    }
    hot::Init(g_side == KILN_SIDE_SERVER ? kGreeneyeServer : kGreeneyeClient, with_slash(game), g_hot, kiln_code_reader(),
              KILN_HOOKS_CODE_RANGE_MAX);
    hot::SetNote(&hook_written);
    if (g_hooks && g_hooks->raw_detour && g_hooks->revoke) hot::SetChain(&g_chain_fns);
    hot::SetRevoke(&revoke_generation);
    hot::SetRetry(&retry_idle);

    watch_mods();
    size_t started = 0;
    std::vector<std::string> running;
    for (auto& e : g_entries) {
        if (e.status != "candidate") {
            Log("%s %s: %s", e.name.c_str(), e.version.c_str(), e.reason.c_str());
            continue;
        }
        // Kiln's crash guard: written down until this mod's GreeneyeModStart returns, under the kind and id kiln-greeneye
        // uses, so that a mod it skips stays skipped under either host and "Try again" reaches it. It is not started.
        const kcompat::StartGuard guard(H, "greeneye", e.id, e.name, {e.dll});
        if (guard.skip()) {
            e.status = "skipped";
            e.reason = guard.reason();
            Log("%s %s: %s", e.name.c_str(), e.version.c_str(), e.reason.c_str());
            continue;
        }
        hot::ModInfo m;
        m.id = e.id;
        m.name = e.name;
        m.version = e.version;
        m.dir = with_slash(e.dir);
        m.dll = e.dll.wstring();
        {
            std::lock_guard lock(g_mod_ids_mu);
            m.index = g_mod_ids.size();
            g_mod_ids.push_back(e.id);
        }
        bool ok = false;
        const std::string line = hot::StartMod(m, &ok);
        imports::settle(m.index);  // code it opened while starting and left open
        e.status = ok ? "started" : "failed";
        if (!ok) e.reason = line;
        started += ok;
        if (ok) {
            declare_writes(e.id);
            running.push_back(e.id);
        }
        Log("%s %s (%s): %s", e.name.c_str(), e.version.c_str(), e.origin.c_str(), line.c_str());
    }
    hot::WriteHookList();
    hot::StartWatcher();
    uses::start({H.api, g_gf, H.owner, g_side == KILN_SIDE_SERVER, &gate_owner_of, say}, running);
    if (g_side == KILN_SIDE_CLIENT) watch_frames(ui);
    Log("Greeneye Adapter: %zu of %zu Greeneye mod(s) started", started, g_entries.size());
    write_status();
    start_report();
}

}  // namespace

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string s = kcompat::vformat(fmt, ap);
    va_end(ap);
    H.log(KILN_LOG_INFO, s);
    file_line(s);
}

void ModLog(size_t index, const char* line) {
    std::string id;
    {
        std::lock_guard lock(g_mod_ids_mu);
        id = index < g_mod_ids.size() ? g_mod_ids[index] : std::string("?");
    }
    H.mod_log(KILN_LOG_INFO, id, line);
    file_line("  " + id + ": " + line);
}

std::string Narrow(const std::wstring& w) { return to_utf8(w); }
std::wstring Wide(const std::string& s) { return to_wide(s); }

}  // namespace kgreeneye

// The bridge Greeneye mods reach Kiln through (kiln_greeneye.h), answered for the generations the adapter started. Mods look
// it up in kiln-greeneye.dll; their GetProcAddress is answered with this one (imports/).
extern "C" __declspec(dllexport) KilnResult KILN_CALL kiln_greeneye_bridge(const void* token, KilnGreeneyeBridge* out) {
    using namespace kgreeneye;
    return bridge::answer(token, out, H.api, &hot::ModOfToken, [](const void* t, const std::string&, KilnOwner* o) {
        return hot::OwnerOfToken(t, o, &generation_owner);
    });
}

extern "C" __declspec(dllexport) int KILN_CALL kiln_native_init(const KilnNativeContext* ctx) {
    using namespace kgreeneye;
    if (!ctx || ctx->size < KILN_NATIVE_CONTEXT_V1_SIZE || !ctx->api) return KILN_NATIVE_INIT_UNSUPPORTED;
    H.api = ctx->api;
    H.owner = ctx->owner;
    g_side = ctx->side;
    if (ctx->api->size < offsetof(KilnApi, session) + sizeof(void*)) {
        H.log(KILN_LOG_WARN, "Greeneye Adapter needs a newer Kiln");
        return KILN_NATIVE_INIT_UNSUPPORTED;
    }
    try {
        start(ctx->hooks_enabled != 0);
    } catch (const std::exception& e) {
        H.logf(KILN_LOG_ERROR, "Greeneye Adapter stopped its start: %s", e.what());  // what has started runs on
    }
    return KILN_NATIVE_INIT_OK;
}
