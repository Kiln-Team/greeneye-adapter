// SPDX-License-Identifier: MIT
// The whole adapter from start to end under Wine: this exe stands in for the game and for Kiln, loads greeneye-adapter.dll
// as Kiln does and lets it find and start the mods of e2e_mod.cpp. tests/e2e.sh runs it once per part, in this order:
//   crash   a mod closes the game while it starts (exit code 77)
//   run     the next start leaves that mod out; the other one starts, works, is reloaded; both state files; no secrets
//   aside   somebody else holds the Greeneye mods: nothing starts, and the first state file stays as it is
//   no-guard  a Kiln without kiln.start_guard: the mods simply start
//   in-place  a mod that writes fields of the game by itself (the knowledge's Air Time): Kiln's Gate is told
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "kiln_native.h"
#include "nlohmann/json.hpp"
#include "services/kiln_gate.h"
#include "services/kiln_gate_functions.h"
#include "services/kiln_hooks.h"
#include "services/kiln_start_guard.h"

namespace fs = std::filesystem;
using json = nlohmann::json;

static int passed = 0, failed = 0;
static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    ok ? ++passed : ++failed;
}

// ---- the game ----
// game_step(a, text) = 3a + 0x117B2A; game_frame() = game_leaf(0x11223344) = that + 7; game_flag() = 0x55667701.
asm(R"(
    .intel_syntax noprefix
    .text
    .macro PUBLIC name
    .globl \name
    .def \name
    .scl 2
    .type 32
    .endef
    .p2align 4
\name:
    .endm
    PUBLIC game_step
    .seh_proc game_step
    push rbx
    .seh_pushreg rbx
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    sub rsp, 0x80
    .seh_stackalloc 0x80
    .seh_endprologue
    mov rbx, rcx
    mov rsi, rdx
    mov r8d, 0x117B2A
    lea rax, [rbx+rbx*2]
    add rax, r8
    add rsp, 0x80
    pop rdi
    pop rsi
    pop rbx
    ret
    .seh_endproc
    PUBLIC game_frame
    .seh_proc game_frame
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    mov ecx, 0x11223344
    call game_leaf
    add rsp, 0x28
    ret
    .seh_endproc
    PUBLIC game_leaf
    lea eax, [rcx+7]
    ret
    PUBLIC game_flag
    mov eax, 0x55667701
    ret
    .p2align 4
    .att_syntax
)");
extern "C" uint64_t game_step(uint64_t, const char*);
extern "C" uint32_t game_frame();
extern "C" uint32_t game_flag();
constexpr char kSecret[] = "e2e-secret-password-1234";

// ---- Kiln ----
static fs::path g_game;
static std::mutex g_mu;
static std::vector<std::string> g_log;  // "<owner's name>|text"
static std::map<KilnOwner, std::string> g_owners{{1, "native:greeneye-adapter"}};
static std::vector<std::string> g_revoked;
static KilnTickFn g_tick = nullptr;
static std::vector<uint8_t> g_file;  // the game's code before anybody touched it
static uintptr_t g_code = 0;
static int g_noted = 0, g_wrapped = 0;
static const char* g_host = "greeneye-adapter";  // whom Kiln chose to host the Greeneye mods; null: a Kiln that cannot say

static bool logged(const std::string& part) {
    std::lock_guard lock(g_mu);
    for (const std::string& line : g_log)
        if (line.find(part) != std::string::npos) return true;
    return false;
}
static KilnStr KILN_CALL k_version() { return {"1.0.0-e2e", 9}; }
static void KILN_CALL k_log(KilnOwner owner, int32_t, KilnStr text) {
    std::lock_guard lock(g_mu);
    g_log.push_back(g_owners[owner] + "|" + std::string(text.ptr, text.len));
    std::printf("  %s\n", g_log.back().c_str());
}
static KilnResult KILN_CALL k_build(KilnBuildInfo* out) {
    std::strcpy(out->exe_sha256, "e2e");
    return KILN_OK;
}
static KilnResult KILN_CALL k_path(int32_t kind, char* buffer, size_t capacity, size_t* len) {
    const char* part = kind == KILN_PATH_GAME ? "" : kind == KILN_PATH_KILN ? "kiln" : kind == KILN_PATH_LOGS ? "kiln\\logs"
                     : kind == KILN_PATH_STATE ? "kiln\\state" : nullptr;
    if (!part) return KILN_ERR_NOT_FOUND;
    const std::string path = *part ? (g_game / part).string() : g_game.string();
    *len = path.size();
    if (path.size() > capacity) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(buffer, path.data(), path.size());
    return KILN_OK;
}
static KilnOwner KILN_CALL k_owner(KilnStr id) {
    std::lock_guard lock(g_mu);
    const KilnOwner owner = g_owners.rbegin()->first + 1;
    g_owners[owner] = std::string(id.ptr, id.len);
    return owner;
}
static void KILN_CALL k_owner_revoke(KilnOwner owner) {
    std::lock_guard lock(g_mu);
    g_revoked.push_back(g_owners[owner]);
}
static KilnResult KILN_CALL k_post(KilnOwner, KilnTaskFn, void*) { return KILN_ERR_UNAVAILABLE; }  // no world ticks here
static uint32_t KILN_CALL k_side() { return KILN_SIDE_CLIENT; }
static KilnResult KILN_CALL k_tick(KilnOwner, uint32_t, int32_t, KilnTickFn fn, void*, KilnHandle* out) {
    g_tick = fn;
    return *out = 1, KILN_OK;
}

