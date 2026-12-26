// SPDX-License-Identifier: MIT
// The record's bounds and counts, the code changes of a mod (one run, two, back again, someone else's bytes between), the
// import parser over generated and real DLLs, the names it binds by, and the report with a place of every route.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "../src/imports/patches.h"
#include "../src/imports/pe_imports.h"
#include "../src/imports/targets.h"
#include "../src/record.h"
#include "../src/report/report.h"
#include "record_pe.h"

using namespace kgreeneye;
using json = nlohmann::json;

static int failed = 0, checks = 0;
static void check(bool ok, const char* what) {
    ++checks;
    if (!ok) std::printf("FAIL %s\n", what);
    failed += !ok;
}

// --- the record ---------------------------------------------------------------------------------

static record::Place place(const char* mod, unsigned generation, record::Route route, uintptr_t at, bool call = false) {
    record::Place p;
    p.mod = mod;
    p.generation = generation;
    p.route = route;
    p.at = at;
    p.function = at;
    p.call = call;
    return p;
}

static void records() {
    record::clear();
    record::placed(place("a", 1, record::Route::Link, 0x100));
    const uint64_t first = record::revision();
    record::placed(place("a", 1, record::Route::Link, 0x100));
    auto all = record::snapshot();
    check(all.places.size() == 1 && all.places[0].count == 2 && record::revision() == first, "the same place twice is one row");
    record::placed(place("a", 1, record::Route::Refused, 0x100));
    check(record::snapshot().places.size() == 2, "a refusal does not undo what was done");
    record::placed(place("a", 2, record::Route::Wrap, 0x100));
    all = record::snapshot();
    check(all.places.size() == 1 && all.places[0].generation == 2 && all.places[0].route == record::Route::Wrap,
          "a newer generation's row replaces the older ones");
    record::placed(place("a", 2, record::Route::CallSite, 0x100, true));
    check(record::snapshot().places.size() == 2, "a call and a hook at one address are two places");
    record::placed(place("a", 3, record::Route::Refused, 0x100));
    check(record::snapshot().places.size() == 3, "a declined reload's refusal leaves what runs");
    record::placed(place("a", 4, record::Route::Refused, 0x100));
    all = record::snapshot();
    check(all.places.size() == 3 && all.places[2].generation == 4, "the newest refusal");

    for (int i = 0; i < 3; ++i) record::looked_up("a", 1, "48 8B ?? 05", 0x2000);
    record::looked_up("a", 1, "48 8B ?? 05", 0);
    record::looked_up("a", 1, "password: hunter2", 0);
    record::looked_up("a", 1, nullptr, 0);
    all = record::snapshot();
    check(all.lookups.size() == 3 && all.lookups[0].count == 3, "lookups: one row per pattern and result");
    bool leaked = false;
    for (const auto& l : all.lookups) leaked |= l.pattern.find("hunter") != std::string::npos;
    check(!leaked && all.lookups[2].pattern == "(not a byte pattern)" && all.lookups[2].count == 2,
          "text that is no byte pattern is not kept");

    for (int i = 0; i < 5000; ++i) {
        char pattern[32];
        std::snprintf(pattern, sizeof pattern, "90 %02X %02X", i >> 8, i & 255);
        record::looked_up("loop", 1, pattern, 0);
    }
    all = record::snapshot();
    size_t looped = 0;
    for (const auto& l : all.lookups) looped += l.mod == "loop";
    check(looped == record::kMaxLookups && all.dropped == 5000 - record::kMaxLookups, "a mod looping does not eat memory");

    const uint8_t call[5] = {0xE8, 0x10, 0, 0, 0}, mov[5] = {0x48, 0x8B, 0, 0, 0};
    record::read_code("a", 1, 0x3000, call, 5);
    record::read_code("a", 1, 0x3000, call, 5);
    record::read_code("a", 1, 0x4000, mov, 5);
    record::read_code("a", 1, 0x5000, call, 4);
    all = record::snapshot();
    check(all.calls.size() == 1 && all.calls[0].function == 0x3015 && all.calls[0].count == 2, "only calls are read calls");

    record::noted("a", 1, "listens to the game window itself");
    record::noted("a", 2, "listens to the game window itself");
    check(record::snapshot().notes.size() == 1, "a note once");

    record::clear();
    record::Place patch = place("d", 1, record::Route::Patch, 0x800);
    patch.bytes = 12;
    record::placed(patch);
    const uint64_t changed = record::revision();
    patch.restored = true;
    record::placed(patch);
    all = record::snapshot();
    check(all.places.size() == 1 && all.places[0].restored && all.places[0].count == 2 && record::revision() > changed,
          "a change put back is the same row");
    patch.at = 0x806;
    patch.bytes = 10;
    patch.restored = false;
    record::placed(patch);
    all = record::snapshot();
    check(all.places.size() == 1 && all.places[0].at == 0x800 && all.places[0].bytes == 16 && !all.places[0].restored,
          "overlapping changes are one row");
    patch.at = 0x900;
    patch.bytes = 4;
    record::placed(patch);
    check(record::snapshot().places.size() == 2, "a change elsewhere is another row");
}

