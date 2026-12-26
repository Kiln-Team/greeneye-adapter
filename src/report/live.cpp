// SPDX-License-Identifier: MIT
#include "live.h"

#include <windows.h>

#include <map>

#include "../compat/compat.h"
#include "../host/greeneye_internal.h"
#include "../imports/bind.h"
#include "../kiln/names.h"
#include "knowledge_data.h"  // made by CMake from knowledge/*.json

namespace kgreeneye::report {

namespace {

constexpr DWORD kEvery = 2000;  // ms between looks at the record

Source g_source;
uint64_t g_revision = 0;
uint64_t g_used_revision = 0;
bool g_unwritten = false;                       // the last report did not reach its file: somebody had it open just then
std::map<std::string, unsigned> g_generations;  // by mod id, as last written
std::map<std::string, std::string> g_lines;     // by mod id, as last logged

bool read_live(uintptr_t at, void* out, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), out, n, &got) && got == n;
}

// Where the function around `at` starts, by the exe's own unwind table (a fragment of a function leads to its first part).
__declspec(noinline) uintptr_t unguarded_start(uintptr_t at) {
    DWORD64 base = 0;
    const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(at, &base, nullptr);
    for (int hop = 0; f && hop < 32; ++hop) {
        if (f->UnwindData & 1) {
            f = reinterpret_cast<const RUNTIME_FUNCTION*>(base + (f->UnwindData & ~1u));
            continue;
        }
        const auto* unwind = reinterpret_cast<const uint8_t*>(base + f->UnwindData);
        if (!((unwind[0] >> 3) & 0x4)) break;  // not UNW_FLAG_CHAININFO
        f = reinterpret_cast<const RUNTIME_FUNCTION*>(unwind + 4 + ((unwind[2] + 1u) & ~1u) * 2);
    }
    return f ? static_cast<uintptr_t>(base + f->BeginAddress) : 0;
}

// The loads are in a function of their own: clang-cl catches a fault only out of a call, not out of the __try's own body.
uintptr_t function_start(uintptr_t at) {
    __try {
        return unguarded_start(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

HMODULE holder(uintptr_t at) {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(at), &module);
    return module;
}

std::string module_of(uintptr_t at) {
    const HMODULE module = holder(at);
    wchar_t path[1024];
    if (!module) return {};
    const DWORD n = GetModuleFileNameW(module, path, 1024);
    if (!n || n >= 1024) return {};
    const wchar_t* name = path + n;
    while (name > path && name[-1] != L'\\' && name[-1] != L'/') --name;
    return kcompat::to_utf8(name);
}

Env env() {
    Env e;
    e.image = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    e.name = [](uintptr_t at) {
        const names::Function* f = names::table().at(at);
        return f ? std::string(f->id) : std::string();
    };
    e.start = &function_start;
    e.live = &read_live;
    const KilnHooksApi* h = g_source.hooks;
    if (h && h->header.size >= offsetof(KilnHooksApi, read_original) + sizeof(void*) && h->read_original)
        e.original = [h](uintptr_t at, void* out, size_t n) { return h->read_original(at, out, n) == KILN_OK; };
    if (h && h->header.size >= offsetof(KilnHooksApi, code_state) + sizeof(void*) && h->code_state)
        e.state = [h](uintptr_t at, size_t n) {
            uint32_t state = 0;
            uint64_t generation = 0;
            return h->code_state(at, n, &state, &generation) == KILN_OK ? static_cast<int>(state) : -1;
        };
    e.module = &module_of;
    e.base = [](uintptr_t at) { return reinterpret_cast<uintptr_t>(holder(at)); };
    return e;
}

Header header() {
    Header h;
    h.adapter = g_source.adapter;
    h.server = g_source.server;
    h.now = static_cast<uint64_t>(kcompat::unix_ms());
    const KilnApi* api = g_source.api;
    if (api && api->version) {
        const KilnStr v = api->version();
        h.kiln.assign(v.ptr, v.len);
    }
    KilnBuildInfo build{};
    build.size = sizeof(build);
    if (api && api->size >= offsetof(KilnApi, build_info) + sizeof(void*) && api->build_info &&
        api->build_info(&build) == KILN_OK) {
        build.exe_sha256[64] = 0;
        h.exe = build.exe_sha256;
        h.verified = build.verified != 0;
    }
    return h;
}

void write(const std::vector<Mod>& mods) {
    g_revision = record::revision();
    g_used_revision = used_revision();
    g_generations.clear();
    for (const Mod& m : mods) g_generations[m.id] = m.generation;
    const nlohmann::json doc = build(header(), mods, record::snapshot(), knowledge(), env(), used_snapshot());
    // A path or a text of the mod's that is no UTF-8 must not stop the report.
    const std::string text = doc.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
    const bool failed = !kcompat::write_file_atomic(g_source.file, text);
    if (failed && !g_unwritten && g_source.log) g_source.log("cannot write " + kcompat::path_utf8(g_source.file) + "; trying again");
    g_unwritten = failed;
    for (const nlohmann::json& mod : doc["mods"]) {
        if (mod.value("status", std::string()) != "started") continue;
        std::string said = line(mod);
        std::string& last = g_lines[mod.value("id", std::string())];
        if (said != last && g_source.log) g_source.log(said);
        last = std::move(said);
    }
}

void look() {
    const bool dirty = record::revision() != g_revision || used_revision() != g_used_revision;
    if (!g_source.reloads && !g_unwritten && !dirty) return;
    const std::vector<Mod> mods = g_source.mods();
    bool reloaded = false;
    for (const Mod& m : mods) {
        auto it = g_generations.find(m.id);
        if (it != g_generations.end() && it->second == m.generation) continue;
        reloaded = true;
        if (m.index >= 0) imports::settle(static_cast<size_t>(m.index));  // what its new start left open
    }
    if (reloaded || g_unwritten || dirty) write(mods);
    if (reloaded && g_source.reloaded) g_source.reloaded();
}

DWORD WINAPI watch(LPVOID) {
    for (;;) {
        Sleep(kEvery);
        try {
            look();
        } catch (...) {
        }
    }
}

}  // namespace

const nlohmann::json& knowledge() {
    static const nlohmann::json parsed =
        nlohmann::json::parse(std::begin(kKnowledge), std::end(kKnowledge), nullptr, false);
    return parsed;
}

void start(const Source& source) {
    g_source = source;
    try {
        const std::vector<Mod> mods = g_source.mods();
        write(mods);
        if (mods.empty()) return;
        if (HANDLE thread = CreateThread(nullptr, 0, &watch, nullptr, 0, nullptr)) CloseHandle(thread);
    } catch (const std::exception& e) {
        if (g_source.log) g_source.log(std::string("the report could not be written: ") + e.what());
    }
}

}  // namespace kgreeneye::report