static KilnResult KILN_CALL k_engine_host(KilnStr engine, KilnEngineHostInfo* out) {
    if (std::string(engine.ptr, engine.len) != "greeneye") return KILN_ERR_NOT_FOUND;
    out->id = out->name = {g_host, std::strlen(g_host)};
    out->phase = KILN_NATIVE_PHASE_BOOT;
    return KILN_OK;
}

// kiln.hooks: one link per function, its first 16 bytes (whole instructions that run anywhere) moved behind a jump.
static void jump(uint8_t* at, const void* to) {
    const uint8_t head[] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(at, head, 6);
    std::memcpy(at + 6, &to, 8);
}
static KilnResult KILN_CALL h_raw(KilnOwner, uintptr_t target, const KilnHookOrder*, void* fn, void** original, KilnHandle* out) {
    auto* at = reinterpret_cast<uint8_t*>(target);
    auto* moved = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    std::memcpy(moved, at, 16);
    jump(moved + 16, at + 16);
    *original = moved;
    DWORD old = 0;
    VirtualProtect(at, 16, PAGE_EXECUTE_READWRITE, &old);
    std::memset(at, 0x90, 16);
    jump(at, fn);
    VirtualProtect(at, 16, old, &old);
    return *out = 7, KILN_OK;
}
static KilnResult KILN_CALL h_revoke(KilnHandle) { return KILN_OK; }
static KilnResult KILN_CALL h_revoke_owner(KilnOwner) { return KILN_OK; }
static KilnResult KILN_CALL h_original(uintptr_t at, void* out, size_t n) {
    if (at < g_code || at - g_code + n > g_file.size()) return KILN_ERR_INVALID_ARGUMENT;
    std::memcpy(out, g_file.data() + (at - g_code), n);
    return KILN_OK;
}
static KilnResult KILN_CALL h_state(uintptr_t at, size_t, uint32_t* state, uint64_t* generation) {
    *state = at == reinterpret_cast<uintptr_t>(&game_step) ? KILN_CODE_MANAGED : KILN_CODE_ORIGINAL;
    return *generation = 1, KILN_OK;
}
static KilnResult KILN_CALL h_note(KilnOwner, uintptr_t, const void*, const void*, size_t, uint32_t, KilnStr) {
    return ++g_noted, KILN_OK;
}

// kiln.gate.functions: one function by name.
static uint32_t KILN_CALL f_count() { return 1; }
static KilnResult KILN_CALL f_at(uint32_t, KilnGameFuncInfo* out) {
    std::strcpy(out->id, "test.step");
    out->stable_id = 1;
    out->state = KILN_GF_STATE_RESOLVED;
    out->modes = KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER;
    out->address = reinterpret_cast<uintptr_t>(&game_step);
    return KILN_OK;
}
static KilnResult KILN_CALL f_wrap(KilnOwner owner, uint32_t stable_id, const KilnHookOrder* order, void* fn, void** original,
                                   KilnHandle* out) {
    return stable_id == 1 ? ++g_wrapped, h_raw(owner, reinterpret_cast<uintptr_t>(&game_step), order, fn, original, out)
                          : KILN_ERR_NOT_FOUND;
}
static KilnResult KILN_CALL f_unsubscribe(KilnHandle) { return KILN_OK; }
static KilnResult KILN_CALL f_resolve(uintptr_t, char*, size_t, size_t*) { return KILN_ERR_NOT_FOUND; }