// --- the mods' code changes ---------------------------------------------------------------------

static uint8_t g_code[0x4000], g_file[0x4000];
static uintptr_t g_kiln_lo = 0, g_kiln_hi = 0;
static std::vector<patches::Change> g_changes;
static int g_unwatched = 0;

static uintptr_t code_at(size_t off) { return reinterpret_cast<uintptr_t>(g_code) + off; }

static void reset_code() {
    for (size_t i = 0; i < sizeof g_code; ++i) g_code[i] = g_file[i] = static_cast<uint8_t>(i * 7);
    g_changes.clear();
    g_kiln_lo = g_kiln_hi = 0;
    patches::reset();
}

static void write(size_t off, std::initializer_list<uint8_t> bytes) {
    std::memcpy(g_code + off, std::data(bytes), bytes.size());
}

static void patching() {
    patches::Env env;
    env.text = code_at(0);
    env.text_size = sizeof g_code;
    env.read = [](uintptr_t at, void* out, size_t n) { return std::memcpy(out, reinterpret_cast<void*>(at), n), true; };
    env.original = [](uintptr_t at, void* out, size_t n) {
        return std::memcpy(out, g_file + (at - code_at(0)), n), true;
    };
    env.kilns = [](uintptr_t at, size_t n) { return at >= g_kiln_lo && at + n <= g_kiln_hi; };
    env.changed = [](const patches::Change& c) { g_changes.push_back(c); };
    env.unwatched = [](int) { ++g_unwatched; };
    patches::setup(env);

    check(patches::writable(0x40) && patches::writable(0x04) && patches::writable(0x140) && !patches::writable(0x20) &&
              !patches::writable(0x02),
          "the writable protections");

    reset_code();
    patches::opening(3, code_at(0x100), 16);
    write(0x104, {0xAA, 0xBB, 0xCC, 0xDD});
    patches::touched(3, code_at(0x100), 16, false);
    check(g_changes.size() == 1 && g_changes[0].mod == 3 && g_changes[0].at == code_at(0x104) && g_changes[0].before.size() == 4 &&
              g_changes[0].after[0] == 0xAA && g_changes[0].before[0] == g_file[0x104] && !g_changes[0].restored,
          "one run");
    g_changes.clear();
    patches::opening(3, code_at(0x100), 16);
    std::memcpy(g_code + 0x104, g_file + 0x104, 4);
    patches::touched(3, code_at(0x100), 16, false);
    check(g_changes.size() == 1 && g_changes[0].restored, "back to the game's own");

    reset_code();
    patches::opening(1, code_at(0x200), 64);
    write(0x200, {0x90});
    write(0x204, {0x90});  // near: one change
    write(0x230, {0x90});  // far: another
    patches::touched(1, code_at(0x200), 64, false);
    check(g_changes.size() == 2 && g_changes[0].before.size() == 5 && g_changes[1].at == code_at(0x230), "two runs");

    reset_code();
    patches::opening(1, code_at(0x300), 64);
    write(0x300, {0x91, 0x92});
    write(0x320, {0x93, 0x94});  // Kiln's: its own hook went in meanwhile
    g_kiln_lo = code_at(0x318), g_kiln_hi = code_at(0x330);
    patches::touched(1, code_at(0x300), 64, false);
    check(g_changes.size() == 1 && g_changes[0].at == code_at(0x300), "Kiln's bytes are not the mod's");

    reset_code();
    patches::opening(1, code_at(0x400), 64);
    write(0x400, {0xE9, 1, 2, 3, 4});  // the adapter's own jump
    patches::ours(code_at(0x400), 5);
    write(0x420, {0x95});
    patches::settle(1);
    check(g_changes.size() == 1 && g_changes[0].at == code_at(0x420), "our hook is not the mod's change");
    g_changes.clear();
    write(0x421, {0x96});
    patches::touched(1, 0, 0, true);  // a flush of everything
    check(g_changes.size() == 1 && g_changes[0].at == code_at(0x421), "settle keeps it open and reports only what is new");

    reset_code();
    check(!patches::opening(1, code_at(0x500), 8), "not open before");
    check(patches::opening(1, code_at(0x502), 4), "covered: open already");
    patches::opening(1, code_at(0x504), 16);  // grows the range, keeping what was there first
    write(0x500, {0x97});
    write(0x513, {0x98});
    patches::touched(1, code_at(0x500), 4, false);
    check(g_changes.size() == 2 && g_changes[0].before[0] == g_file[0x500], "overlapping opens are one range");
    g_changes.clear();
    patches::touched(1, code_at(0x500), 4, false);
    check(g_changes.empty(), "closed once compared");
    write(0x510, {0x9A});
    patches::touched(1, code_at(0x504), 16, false);
    check(g_changes.size() == 1 && g_changes[0].at == code_at(0x510), "closing a part leaves the rest watched");

    reset_code();
    patches::opening(1, code_at(0x500), 32);
    patches::touched(1, code_at(0x508), 8, false);  // the middle: open on both sides of it
    write(0x502, {0x9B});
    write(0x50A, {0x9C});
    write(0x518, {0x9D});
    check(patches::opening(1, code_at(0x518), 1) && !patches::opening(1, code_at(0x508), 4), "what is still open");
    patches::touched(1, 0, 0, true);
    check(g_changes.size() == 2 && g_changes[0].at + g_changes[1].at == code_at(0x502) + code_at(0x518),
          "both sides, and not what was written while closed");

    reset_code();
    patches::opening(2, code_at(0x600), 8);
    write(0x600, {0x99});
    patches::touched(7, code_at(0x600), 8, false);  // another mod's flush
    check(g_changes.empty(), "a mod sees only its own ranges");
    uint8_t data[16] = {};
    patches::opening(2, reinterpret_cast<uintptr_t>(data), 16);
    data[0] = 1;
    patches::touched(2, reinterpret_cast<uintptr_t>(data), 16, false);
    check(g_changes.empty(), "data outside the code is not looked at");
    patches::opening(2, code_at(0), ~size_t(0));  // clipped to the code
    check(g_unwatched == 0, "a range within the limits");

    static std::vector<uint8_t> big(patches::kMaxRange + 4096);
    env.text = reinterpret_cast<uintptr_t>(big.data());
    env.text_size = big.size();
    env.original = nullptr;  // g_file is as large as g_code
    patches::setup(env);
    patches::reset();
    g_changes.clear();
    patches::opening(2, env.text, big.size());
    big[0] = 1;
    patches::touched(2, env.text, big.size(), false);
    check(g_unwatched == 1 && g_changes.empty(), "a range too large is said, not kept");
    patches::opening(2, env.text, 64 * (patches::kMaxRuns + 1));
    for (size_t i = 0; i <= patches::kMaxRuns; ++i) big[i * 64] ^= 0xFF;
    patches::touched(2, env.text, 64 * (patches::kMaxRuns + 1), false);
    check(g_unwatched == 2 && g_changes.size() == patches::kMaxRuns, "more places than are told is said");
}

