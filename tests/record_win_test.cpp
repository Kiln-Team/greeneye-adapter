// SPDX-License-Identifier: MIT
// The record side on real Windows calls (run under Wine by record_win.sh): a loaded DLL's import table bound, its changes
// of this exe's code, and the report file as report/live.cpp writes it. This exe stands in for the game.
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "imports/bind.h"
#include "imports/hook.h"
#include "kiln/names.h"
#include "record.h"
#include "report/live.h"

using namespace kgreeneye;
using json = nlohmann::json;

static int passed = 0, failed = 0;
static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    ok ? ++passed : ++failed;
}

// The game: a function with a call in it, the function it calls, and one more.
static volatile int g_sink = 0;
extern "C" __declspec(noinline) int game_leaf(int x) {
    g_sink = x;
    return x * 3 + 1;
}
extern "C" __declspec(noinline) int game_caller(int x) { return game_leaf(x) + g_sink; }
extern "C" __declspec(noinline) int game_other(int x) {
    g_sink = x * 5;
    return game_leaf(g_sink) + 7;
}

static uintptr_t g_text = 0;
static std::vector<uint8_t> g_file;  // the code as the exe had it
static std::vector<std::string> g_said;
static unsigned g_generation = 1;
static std::atomic<int> g_reloaded{0};

static uintptr_t addr(const void* p) { return reinterpret_cast<uintptr_t>(p); }

// The adapter's lock is held while it asks for the exe's bytes; `t_slow` holds it for a moment.
static thread_local bool t_slow = false;
static std::atomic<bool> g_in_lock{false};
static bool original(uintptr_t at, void* out, size_t n) {
    if (t_slow && !g_in_lock.exchange(true)) Sleep(500);
    if (at < g_text || at - g_text + n > g_file.size()) return false;
    std::memcpy(out, g_file.data() + (at - g_text), n);
    return true;
}

// Kiln, as far as the report asks.
static KilnStr KILN_CALL kiln_version() { return {"0.2.77", 6}; }
static KilnResult KILN_CALL kiln_build(KilnBuildInfo* out) {
    std::strcpy(out->exe_sha256, "cafe");
    out->verified = 1;
    return KILN_OK;
}
static KilnResult KILN_CALL kiln_original(uintptr_t at, void* out, size_t n) {
    return original(at, out, n) ? KILN_OK : KILN_ERR_INVALID_ARGUMENT;
}
static uintptr_t g_foreign = 0;  // a jump into a Windows DLL, outside the exe
static KilnResult KILN_CALL kiln_state(uintptr_t at, size_t, uint32_t* state, uint64_t* generation) {
    *state = at == g_foreign ? KILN_CODE_FOREIGN : KILN_CODE_ORIGINAL;
    *generation = 1;
    return KILN_OK;
}

static uint32_t KILN_CALL gf_count() { return 2; }
static KilnResult KILN_CALL gf_at(uint32_t i, KilnGameFuncInfo* out) {
    std::strcpy(out->id, i ? "ui.hintRow" : "world.playerSystem");
    out->address = i ? addr(reinterpret_cast<const void*>(&game_leaf)) : addr(reinterpret_cast<const void*>(&game_caller));
    out->state = KILN_GF_STATE_RESOLVED;
    return KILN_OK;
}

static std::vector<report::Mod> mods() { return {{"test-mod", "Test Mod", "1.0", "started", "", g_generation, 0}}; }

static uint8_t* loader_find(const char*, void*) { return nullptr; }
static void loader_read(const void* at, void* out, size_t n) { std::memcpy(out, at, n); }

static json read_report(const std::filesystem::path& file) {
    std::ifstream f(file, std::ios::binary);
    return json::parse(f, nullptr, false);
}