// Kiln's crash guard, with a file for each start beside the game: one that is still there belongs to a start that never
// returned.
static bool g_has_guard = true;
static std::vector<std::string> g_guarded;  // "begin <kind>:<id> <file>" and "end <kind>:<id>"
static std::map<uint64_t, std::string> g_starting;
static KilnResult KILN_CALL s_begin(const KilnStartMod* m, uint64_t* ticket, uint32_t* skip) {
    const std::string kind(m->kind.ptr, m->kind.len), id(m->id.ptr, m->id.len);
    const fs::path mark = g_game / "guard" / (kind + "-" + id);
    *ticket = 0, *skip = 0;
    if (fs::exists(mark)) return *skip = KILN_START_SKIPPED_CRASHED, KILN_OK;
    std::error_code ec;
    fs::create_directories(mark.parent_path(), ec);
    std::ofstream(mark) << 1;
    const std::string file = m->file_count == 1 ? std::string(m->files[0].ptr, m->files[0].len) : std::string();
    g_guarded.push_back("begin " + kind + ":" + id + " " + file.substr(file.find_last_of("/\\") + 1));
    *ticket = g_guarded.size();
    g_starting[*ticket] = kind + ":" + id;
    return KILN_OK;
}
static KilnResult KILN_CALL s_end(uint64_t ticket) {
    const auto it = g_starting.find(ticket);
    if (it == g_starting.end()) return KILN_OK;
    std::string name = it->second;
    g_guarded.push_back("end " + name);
    name[name.find(':')] = '-';
    std::error_code ec;
    fs::remove(g_game / "guard" / name, ec);
    g_starting.erase(it);
    return KILN_OK;
}

// Kiln's Gate, as far as a hosted mod's owner and its in-place writes go.
static bool g_has_gate = false;
static std::map<KilnOwner, std::string> g_packages;
static std::vector<std::string> g_in_place;  // "<loader>:<package> <ref>"
static KilnResult KILN_CALL g_bind_foreign(KilnOwner, KilnStr loader, KilnStr package, KilnOwner* out) {
    *out = 500 + g_packages.size();
    g_packages[*out] = std::string(loader.ptr, loader.len) + ":" + std::string(package.ptr, package.len);
    return KILN_OK;
}
static KilnResult KILN_CALL g_declare_in_place(KilnOwner owner, KilnStr ref) {
    const std::string field(ref.ptr, ref.len);
    g_in_place.push_back(g_packages[owner] + " " + field);
    return field == "playerState[*].velocity.z" ? KILN_ERR_NOT_FOUND : KILN_OK;
}

static const void* KILN_CALL k_service(KilnStr name, uint32_t) {
    static KilnHooksApi hooks{};
    hooks.header = {sizeof hooks, KILN_HOOKS_VERSION};
    hooks.raw_detour = &h_raw;
    hooks.revoke = &h_revoke;
    hooks.revoke_owner = &h_revoke_owner;
    hooks.read_original = &h_original;
    hooks.code_state = &h_state;
    hooks.note_owned = &h_note;
    static KilnGateFunctionsApi functions{};
    functions.header = {sizeof functions, KILN_GATE_FUNCTIONS_VERSION};
    functions.count = &f_count;
    functions.at = &f_at;
    functions.resolve_address = &f_resolve;
    functions.wrap = &f_wrap;
    functions.unsubscribe = &f_unsubscribe;
    static KilnStartGuardApi guard{};
    guard.header = {sizeof guard, KILN_START_GUARD_VERSION};
    guard.begin = &s_begin;
    guard.end = &s_end;
    static KilnGateApi gate{};
    gate.header = {sizeof gate, KILN_GATE_VERSION};
    gate.bind_foreign = &g_bind_foreign;
    gate.declare_in_place = &g_declare_in_place;
    const std::string service(name.ptr, name.len);
    if (service == KILN_GATE_SERVICE) return g_has_gate ? &gate : nullptr;
    if (service == KILN_START_GUARD_SERVICE) return g_has_guard ? &guard : nullptr;
    return service == KILN_HOOKS_SERVICE ? static_cast<const void*>(&hooks)
         : service == KILN_GATE_FUNCTIONS_SERVICE ? &functions : nullptr;
}