// --- the import tables --------------------------------------------------------------------------

static void parsing(const char* dlls) {
    testpe::Image im = testpe::make({
        {"KERNEL32.dll", {"GetModuleHandleW", "#17", "VirtualProtect", "GetProcAddress"}},
        {"api-ms-win-core-memory-l1-1-0.dll", {"VirtualProtectEx"}},
        {"USER32.dll", {"SetWindowLongPtrW"}, true},
    });
    std::vector<imports::Import> out;
    std::string why;
    check(imports::read_imports(im.bytes.data(), im.bytes.size(), out, why) && out.size() == 5, "normal and delay imports");
    check(out.size() == 5 && out[0].name == "GetModuleHandleW" && out[1].name == "VirtualProtect" &&
              out[0].slot == im.slot("KERNEL32.dll!GetModuleHandleW") && out[1].slot == im.slot("KERNEL32.dll!VirtualProtect") &&
              !out[0].delay && out[4].delay && out[4].slot == im.slot("USER32.dll!SetWindowLongPtrW"),
          "their slots");
    check(imports::image_size(im.bytes.data(), 0x400) == testpe::kSize, "SizeOfImage from the headers");

    for (size_t cut : {size_t(0x10), size_t(0x90), size_t(0x205), size_t(0x1001), size_t(0x1040)}) {
        std::vector<uint8_t> part(im.bytes.begin(), im.bytes.begin() + static_cast<std::ptrdiff_t>(cut));
        check(!imports::read_imports(part.data(), part.size(), out, why) && !why.empty(), "a truncated image");
    }
    testpe::Image wild = im;
    wild.put<uint32_t>(testpe::kImports + 12, 0xFFFFFF00u);  // the DLL name
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why), "a wild name");
    wild = im;
    wild.put<uint32_t>(testpe::kImports, 0xFFFFFFF0u);  // the name table
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why), "a wild name table");
    wild = im;
    wild.put<uint32_t>(testpe::kImports + 16, testpe::kSize - 4);  // the address table
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why), "a wild address table");
    wild = im;
    wild.put<uint32_t>(testpe::kImports + 16, testpe::kData + 0x44);
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why), "an address table across two pages at once");
    wild = im;
    wild.put<uint32_t>(0x3C, 0xFFFFFFF0u);
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why), "a wild header offset");
    wild = im;
    wild.put<uint32_t>(testpe::kImports + 12, 0);  // an address table, no DLL
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why), "a broken entry");
    wild = im;
    constexpr uint32_t endless = 0x4000;  // more entries than a DLL has, none of them the last
    wild.put<uint32_t>(0x80 + 24 + 112 + 8, endless);
    for (uint32_t i = 0; i <= imports::kMaxDlls; ++i) {
        wild.put<uint32_t>(endless + i * 20 + 12, testpe::kData);
        wild.put<uint32_t>(endless + i * 20 + 16, testpe::kData + 0x40);
    }
    check(!imports::read_imports(wild.bytes.data(), wild.bytes.size(), out, why) && why == "the import table does not end",
          "a table without an end");

    check(imports::watched_dll("KERNEL32.DLL") && imports::watched_dll("kernelbase.dll") && imports::watched_dll("user32.dll") &&
              imports::watched_dll("API-MS-Win-Core-Memory-L1-1-0.dll") && !imports::watched_dll("ntdll.dll") &&
              !imports::watched_dll("mykernel32.dll"),
          "the DLLs whose functions are bound");
    for (const char* name : {"kiln-greeneye.dll", "KILN-GREENEYE.DLL", "kiln-greeneye", "C:\\g\\kiln\\plugins\\Kiln-Greeneye.dll",
                             "kiln/plugins/kiln-greeneye"})
        check(imports::names_bridge(name), name);
    check(imports::names_bridge(L"kiln-greeneye.dll") && imports::names_bridge(L"D:\\x\\kiln-greeneye"), "wide names");
    for (const char* name : {"kiln-greeneye.dll.bak", "kiln-core.dll", "kiln-greeneye2", "kiln-greeneye\\x.dll", ""})
        check(!imports::names_bridge(name), name);
    check(!imports::names_bridge(static_cast<const char*>(nullptr)) && !imports::names_bridge(L"kiln-greeney\x4e2d"), "no name");

    // Released builds of the mods, when the test is given them: read as data, never loaded.
    if (!dlls || !*dlls) {
        std::printf("no real DLLs (GREENEYE_MOD_DLLS unset)\n");
        return;
    }
    size_t files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dlls)) {
        if (entry.path().extension() != ".dll") continue;
        ++files;
        const std::vector<uint8_t> image = testpe::map_file(entry.path().string());
        const bool read = !image.empty() && imports::read_imports(image.data(), image.size(), out, why);
        bool handle = false;
        size_t bound = 0;
        for (const auto& imp : out) {
            if (!imports::watched_dll(imp.dll)) continue;
            handle |= imp.name == "GetModuleHandleW";
            bound += imp.name == "VirtualProtect" || imp.name == "FlushInstructionCache" || imp.name == "SetWindowLongPtrW" ||
                     imp.name == "SetWindowsHookExW" || imp.name.starts_with("GetModuleHandle");
        }
        if (!read || !handle) std::printf("%s: %s\n", entry.path().filename().string().c_str(), why.c_str());
        check(read && handle && bound >= 2, "a released mod's imports");
    }
    std::printf("read the imports of %zu released DLL(s)\n", files);
}