int main() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    while (std::memcmp(section->Name, ".text", 6) != 0) ++section;
    g_text = addr(base) + section->VirtualAddress;
    g_file.assign(base + section->VirtualAddress, base + section->VirtualAddress + section->Misc.VirtualSize);

    KilnGateFunctionsApi gf{};
    gf.count = &gf_count;
    gf.at = &gf_at;
    names::table().read(&gf);

    imports::Watch watch;
    watch.text = g_text;
    watch.text_size = g_file.size();
    watch.original = &original;
    watch.changed = [](const std::string& id, unsigned generation, const patches::Change& c) {  // as main.cpp records it
        report::wrote(c.at, c.before.data(), c.before.size());
        record::Place p;
        p.mod = id;
        p.generation = generation;
        p.route = record::Route::Patch;
        p.at = c.at;
        p.bytes = c.before.size();
        p.restored = c.restored;
        record::placed(p);
    };
    watch.log = [](const std::string& line) { std::printf("log: %s\n", line.c_str()); };
    imports::install(watch);

    const HMODULE dll = LoadLibraryW(L"record_win_dll.dll");
    check(dll != nullptr, "the mod's DLL loads");
    if (!dll) return 1;
    using Run = HMODULE (*)(uint8_t*, uint8_t*, const void*, uint8_t* (*)(const char*, void*), void (*)(const void*, void*, size_t));
    const auto mod_run = reinterpret_cast<Run>(reinterpret_cast<void*>(GetProcAddress(dll, "mod_run")));
    uint8_t* (*find)(const char*, void*) = &loader_find;
    void (*read)(const void*, void*, size_t) = &loader_read;
    imports::on_loaded({dll, "test-mod", 0, 1, &find, &read});
    check(mod_run && find != &loader_find && read != &loader_read, "bound before it starts");

    auto* caller = reinterpret_cast<uint8_t*>(&game_caller);
    const uint8_t* call = nullptr;
    for (const uint8_t* at = caller; at < caller + 64 && !call; ++at) {
        int32_t rel = 0;
        std::memcpy(&rel, at + 1, 4);
        if ((at[0] == 0xE8 || at[0] == 0xE9) && at + 5 + rel == reinterpret_cast<const uint8_t*>(&game_leaf)) call = at;
    }
    check(call != nullptr, "the call in the game's code");
    auto* other = reinterpret_cast<uint8_t*>(&game_other);
    const HMODULE bridge = mod_run(caller + 1, other, call, find, read);
    check(bridge == GetModuleHandleW(nullptr), "kiln-greeneye.dll is the adapter's module");
    imports::settle(0);

    // A place in memory no module owns that jumps into kernel32: what had patched it first is named.
    auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    const uint64_t to = addr(reinterpret_cast<const void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Sleep")));
    const uint8_t jump[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    std::memcpy(stub, jump, sizeof jump);
    std::memcpy(stub + 2, &to, sizeof to);
    g_foreign = addr(stub);
    record::Place p;
    p.mod = "test-mod";
    p.generation = 1;
    p.route = record::Route::Link;
    p.at = p.function = g_foreign;
    record::placed(p);

    KilnApi api{};
    api.size = sizeof api;
    api.version = &kiln_version;
    api.build_info = &kiln_build;
    static KilnHooksApi hooks{};
    hooks.header.size = sizeof hooks;
    hooks.read_original = &kiln_original;
    hooks.code_state = &kiln_state;

    report::Source source;
    source.api = &api;
    source.hooks = &hooks;
    source.file = std::filesystem::current_path() / L"greeneye-adapter.json";
    source.adapter = "test";
    source.reloads = true;
    source.mods = &mods;
    source.reloaded = [] { ++g_reloaded; };
    source.log = [](const std::string& line) {
        std::printf("log: %s\n", line.c_str());
        g_said.push_back(line);
    };
    report::start(source);

    json doc = read_report(source.file);
    check(doc.is_object() && doc["format"] == 1 && doc["adapter"] == "test" && doc["kiln"] == "0.2.77" &&
              doc["game"]["exe"] == "cafe" && doc["game"]["verified"] == true && doc["side"] == "client",
          "the report is written");
    if (!doc.is_object() || doc["mods"].size() != 1) return 1;
    const json mod = doc["mods"][0];
    std::printf("%s\n", mod.dump().c_str());
    bool inside = false, whole = false;
    for (const json& c : mod["codeChanges"]) {
        inside |= c["where"] == "in world.playerSystem" && c["bytes"] == 1 && c["before"] == "game";
        whole |= c["where"].get<std::string>().starts_with("at +0x") && c["before"] == "game";
    }
    check(mod["codeChanges"].size() == 2 && inside && whole, "both changes, in the function they are in");
    check(mod["readCalls"] == json::array({"ui.hintRow"}), "the call it read");
    check(mod["notFound"].size() == 1 && mod["notes"] == json::array({"listens to the game window itself"}),
          "what it did not find and what else it does");
    std::string module = mod["places"].size() == 1 ? mod["places"][0].value("changedBy", std::string()) : std::string();
    for (char& c : module) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    check(module == "kernel32.dll" || module == "kernelbase.dll" || module == "ntdll.dll", "the module a jump leads into");
    check(mod["places"].size() == 1 && mod["places"][0]["offset"] == "outside any module",
          "no address of this computer in the report");
    check(g_said.size() == 1 && g_said[0] == "Test Mod 1.0: 0 of 1 place by Kiln name; 2 code patches", "one line in the log");

    // Somebody (the launcher, a virus scanner) has the file open just when it is replaced.
    const HANDLE open = CreateFileW(source.file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    g_generation = 2;
    for (int i = 0; i < 500 && !g_reloaded; ++i) Sleep(20);
    const json held = read_report(source.file);
    check(open != INVALID_HANDLE_VALUE && held.is_object() && held["mods"][0]["generation"] == 1,
          "a report somebody is reading stays whole");
    CloseHandle(open);
    for (int i = 0; i < 50 && doc["mods"][0].value("generation", 0) != 2; ++i) {
        Sleep(200);
        if (json next = read_report(source.file); next.is_object()) doc = std::move(next);
    }
    check(g_reloaded == 1, "the reload is told, once");
    check(doc["mods"][0]["generation"] == 2 && doc["mods"][0]["places"].empty() && doc["mods"][0]["codeChanges"].size() == 2,
          "written after a reload, by the adapter's own thread, once the file is free again");

    // A mod stops a thread while it writes, and that thread holds the adapter's lock just then: nobody waits for it.
    using Stopped = bool (*)(HANDLE, uint8_t*);
    const auto mod_stopped = reinterpret_cast<Stopped>(reinterpret_cast<void*>(GetProcAddress(dll, "mod_stopped")));
    HANDLE busy = CreateThread(nullptr, 0, [](void* at) -> DWORD {
        t_slow = true;
        auto* code = static_cast<uint8_t*>(at);
        DWORD old = 0;
        patches::opening(1, addr(code), 1);
        VirtualProtect(code, 1, PAGE_EXECUTE_READWRITE, &old);
        *code = static_cast<uint8_t>(~*code);
        VirtualProtect(code, 1, old, &old);
        patches::touched(1, addr(code), 1, false);
        return 0;
    }, other + 8, 0, nullptr);
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        Sleep(20000);
        std::printf("FAIL the mod waits for good for the thread it has stopped\n");
        std::fflush(stdout);
        return TerminateProcess(GetCurrentProcess(), 3), 0;
    }, nullptr, 0, nullptr);
    while (!g_in_lock) Sleep(1);
    const bool wrote = mod_stopped(busy, other + 16);
    WaitForSingleObject(busy, INFINITE);
    size_t seen = 0;
    for (const record::Place& place : record::snapshot().places) seen += place.mod == "test-mod" && place.at == addr(other + 16);
    check(wrote && seen == 1, "a change made while a thread with the adapter's lock is stopped");

    std::printf("record_win_test: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