// ---- the parts ----
static std::string text_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
static json json_of(const fs::path& file) { return json::parse(text_of(file), nullptr, false); }
static json mod_of(const json& doc, const char* id) {
    if (doc.is_object())
        for (const json& mod : doc.value("mods", json::array()))
            if (mod.value("id", std::string()) == id) return mod;
    return json::object();
}

static int start_adapter() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    for (const auto *s = IMAGE_FIRST_SECTION(nt), *end = s + nt->FileHeader.NumberOfSections; s != end; ++s)
        if (!std::memcmp(s->Name, ".text", 6)) {
            g_code = reinterpret_cast<uintptr_t>(base) + s->VirtualAddress;
            g_file.assign(base + s->VirtualAddress, base + s->VirtualAddress + s->Misc.VirtualSize);
        }
    static KilnApi api{};
    api.size = g_host ? sizeof api : offsetof(KilnApi, engine_host);
    api.engine_host = &k_engine_host;
    api.version = &k_version;
    api.log = &k_log;
    api.build_info = &k_build;
    api.path = &k_path;
    api.owner_create = &k_owner;
    api.owner_revoke = &k_owner_revoke;
    api.post = &k_post;
    api.side = &k_side;
    api.subscribe_world_tick = &k_tick;
    api.service = &k_service;
    static KilnNativeContext ctx{};
    ctx.size = KILN_NATIVE_CONTEXT_V1_SIZE;  // the part every Kiln fills; the adapter uses nothing after it
    ctx.abi_version = KILN_NATIVE_ABI_VERSION;
    ctx.phase = KILN_NATIVE_PHASE_BOOT;
    ctx.side = KILN_SIDE_CLIENT;
    ctx.api = &api;
    ctx.owner = 1;
    ctx.hooks_enabled = 1;
    HMODULE dll = LoadLibraryW((fs::current_path().parent_path() / L"mod\\greeneye-adapter\\greeneye-adapter.dll").c_str());
    const auto init = dll ? reinterpret_cast<KilnNativeInitFn>(reinterpret_cast<void*>(GetProcAddress(dll, KILN_NATIVE_INIT_DEFAULT)))
                          : nullptr;
    return init ? init(&ctx) : -1;
}

static void lay_out(int api_of_mod = 3) {
    std::error_code ec;
    fs::remove_all(g_game, ec);
    for (const char* id : {"e2e-crash", "e2e-fail", "e2e-mod"}) {
        const fs::path dir = g_game / "greeneye" / id;
        fs::create_directories(dir);
        std::string built = id;
        built[3] = '_';  // e2e-mod is built as e2e_mod.dll
        fs::copy_file(built + ".dll", dir / (std::string(id) + ".dll"));
        std::ofstream(dir / "mod.json") << json{{"id", id}, {"name", id}, {"version", "1.2"}, {"side", "both"},
                                              {"api", id == std::string("e2e-mod") ? api_of_mod : 2}};
    }
    std::ofstream(g_game / "greeneye" / "hotreload.enable");
}