// --- the report ---------------------------------------------------------------------------------

static void reporting(const char* knowledge_dir) {
    record::clear();
    report::forget_writes();
    constexpr uintptr_t base = 0x140000000;
    const std::map<uintptr_t, std::string> names = {
        {base + 0x1000, "rules.glideStep"}, {base + 0x2000, "world.playerSystem"}, {base + 0x3000, "ui.playStateUi"},
        {base + 0x4000, "ui.hintRow"}};
    auto p = place("air-time", 1, record::Route::Wrap, base + 0x3000);
    record::placed(p);
    record::placed(place("air-time", 1, record::Route::Link, base + 0x5000));
    p = place("air-time", 1, record::Route::Foreign, 0x7ff000001000);
    p.module = "XInput1_4.dll";
    p.function = 0;
    record::placed(p);
    p = place("air-time", 1, record::Route::CallSite, base + 0x2100, true);  // in world.playerSystem, calls ui.hintRow
    p.function = base + 0x4000;
    record::placed(p);
    record::placed(place("air-time", 1, record::Route::OwnJump, base + 0x6000));
    p = place("air-time", 1, record::Route::Refused, base + 0x7000);
    p.why = "the bytes there are not an instruction";
    record::placed(p);
    p = place("air-time", 1, record::Route::Patch, base + 0x2200);
    p.bytes = 4;
    record::placed(p);
    record::looked_up("air-time", 1, "48 89 5C 24", base + 0x3000);
    record::looked_up("air-time", 1, "DE AD", 0);
    uint8_t to_hint_row[5] = {0xE8};  // at base + 0x100, to ui.hintRow
    const int32_t rel = 0x4000 - 0x105;
    std::memcpy(to_hint_row + 1, &rel, 4);
    record::read_code("air-time", 1, base + 0x100, to_hint_row, 5);
    record::noted("air-time", 1, "listens to the game window itself");

    // What was there before: the game's bytes at the call site, a jump into another DLL at the own jump's place.
    const uint8_t original[4] = {1, 2, 3, 4};
    report::wrote(base + 0x2101, original, 4);
    uint8_t foreign[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    const uint64_t other = 0x7fee00001234;
    std::memcpy(foreign + 2, &other, 8);
    report::wrote(base + 0x6000, foreign, sizeof foreign);
    report::wrote(base + 0x2200, original, 4);

    report::Env env;
    env.image = base;
    env.name = [&](uintptr_t at) {
        auto it = names.find(at);
        return it == names.end() ? std::string() : it->second;
    };
    env.start = [](uintptr_t at) { return at >= base ? at & ~uintptr_t(0xFFF) : 0; };
    env.original = [&](uintptr_t at, void* out, size_t n) {
        static const uint8_t site[4] = {1, 2, 3, 4};
        std::memset(out, 0x55, n);
        if ((at == base + 0x2101 || at == base + 0x2200) && n == 4) std::memcpy(out, site, 4);
        return true;
    };
    env.live = [](uintptr_t at, void* out, size_t n) {  // what jumps away from there now
        const uint64_t to = at == base + 0x5000 ? 0x7fee00005000 : at == base + 0x7000 ? 0x7fee00001234 : 0;
        uint8_t jump[16] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
        std::memcpy(jump + 2, &to, 8);
        std::memcpy(out, jump, n < sizeof jump ? n : sizeof jump);
        return to != 0;
    };
    env.state = [](uintptr_t at, size_t) {  // as live: nothing is known outside the exe
        return at < base || at >= base + 0x100000 ? -1 : at == base + 0x5000 || at == base + 0x7000 ? 2 : 1;
    };
    env.module = [](uintptr_t at) {
        return std::string(at == 0x7fee00001234   ? "othermod.dll"
                           : at == 0x7fee00005000 ? "Kiln-Core.dll"
                           : at == 0x7ff000001000 ? "XInput1_4.dll"
                                                  : "");
    };

    env.base = [](uintptr_t at) {
        return at >= base && at < base + 0x100000 ? base : at >= 0x7ff000000000 && at < 0x7ff000100000 ? 0x7ff000000000 : uintptr_t(0);
    };

    const json knowledge = json::parse(R"([{"format":1,"id":"air-time","name":"Air Time","version":"1.0.3",
        "writes":[{"name":"velocity","side":"both"},{"name":"stamina","side":"both"},{"name":"mana","side":"both"},
                  {"name":"server thing","side":"server"}],
        "features":[{"what":"No stamina use","side":"both","fields":[
            {"ref":"playerState.attributes.stamina","how":"writes in place"},
            {"ref":"localPlayer.entity","how":"reads"}]}]}])");
    report::Header header{"0.1.0", "0.2.76", "abc", true, false, 7};
    std::vector<report::Mod> mods = {{"air-time", "Air Time", "1.4.0", "started", "", 1, 0},
                                     {"other", "Other", "1.0", "failed", "no GreeneyeModStart", 0, -1}};
    const json doc = report::build(header, mods, record::snapshot(), knowledge, env);
    check(doc["format"] == 1 && doc["adapter"] == "0.1.0" && doc["kiln"] == "0.2.76" && doc["side"] == "client" &&
              doc["game"]["exe"] == "abc" && doc["mods"].size() == 2,
          "the report's head");
    const json& mod = doc["mods"][0];
    check(mod["places"].size() == 6 && mod["codeChanges"].size() == 1, "every place of the mod");
    std::map<std::string, json> by_route;
    for (const json& row : mod["places"]) by_route[row["route"]] = row;
    check(by_route["function"]["function"] == "ui.playStateUi" && by_route["function"]["where"] == "ui.playStateUi" &&
              by_route["function"]["before"] == "game",
          "a wrapped function");
    check(by_route["hook chain"]["where"] == "at +0x5000" && !by_route["hook chain"].contains("function") &&
              by_route["hook chain"]["before"] == "changed" && by_route["hook chain"]["changedBy"] == "",
          "a link over another hook: Kiln's own jump does not say whose it was");
    check(by_route["other DLL"]["module"] == "XInput1_4.dll" && !by_route["other DLL"].contains("function") &&
              !by_route["other DLL"].contains("before"),
          "another DLL: no name, and nothing said about what was there");
    check(by_route["other DLL"]["offset"] == "XInput1_4.dll+0x1000" && by_route["other DLL"]["where"] == "at XInput1_4.dll+0x1000" &&
              by_route["own jump"]["offset"] == "+0x6000",
          "offsets into the module, not addresses of this computer");
    check(by_route["call site"]["where"] == "one call of ui.hintRow in world.playerSystem" &&
              by_route["call site"]["function"] == "ui.hintRow" && by_route["call site"]["before"] == "game",
          "one call");
    check(by_route["own jump"]["before"] == "changed" && by_route["own jump"]["changedBy"] == "othermod.dll",
          "what had patched a place first");
    check(by_route["refused"]["why"] == "the bytes there are not an instruction" &&
              by_route["refused"]["changedBy"] == "othermod.dll",
          "a refused place, and what sits there");
    check(mod["codeChanges"][0]["where"] == "in world.playerSystem" && mod["codeChanges"][0]["bytes"] == 4 &&
              mod["codeChanges"][0]["before"] == "game",
          "a code change");
    check(mod["found"] == 1 && mod["notFound"].size() == 1 && mod["notFound"][0]["pattern"] == "DE AD", "lookups");
    check(mod["readCalls"] == json::array({"ui.hintRow"}) && mod["notes"].size() == 1, "calls read and notes");
    check(mod["readVersion"] == "1.0.3" && mod["sameVersion"] == false &&
              mod["writesInPlace"].size() == 1 && mod["writesInPlace"][0]["ref"] == "playerState.attributes.stamina" &&
              mod["writes"] == json::array({"velocity", "stamina", "mana"}),
          "what the knowledge says, for this side");
    mods[0].generation = 2;
    const json reloaded = report::build(header, {mods[0]}, record::snapshot(), knowledge, env)["mods"][0];
    check(reloaded["places"].empty() && reloaded["codeChanges"].size() == 1,
          "after a reload the places of the generation before are gone, its changes of the code are not");
    check(reloaded.value("passThrough", json::array()).size() == 5 &&
              reloaded["passThrough"][0]["generation"] == 1,
          "the five old hooks still installed are listed separately, excluding the refusal and patch");
    auto whole = place("air-time", 2, record::Route::Wrap, base + 0x2110, true);
    whole.function = base + 0x5000;  // changed here, but the call itself was untouched
    auto raw = place("air-time", 2, record::Route::Link, base + 0x2120, true);
    raw.function = base + 0x1000;
    auto snapshot = record::snapshot();
    snapshot.places.push_back(whole);
    snapshot.places.push_back(raw);
    const auto both = report::build(header, {mods[0]}, snapshot, knowledge, env)["mods"][0]["places"];
    check(both[0]["offset"] == "+0x2110" && both[0].value("hookOffset", "") == "+0x5000" &&
              both[0]["before"] == "changed" && both[0].value("where", "").find("call left intact") != std::string::npos,
          "the requested call and the actual function hook are distinct, including the before check");
    check(both[1]["offset"] == "+0x2120" && both[1].value("hookOffset", "") == "+0x1000" &&
              !by_route["call site"].contains("hookOffset"), "a whole-function raw link also reports both addresses");
    check(doc["mods"][1]["status"] == "failed" && doc["mods"][1]["places"].empty() && !doc["mods"][1].contains("writes"),
          "a mod nothing is known about");
    check(report::line(mod) ==
              "Air Time 1.4.0: 2 of 5 places by Kiln name (1 function, 1 single call); 1 code patch; 1 refused; "
              "version 1.0.3 writes velocity, stamina and mana itself",
          report::line(mod).c_str());
    json same = mod;
    same["sameVersion"] = true;
    check(report::line(same).ends_with("; writes velocity, stamina and mana itself"), "the version that was read");

    // The fields a mod writes by itself, said to Kiln's Gate as its own.
    const json writes = json::parse(R"([{"id": "writer", "inPlace": [{"ref": "playerState[*].velocity.x", "side": "client"},
        {"ref": "playerState[*].attributes.mana", "side": "both"}, {"ref": "playerState[*].pendingFallDamage", "side": "server"}]},
        {"id": "quiet"}])");
    check(report::in_place(writes, "writer", false) ==
              std::vector<std::string>{"playerState[*].velocity.x", "playerState[*].attributes.mana"},
          "a mod's writes on the client");
    check(report::in_place(writes, "writer", true) ==
              std::vector<std::string>{"playerState[*].attributes.mana", "playerState[*].pendingFallDamage"},
          "and on the server");
    check(report::in_place(writes, "quiet", false).empty() && report::in_place(writes, "unknown", false).empty(),
          "a mod nothing is known of declares nothing");
    static std::vector<std::string> said;
    said.clear();
    KilnGateApi gate{};
    gate.declare_in_place = [](KilnOwner owner, KilnStr ref) -> KilnResult {
        const std::string field(ref.ptr, ref.len);
        said.push_back(std::to_string(owner) + " " + field);
        return field.find("velocity") == std::string::npos ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    check(report::declare_in_place(gate, 41, {"playerState[*].attributes.mana"}).empty() &&
              said == std::vector<std::string>{"41 playerState[*].attributes.mana"},
          "declared for the mod's owner");
    const std::string refused =
        report::declare_in_place(gate, 41, {"playerState[*].velocity.x", "playerState[*].attributes.mana", "a.velocity"});
    check(refused.find("playerState[*].velocity.x") != std::string::npos && refused.find("a.velocity") != std::string::npos &&
              refused.find('\n') == std::string::npos && said.size() == 4,
          "what the Gate does not take is one line");

    // A call taken through Kiln's wrapper on it: the game's own, whatever the adapter wrote over Kiln's call since.
    record::clear();
    p = place("named", 1, record::Route::Call, base + 0x2300, true);
    p.function = base + 0x4000;
    record::placed(p);
    const uint8_t later[4] = {9, 9, 9, 9};
    report::wrote(base + 0x2301, later, 4);
    const json named =
        report::build(header, {{"named", "Named", "1", "started", "", 1, 0}}, record::snapshot(), knowledge, env)["mods"][0];
    check(named["places"].size() == 1 && named["places"][0]["route"] == "named call" &&
              named["places"][0]["where"] == "one call of ui.hintRow in world.playerSystem" && named["places"][0]["before"] == "game",
          "a named call in the report");
    check(report::line(named).find("1 of 1 place by Kiln name (1 single call)") != std::string::npos, "and in the mod's line");

    // Used functions a mod calls itself: side-filtered from knowledge, recorded, shown in the report and summary line.
    const json call_knowledge = json::parse(R"([
        {"id": "caller", "calls": [
            {"id": "ui.dispatchCommand", "side": "client"},
            {"id": "queries.voxelRay", "side": "both"},
            {"id": "world.markWritten", "side": "server"}]},
        {"id": "none"}])");
    check(report::calls_of(call_knowledge, "caller", false) ==
              std::vector<std::string>{"queries.voxelRay", "ui.dispatchCommand"},
          "a mod's called functions on the client");
    check(report::calls_of(call_knowledge, "caller", true) ==
              std::vector<std::string>{"queries.voxelRay", "world.markWritten"},
          "and on the server");
    check(report::calls_of(call_knowledge, "none", false).empty() && report::calls_of(call_knowledge, "unknown", false).empty(),
          "a mod that calls nothing and an unknown one");

    report::forget_used();
    const uint64_t rev0 = report::used_revision();
    report::note_used({"air-time", "queries.voxelRay", true, ""});
    const uint64_t rev1 = report::used_revision();
    report::note_used({"air-time", "queries.voxelRay", true, ""});  // identical: no revision bump
    report::note_used({"air-time", "ui.button", false, "internal function (left out of Kiln's log to keep it readable)", true});
    report::note_used({"air-time", "ui.uiScopeClose", false, "Kiln does not allow calling it"});
    const auto used_snap = report::used_snapshot();
    check(rev1 > rev0 && report::used_revision() == rev1 + 2 && used_snap.size() == 3, "used functions recorded with revision");
    const json with_used = report::build(header, {{"air-time", "Air Time", "1.4.0", "started", "", 1, 0}},
                                         record::snapshot(), knowledge, env, used_snap)["mods"][0];
    check(with_used.contains("usedFunctions") && with_used["usedFunctions"].size() == 3 &&
              with_used["usedFunctions"][0]["function"] == "queries.voxelRay" &&
              with_used["usedFunctions"][0]["bound"] == true && !with_used["usedFunctions"][0].contains("why") &&
              with_used["usedFunctions"][1]["function"] == "ui.button" &&
              with_used["usedFunctions"][1]["bound"] == false &&
              with_used["usedFunctions"][2]["function"] == "ui.uiScopeClose" &&
              with_used["usedFunctions"][2]["why"] == "Kiln does not allow calling it",
          "usedFunctions in report JSON");
    check(report::line(with_used).find("; calls 3 functions itself (1 told to Kiln, 1 internal, 1 refused)") != std::string::npos,
          "partial bound count in mod's log line");
    const json all_bound = report::build(header, {{"air-time", "Air Time", "1.4.0", "started", "", 1, 0}},
                                         record::snapshot(), knowledge, env,
                                         {{"air-time", "queries.voxelRay", true, ""}})["mods"][0];
    check(report::line(all_bound).find("; calls 1 function itself (told to Kiln)") != std::string::npos,
          "all bound count in mod's log line");
    report::forget_used();

    // The files the DLL carries parse, and the report takes every one of them.
    if (!knowledge_dir) return;
    json all = json::array();
    for (const auto& entry : std::filesystem::directory_iterator(knowledge_dir)) {
        if (entry.path().extension() != ".json") continue;
        std::ifstream f(entry.path());
        all.push_back(json::parse(f, nullptr, false));
        check(all.back().is_object() && all.back()["format"] == 1 && all.back()["features"].size() > 0, "a knowledge file");
    }
    check(all.size() == 12, "twelve knowledge files");
    check(!report::calls_of(all, "air-time", false).empty() && report::calls_of(all, "air-time", true).empty(),
          "real air-time calls on client only");
    const auto mt_srv = report::calls_of(all, "map-teleport", true);
    check(!mt_srv.empty() && std::find(mt_srv.begin(), mt_srv.end(), "ui.dispatchCommand") == mt_srv.end(),
          "real map-teleport never calls ui.dispatchCommand on server");
    std::vector<report::Mod> every;
    for (const json& k : all) every.push_back({k["id"], k["name"], k["version"], "started", "", 1, 0});
    const json full = report::build(header, every, record::snapshot(), all, env);
    for (const json& m : full["mods"]) check(m["sameVersion"] == true && !report::line(m).empty(), "each mod's line");
}

int main(int argc, char** argv) {
    records();
    patching();
    parsing(std::getenv("GREENEYE_MOD_DLLS"));
    reporting(argc > 1 ? argv[1] : nullptr);
    std::printf("record: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