static void run() {
    // what an earlier run with this process id left behind (usual under Wine): the first copy's name is taken
    const fs::path copies = g_game / "greeneye/e2e-mod/.hot";
    const fs::path taken = copies / ("e2e-mod." + std::to_string(GetCurrentProcessId()) + ".1.dll");
    fs::create_directories(copies);
    std::ofstream(taken) << "left over";
    check(start_adapter() == KILN_NATIVE_INIT_OK, "the adapter starts");
    check(fs::file_size(taken) == fs::file_size("e2e_mod.dll"), "a copy an earlier run left is replaced");
    const fs::path status_file = g_game / "kiln/state/greeneye.json", report_file = g_game / "kiln/state/greeneye-adapter.json";
    const json status = json_of(status_file);
    const json crashed = mod_of(status, "e2e-crash"), mod = mod_of(status, "e2e-mod");
    check(crashed.value("status", "") == "skipped" &&
              crashed.value("reason", "") == "skipped, the game crashed while it was starting",
          "the mod that closed the game is not started, and greeneye.json says why");
    check(g_guarded == std::vector<std::string>{"begin greeneye:e2e-fail e2e-fail.dll", "end greeneye:e2e-fail",
                                                "begin greeneye:e2e-mod e2e-mod.dll", "end greeneye:e2e-mod"},
          "Kiln's guard is told of each other start and of its end, also of the one that fails");
    check(mod_of(status, "e2e-fail").value("status", "") == "failed" && status.value("failed", 0) == 1, "which greeneye.json says");
    check(status.value("status", "") == "running" && status.value("started", 0) == 1 && status.value("greeneyeApi", 0) == 3 &&
              mod.value("status", "") == "started" && mod.value("generation", 0) == 1 && mod.value("hooks", 0) == 2 &&
              mod.value("chained", 0) == 1,
          "greeneye.json: the other one runs, one hook through Kiln and one of its own");
    check(logged("greeneye:e2e-mod|over the bridge"), "the mod found the bridge and has an owner of its own");
    check(logged("[greeneye:e2e-mod] e2e mod is up"), "the mod's own line is in the log");
    check(logged("e2e mod runs under Greeneye Adapter ") && logged(" (Kiln)"), "a mod for API 3 is told who runs it");
    char set[64] = {};
    GetEnvironmentVariableA("GREENEYE_LOADER", set, sizeof set);
    check(std::string(set) == "1.2.4 as greeneye-adapter", "and a later Greeneye Loader finds who has the mods");
    const std::string hooks = text_of(g_game / "greeneye/hooks.txt");
    check(hooks.find("(Greeneye Adapter)") != std::string::npos && hooks.find("call  5 bytes  e2e-mod") != std::string::npos &&
              hooks.find("hook 16 bytes  e2e-mod") != std::string::npos && hooks.find("<<") == std::string::npos,
          "greeneye/hooks.txt lists what was patched, with nothing before it");

    check(game_step(5, kSecret) == 15 + 0x117B2A + 1000, "the hooked function runs the mod and the game's code");
    check(game_frame() == 0x11223344 + 7 + 100, "the redirected call too");
    check(game_flag() == 0x55667702, "the mod's own change of the code is there");
    check(g_noted >= 2, "Kiln was told of the adapter's write and of the mod's");

    json report = mod_of(json_of(report_file), "e2e-mod");
    std::printf("  %s\n", report.dump().c_str());
    bool hook = false, call = false;
    for (const json& p : report.value("places", json::array())) {
        hook |= p.value("function", "") == "test.step" && p.value("route", "") == "function" && p.value("before", "") == "game";
        call |= p.value("call", false) && p.value("route", "") == "call site" && p.value("before", "") == "game";
    }
    const json changes = report.value("codeChanges", json::array());
    check(hook && call && report["places"].size() == 2, "the report has both places, by name where Kiln has one");
    check(g_wrapped == 1, "the function Kiln lists is hooked through its wrap");
    check(changes.size() == 1 && changes[0].value("bytes", 0) == 1 && changes[0].value("before", "") == "game",
          "and the one byte the mod changed");
    check(report.value("notFound", json::array()).size() == 1 && report.value("found", 0) == 3, "and what it looked for");

    // A reload: the mod's folder asks for it, Kiln's client tick is the safe point.
    std::ofstream(g_game / "greeneye/e2e-mod/reload");
    json again;
    for (int i = 0; i < 100; ++i) {
        if (g_tick) g_tick(nullptr, nullptr);
        again = mod_of(json_of(status_file), "e2e-mod");
        report = mod_of(json_of(report_file), "e2e-mod");
        if (again.value("generation", 0) == 2 && report.value("generation", 0) == 2) break;
        Sleep(100);
    }
    check(again.value("generation", 0) == 2 && report.value("generation", 0) == 2, "both files follow a reload");
    check(g_guarded.size() == 4, "a reload is not guarded, as in kiln-greeneye");
    check(game_step(5, kSecret) == 15 + 0x117B2A + 1000 && game_frame() == 0x11223344 + 7 + 100 && report["places"].size() == 2,
          "the new generation is in place, once");
    {
        std::lock_guard lock(g_mu);
        check(g_revoked == std::vector<std::string>{"greeneye:e2e-mod"}, "the old generation's owner is gone, and only that");
    }

    size_t files = 0, leaks = logged(kSecret);
    for (const auto& f : fs::recursive_directory_iterator(g_game / "kiln"))
        if (f.is_regular_file()) ++files, leaks += text_of(f.path()).find("secret") != std::string::npos;
    check(files >= 3 && !leaks, "the text the mod read is in no file and no line");  // both state files and the log
}

static void no_guard() {
    lay_out(2);
    fs::remove_all(g_game / "greeneye/e2e-crash");
    g_has_guard = false;
    check(start_adapter() == KILN_NATIVE_INIT_OK, "the adapter starts");
    const json status = json_of(g_game / "kiln/state/greeneye.json");
    check(mod_of(status, "e2e-mod").value("status", "") == "started" && status.value("started", 0) == 1 && g_guarded.empty(),
          "a Kiln without the guard: the mods simply start, one for API 2 too");
}

static void in_place() {
    std::error_code ec;
    fs::remove_all(g_game, ec);
    fs::create_directories(g_game / "greeneye/air-time");
    fs::copy_file("e2e_mod.dll", g_game / "greeneye/air-time/air-time.dll");
    std::ofstream(g_game / "greeneye/air-time/mod.json")
        << json{{"id", "air-time"}, {"name", "Air Time"}, {"version", "1.0.3"}, {"side", "both"}, {"api", 2}};
    g_has_gate = true;
    check(start_adapter() == KILN_NATIVE_INIT_OK, "the adapter starts");
    check(mod_of(json_of(g_game / "kiln/state/greeneye.json"), "air-time").value("status", "") == "started", "the mod runs");
    std::string said;
    for (const std::string& s : g_in_place) said += s + "; ";
    std::printf("  %s\n", said.c_str());
    const std::vector<std::string> expected = {
        "greeneye:air-time localCamera[*].position.x", "greeneye:air-time localCamera[*].position.y",
        "greeneye:air-time localCamera[*].position.z", "greeneye:air-time playerState[*].airJumpsUsed",
        "greeneye:air-time playerState[*].attributes.mana", "greeneye:air-time playerState[*].attributes.stamina",
        "greeneye:air-time playerState[*].outsideCountdown", "greeneye:air-time playerState[*].pendingFallDamage",
        "greeneye:air-time playerState[*].updraftUsed", "greeneye:air-time playerState[*].velocity.x",
        "greeneye:air-time playerState[*].velocity.y", "greeneye:air-time playerState[*].velocity.z"};
    check(g_in_place == expected,
          "what Air Time writes itself is declared as its own");
    size_t lines = 0;
    {
        std::lock_guard lock(g_mu);
        for (const std::string& line : g_log) lines += line.find("velocity.z") != std::string::npos;
    }
    check(lines == 1 && logged("air-time: Kiln did not take"), "a refused field is one line of the log");
}

// Somebody else runs the mods. `host`: whom Kiln chose (null: it cannot say). `loader`: Greeneye Loader was first. `why`: a part
// of the reason given.
static void aside(const char* host, bool loader, const char* why) {
    g_host = host;
    const fs::path shared = g_game / "kiln/state/greeneye.json", own = g_game / "kiln/state/greeneye-adapter.json";
    const std::string before = text_of(shared), own_before = text_of(own);
    if (loader) CreateMutexW(nullptr, FALSE, (L"Local\\Greeneye-Loader-" + std::to_wstring(GetCurrentProcessId())).c_str());
    check(start_adapter() == KILN_NATIVE_INIT_OK, "the adapter steps aside");
    const json said = json_of(loader ? shared : own);
    std::printf("  %s\n", said.value("steppedAsideReason", "").c_str());
    check(said.value("steppedAside", false) && said.value("status", "") == "stepped aside" && said.value("pid", 0u) == GetCurrentProcessId() &&
              said.value("updatedUnixMs", uint64_t{0}) > 0 && said.value("steppedAsideReason", "").find(why) != std::string::npos,
          loader ? "it is the host, so greeneye.json says so and why" : "its own file says so and why");
    check(!before.empty() && !own_before.empty() && (loader ? text_of(own) == own_before : text_of(shared) == before),
          loader ? "and no second file" : "the other host's file is not touched");
    check(game_step(5, kSecret) == 15 + 0x117B2A && !logged("over the bridge"), "no mod runs");
}

int main(int argc, char** argv) {
    const std::string part = argc > 1 ? argv[1] : "";
    g_game = fs::current_path() / "e2e-game";
    if (part == "crash") {
        lay_out();
        start_adapter();
        check(false, "the mod should have closed the game");
    } else if (part == "run") {
        run();
    } else if (part == "other-host") {
        aside("another-host", false, "another-host");
    } else if (part == "old-kiln") {
        aside(nullptr, false, "does not hand");
    } else if (part == "loader-first") {
        aside("greeneye-adapter", true, "Greeneye Loader runs");
    } else if (part == "no-guard") {
        no_guard();
    } else if (part == "in-place") {
        in_place();
    } else {
        return 2;
    }
    std::printf("e2e %s: %d passed, %d failed\n", part.c_str(), passed, failed);
    return failed ? 1 : 0;  // with the adapter's threads running, as the game ends
}
