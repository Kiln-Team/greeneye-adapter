// SPDX-License-Identifier: MIT
// rehearsal.dll: entry target of the rewritten enshrouded.exe (.reh section).
// Restores the exe's original import directory and IAT (for standard Windows DLLs), snapshots .text,
// loads greeneye-adapter.dll with the stand-in Kiln, runs solo/all/reload rehearsal, inspects IAT bindings,
// scans original .text for notFound patterns (0 vs >1 matches), diffs live .text byte-for-byte against
// greeneye-adapter.json, and writes one complete JSON summary before ExitProcess.
#include "rehearsal_kiln.h"

#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "imports/pe_imports.h"
#include "kiln_native.h"
#include "nlohmann/json.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string env_str(const wchar_t* name) {
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (!n || n >= std::size(buf)) return {};
    const int u8 = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (u8 <= 0) return {};
    std::string out(static_cast<size_t>(u8), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), out.data(), u8, nullptr, nullptr);
    return out;
}

std::wstring env_wstr(const wchar_t* name) {
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (n && n < std::size(buf)) ? std::wstring(buf, n) : std::wstring();
}

std::string to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string read_text_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string hex_rva(uint64_t rva) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "+0x%llx", static_cast<unsigned long long>(rva));
    return buf;
}

std::string hex_bytes(const uint8_t* p, size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    const size_t cap = std::min<size_t>(n, 32);
    std::string out;
    out.reserve(cap * 2);
    for (size_t i = 0; i < cap; ++i) {
        out.push_back(kHex[p[i] >> 4]);
        out.push_back(kHex[p[i] & 0xF]);
    }
    return out;
}

bool parse_plus_hex(const std::string& s, uint64_t& out) {
    if (s.size() < 4 || s[0] != '+' || s[1] != '0' || (s[2] != 'x' && s[2] != 'X')) return false;
    char* end = nullptr;
    out = std::strtoull(s.c_str() + 3, &end, 16);
    return end && *end == '\0';
}

// Crash reporting state (updated by unhandled exception filter or SEH around init).
fs::path g_out_path;
std::string g_mode = "all";
std::string g_solo_mod;

json describe_crash(DWORD code, uintptr_t addr) {
    HMODULE mod = nullptr;
    std::string mod_name = "<unknown>";
    uint64_t off = addr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &mod) && mod) {
        wchar_t path[1024] = {};
        const DWORD n = GetModuleFileNameW(mod, path, 1024);
        if (n && n < 1024) {
            const wchar_t* slash = wcsrchr(path, L'\\');
            mod_name = to_utf8(slash ? slash + 1 : path);
        }
        off = addr - reinterpret_cast<uintptr_t>(mod);
    }
    char code_buf[32], off_buf[32];
    std::snprintf(code_buf, sizeof code_buf, "0x%08lX", code);
    std::snprintf(off_buf, sizeof off_buf, "0x%llx", static_cast<unsigned long long>(off));
    return json{{"code", code_buf}, {"module", mod_name}, {"offset", off_buf}};
}

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* ep) {
    if (!g_out_path.empty() && ep && ep->ExceptionRecord) {
        const auto addr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
        json doc = {
            {"mode", g_mode},
            {"exitCode", 139},
            {"crashes", json::array({describe_crash(ep->ExceptionRecord->ExceptionCode, addr)})},
        };
        if (!g_solo_mod.empty()) doc["mod"] = g_solo_mod;
        std::ofstream out(g_out_path, std::ios::binary | std::ios::trunc);
        out << doc.dump(2) << "\n";
        out.flush();
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// Restores PE IMPORT/IAT directories from RehearsalInfo and resolves every loadable Windows DLL into the original IAT.
json restore_original_imports(uint8_t* base, const rehearsal::RehearsalInfo& info) {
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const size_t img_size = nt->OptionalHeader.SizeOfImage;

    DWORD old = 0;
    if (VirtualProtect(base, nt->OptionalHeader.SizeOfHeaders, PAGE_READWRITE, &old)) {
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] = {info.orig_import_va, info.orig_import_size};
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT] = {info.orig_iat_va, info.orig_iat_size};
        VirtualProtect(base, nt->OptionalHeader.SizeOfHeaders, old, &old);
    }

    json loaded = json::array(), skipped = json::array();
    size_t resolved_count = 0, missing_procs = 0;
    if (!info.orig_import_va || info.orig_import_va >= img_size) {
        return json{{"loadedDlls", loaded}, {"skippedDlls", skipped}, {"resolvedImports", 0}, {"missingProcs", 0}};
    }

    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + info.orig_import_va);
    for (; desc->Name || desc->FirstThunk; ++desc) {
        if (!desc->Name || desc->Name >= img_size || !desc->FirstThunk || desc->FirstThunk >= img_size) break;
        const char* dll_name = reinterpret_cast<const char*>(base + desc->Name);
        HMODULE mod = LoadLibraryA(dll_name);
        if (!mod) {
            skipped.push_back(dll_name);
            continue;
        }
        loaded.push_back(dll_name);
        const uint32_t ilt_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        const auto* ilt = reinterpret_cast<const uint64_t*>(base + ilt_rva);
        auto* iat = reinterpret_cast<uint64_t*>(base + desc->FirstThunk);
        size_t count = 0;
        while (ilt[count] != 0) ++count;
        if (!count) continue;
        DWORD iat_old = 0;
        if (!VirtualProtect(iat, count * sizeof(uint64_t), PAGE_READWRITE, &iat_old)) continue;
        for (size_t i = 0; i < count; ++i) {
            const uint64_t entry = ilt[i];
            FARPROC proc = nullptr;
            if (entry & (1ull << 63)) {
                proc = GetProcAddress(mod, MAKEINTRESOURCEA(entry & 0xFFFFu));
            } else if (entry + 2 < img_size) {
                proc = GetProcAddress(mod, reinterpret_cast<const char*>(base + entry + 2));
            }
            if (proc) {
                iat[i] = reinterpret_cast<uintptr_t>(proc);
                ++resolved_count;
            } else {
                ++missing_procs;
            }
        }
        VirtualProtect(iat, count * sizeof(uint64_t), iat_old, &iat_old);
    }
    return json{{"loadedDlls", loaded},
                {"skippedDlls", skipped},
                {"resolvedImports", resolved_count},
                {"missingProcs", missing_procs}};
}

// Counts exact occurrences of a Greeneye hex/wildcard pattern in orig_text (0 = missing, >=2 = ambiguous).
size_t count_pattern_matches(const std::vector<uint8_t>& text, const std::string& pattern) {
    std::vector<int> pat;
    size_t i = 0;
    while (i < pattern.size()) {
        while (i < pattern.size() && std::isspace(static_cast<unsigned char>(pattern[i]))) ++i;
        if (i >= pattern.size()) break;
        if (pattern[i] == '?') {
            pat.push_back(-1);
            while (i < pattern.size() && !std::isspace(static_cast<unsigned char>(pattern[i]))) ++i;
        } else {
            if (i + 1 >= pattern.size()) return 0;
            auto hexv = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int hi = hexv(pattern[i]), lo = hexv(pattern[i + 1]);
            if (hi < 0 || lo < 0) return 0;
            pat.push_back((hi << 4) | lo);
            i += 2;
        }
    }
    if (pat.empty() || pat.size() > text.size()) return 0;
    // Pick first concrete byte to anchor scan quickly.
    size_t anchor = 0;
    while (anchor < pat.size() && pat[anchor] < 0) ++anchor;
    if (anchor == pat.size()) return text.size() - pat.size() + 1;
    const uint8_t needle = static_cast<uint8_t>(pat[anchor]);
    const size_t limit = text.size() - pat.size();
    size_t matches = 0;
    for (size_t pos = 0; pos <= limit;) {
        const void* hit = std::memchr(text.data() + pos + anchor, needle, limit - pos + 1);
        if (!hit) break;
        pos = static_cast<size_t>(static_cast<const uint8_t*>(hit) - text.data()) - anchor;
        bool ok = true;
        for (size_t k = 0; k < pat.size(); ++k) {
            if (pat[k] >= 0 && text[pos + k] != static_cast<uint8_t>(pat[k])) {
                ok = false;
                break;
            }
        }
        if (ok) ++matches;
        ++pos;
    }
    return matches;
}

// Inspects IAT slots of loaded mod DLLs under <game>\greeneye\ to list which imports point into greeneye-adapter.dll.
json collect_bound_imports(const fs::path& game_dir, HMODULE adapter_mod) {
    json out = json::object();
    if (!adapter_mod) return out;
    const auto adapter_lo = reinterpret_cast<uintptr_t>(adapter_mod);
    const size_t adapter_sz = kgreeneye::imports::image_size(reinterpret_cast<const uint8_t*>(adapter_mod), 0x1000);
    const uintptr_t adapter_hi = adapter_lo + adapter_sz;
    const std::string ge_prefix = lower_ascii(to_utf8((game_dir / L"greeneye").wstring())) + "\\";

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return out;
    MODULEENTRY32W me{};
    me.dwSize = sizeof me;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        const std::string full = to_utf8(me.szExePath);
        const std::string low = lower_ascii(full);
        if (low.rfind(ge_prefix, 0) != 0) continue;
        // Extract mod folder id right after greeneye\ .
        const std::string rest = full.substr(ge_prefix.size());
        const size_t sep = rest.find_first_of("\\/");
        const std::string mod_id = sep == std::string::npos ? rest : rest.substr(0, sep);
        const auto* img = reinterpret_cast<const uint8_t*>(me.modBaseAddr);
        const size_t sz = kgreeneye::imports::image_size(img, 0x1000);
        if (!sz) continue;
        std::vector<kgreeneye::imports::Import> imps;
        std::string why;
        if (!kgreeneye::imports::read_imports(img, sz, imps, why)) continue;
        std::set<std::string> bound;
        for (const auto& imp : imps) {
            if (imp.slot + 8 > sz) continue;
            uintptr_t ptr = 0;
            std::memcpy(&ptr, img + imp.slot, sizeof ptr);
            if (ptr >= adapter_lo && ptr < adapter_hi) bound.insert(imp.dll + "!" + imp.name);
        }
        json arr = json::array();
        for (const auto& s : bound) arr.push_back(s);
        // If hot reload loaded multiple generations, keep the latest non-empty or merge uniquely.
        if (!out.contains(mod_id) || arr.size() >= out[mod_id].size()) out[mod_id] = std::move(arr);
    }
    CloseHandle(snap);
    return out;
}

__declspec(noinline) int call_adapter_init(KilnNativeInitFn init_fn, const KilnNativeContext* ctx, bool* crashed,
                                           DWORD* crash_code, uintptr_t* crash_addr) {
    *crashed = false;
    __try {
        return init_fn(ctx);
    } __except (
        *crash_code = GetExceptionInformation()->ExceptionRecord->ExceptionCode,
        *crash_addr = reinterpret_cast<uintptr_t>(GetExceptionInformation()->ExceptionRecord->ExceptionAddress),
        EXCEPTION_EXECUTE_HANDLER) {
        *crashed = true;
        return -1;
    }
}

// Byte-for-byte .text diff strictly accounted against greeneye-adapter.json places/codeChanges, adapterPlaces, and
// (in reload mode) permanent generation-1 pass-through hooks that generation 2 no longer binds.
json compute_text_diff(uintptr_t image_base, uintptr_t text_base, const std::vector<uint8_t>& orig_text,
                       const json& report_doc, const json& gen1_report, const rehearsal::StandInKiln& kiln) {
    const size_t text_size = orig_text.size();
    const uint32_t text_rva = static_cast<uint32_t>(text_base - image_base);
    const auto* live = reinterpret_cast<const uint8_t*>(text_base);

    const auto code_recs = kiln.code_records();
    const auto note_recs = kiln.note_records();
    const auto adp_recs = kiln.adapter_places();
    const auto* gf = static_cast<const KilnGateFunctionsApi*>(
        kiln.api()->service({KILN_GATE_FUNCTIONS_SERVICE, std::strlen(KILN_GATE_FUNCTIONS_SERVICE)}, 1));
    std::map<uintptr_t, rehearsal::CodeRecord> kiln_by_addr;
    for (const auto& r : code_recs) kiln_by_addr[r.address] = r;

    std::vector<uint8_t> covered(text_size, 0);
    std::vector<uint8_t> passthrough_covered(text_size, 0);
    std::vector<uint8_t> adp_covered(text_size, 0);
    auto mark = [&](std::vector<uint8_t>& map, uint64_t rva, size_t n) {
        if (rva < text_rva) return;
        const size_t off = static_cast<size_t>(rva - text_rva);
        if (off >= text_size) return;
        const size_t end = std::min<size_t>(text_size, off + n);
        for (size_t i = off; i < end; ++i) map[i] = 1;
    };

    auto apply_report = [&](const json& doc, std::vector<uint8_t>& map) {
        if (!doc.is_object() || !doc.contains("mods") || !doc["mods"].is_array()) return;
        for (const json& mod : doc["mods"]) {
            for (const json& p : mod.value("places", json::array())) {
                const std::string route = p.value("route", std::string());
                if (route == "refused") continue;
                uint64_t rva = 0;
                if (!parse_plus_hex(p.value("offset", std::string()), rva)) continue;
                const uintptr_t addr = image_base + rva;
                if (route == "function" && p.value("call", false) && p.contains("function") && gf && gf->find) {
                    // WholeCall: hot.cpp leaves the call site untouched and wraps the callee function named by `function`.
                    const std::string fn_id = p.value("function", std::string());
                    KilnGameFuncInfo fi{};
                    fi.size = sizeof fi;
                    if (!fn_id.empty() && gf->find({fn_id.data(), fn_id.size()}, &fi) == KILN_OK && fi.address) {
                        auto it = kiln_by_addr.find(fi.address);
                        if (it != kiln_by_addr.end()) mark(map, fi.address - image_base, it->second.length);
                    }
                } else if (route == "function" || route == "hook chain" || route == "named call") {
                    auto it = kiln_by_addr.find(addr);
                    if (it != kiln_by_addr.end()) mark(map, rva, it->second.length);
                } else if (route == "call site") {
                    mark(map, rva + 1, 4);
                } else if (route == "own jump") {
                    for (const auto& nr : note_recs) {
                        if (nr.address >= addr && nr.address < addr + 32 && nr.length <= 32) {
                            mark(map, nr.address - image_base, nr.length);
                        }
                    }
                }
            }
            for (const json& c : mod.value("codeChanges", json::array())) {
                uint64_t rva = 0;
                if (!parse_plus_hex(c.value("offset", std::string()), rva)) continue;
                const size_t n = c.value("bytes", size_t{0});
                mark(map, rva, n);
            }
        }
    };

    apply_report(report_doc, covered);
    if (!gen1_report.is_null()) apply_report(gen1_report, passthrough_covered);

    // Adapter-owned places (e.g. hot-reload safe point, or adapter wrappers on ui.dispatchCommand) are checked against
    // tests/rehearsal_expected.json's "adapter" section by tools/rehearsal_check.py.
    for (const auto& r : adp_recs) {
        if (r.address >= text_base && r.address < text_base + text_size) {
            mark(adp_covered, r.address - image_base, r.length);
        }
    }

    size_t changed_bytes = 0, changed_runs = 0;
    json unaccounted = json::array();
    json passthrough_runs = json::array();
    size_t i = 0;
    while (i < text_size) {
        if (live[i] == orig_text[i]) {
            ++i;
            continue;
        }
        ++changed_runs;
        size_t j = i;
        while (j < text_size && live[j] != orig_text[j]) ++j;
        changed_bytes += (j - i);

        size_t k = i;
        while (k < j) {
            if (covered[k] || adp_covered[k]) {
                ++k;
                continue;
            }
            if (passthrough_covered[k]) {
                size_t m = k;
                while (m < j && !covered[m] && !adp_covered[m] && passthrough_covered[m]) ++m;
                const uint64_t rva = text_rva + k;
                const uintptr_t addr = image_base + rva;
                json entry = {{"rva", hex_rva(rva)}, {"bytes", m - k}};
                for (const auto& r : code_recs)
                    if (addr < r.address + r.length && r.address < addr + (m - k)) {
                        entry["label"] = r.label;
                        break;
                    }
                passthrough_runs.push_back(std::move(entry));
                k = m;
                continue;
            }
            size_t m = k;
            while (m < j && !covered[m] && !adp_covered[m] && !passthrough_covered[m]) ++m;
            const uint64_t rva = text_rva + k;
            const uintptr_t addr = image_base + rva;
            json entry = {
                {"rva", hex_rva(rva)},
                {"bytes", m - k},
                {"origHex", hex_bytes(orig_text.data() + k, m - k)},
                {"liveHex", hex_bytes(live + k, m - k)},
            };
            json hints = json::array();
            for (const auto& r : code_recs)
                if (addr < r.address + r.length && r.address < addr + (m - k))
                    hints.push_back("kiln:" + r.kind + " " + r.label);
            for (const auto& nr : note_recs)
                if (addr < nr.address + nr.length && nr.address < addr + (m - k))
                    hints.push_back("note:" + nr.owner_name + " " + nr.source);
            if (!hints.empty()) entry["hints"] = std::move(hints);
            unaccounted.push_back(std::move(entry));
            k = m;
        }
        i = j;
    }

    return json{{"changedBytes", changed_bytes},
                {"changedRuns", changed_runs},
                {"passThroughRuns", passthrough_runs},
                {"unaccountedRuns", unaccounted}};
}

}  // namespace

extern "C" __declspec(dllexport) int __cdecl rehearsal_main(const rehearsal::RehearsalInfo* info) {
    const auto t0 = std::chrono::steady_clock::now();
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    g_mode = env_str(L"REHEARSAL_MODE");
    if (g_mode.empty()) g_mode = "all";
    g_solo_mod = env_str(L"REHEARSAL_MOD");
    const std::wstring out_w = env_wstr(L"REHEARSAL_OUT");
    if (!out_w.empty()) g_out_path = fs::path(out_w);
    SetUnhandledExceptionFilter(&unhandled_filter);

    auto fail_early = [&](const std::string& msg) -> int {
        std::fprintf(stderr, "rehearsal.dll: %s\n", msg.c_str());
        if (!g_out_path.empty()) {
            json doc = {{"mode", g_mode}, {"exitCode", 2}, {"error", msg}};
            if (!g_solo_mod.empty()) doc["mod"] = g_solo_mod;
            std::ofstream out(g_out_path, std::ios::binary | std::ios::trunc);
            out << doc.dump(2) << "\n";
        }
        std::fflush(nullptr);
        ExitProcess(2);
    };

    if (!info || info->magic != rehearsal::kRehMagic) return fail_early("invalid RehearsalInfo magic");

    const std::wstring game_w = env_wstr(L"REHEARSAL_GAME_DIR");
    const std::wstring table_w = env_wstr(L"REHEARSAL_TABLE");
    const std::wstring adapter_w = env_wstr(L"REHEARSAL_ADAPTER");
    if (table_w.empty() || adapter_w.empty()) return fail_early("missing REHEARSAL_TABLE or REHEARSAL_ADAPTER");

    wchar_t exe_path_buf[1024] = {};
    GetModuleFileNameW(nullptr, exe_path_buf, 1024);
    const fs::path game_dir = game_w.empty() ? fs::path(exe_path_buf).parent_path() : fs::path(game_w);

    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);

    // 1. Restore original import directory + populate Windows DLL IAT slots (skipping steam_api64.dll cleanly).
    const json imports_restored = restore_original_imports(base, *info);

    // 2. Snapshot .text before loading greeneye-adapter.dll.
    uintptr_t text_base = 0;
    size_t text_size = 0;
    for (const auto *s = IMAGE_FIRST_SECTION(nt), *end = s + nt->FileHeader.NumberOfSections; s != end; ++s) {
        if (std::memcmp(s->Name, ".text", 6) == 0) {
            text_base = reinterpret_cast<uintptr_t>(base) + s->VirtualAddress;
            text_size = s->Misc.VirtualSize;
            break;
        }
    }
    if (!text_base || !text_size) return fail_early("could not locate .text section");
    std::vector<uint8_t> orig_text(reinterpret_cast<const uint8_t*>(text_base),
                                   reinterpret_cast<const uint8_t*>(text_base) + text_size);

    // 3. Load kiln-table.json and initialize stand-in Kiln.
    const std::string table_raw = read_text_file(fs::path(table_w));
    const json table_doc = json::parse(table_raw, nullptr, false);
    if (table_doc.is_discarded()) return fail_early("failed to parse kiln-table.json");

    rehearsal::KilnConfig kcfg;
    kcfg.game_dir = game_dir;
    kcfg.image_base = reinterpret_cast<uintptr_t>(base);
    kcfg.image_size = nt->OptionalHeader.SizeOfImage;
    kcfg.text_base = text_base;
    kcfg.orig_text = orig_text;
    std::string terr;
    if (!rehearsal::load_table_json(table_doc, kcfg.table, terr)) return fail_early("load_table_json: " + terr);

    rehearsal::StandInKiln kiln;
    kiln.init(kcfg);

    // 4. Load greeneye-adapter.dll and invoke kiln_native_init.
    HMODULE adapter = LoadLibraryW(adapter_w.c_str());
    if (!adapter) return fail_early("LoadLibraryW(greeneye-adapter.dll) failed: " + std::to_string(GetLastError()));
    const auto init_fn =
        reinterpret_cast<KilnNativeInitFn>(reinterpret_cast<void*>(GetProcAddress(adapter, KILN_NATIVE_INIT_DEFAULT)));
    if (!init_fn) return fail_early("greeneye-adapter.dll does not export kiln_native_init");

    const fs::path adapter_dir = fs::path(adapter_w).parent_path();
    const fs::path cfg_dir = game_dir / L"kiln" / L"config" / L"native" / L"greeneye-adapter";
    const fs::path data_dir = game_dir / L"kiln" / L"data" / L"greeneye-adapter";
    std::error_code ec;
    fs::create_directories(cfg_dir, ec);
    fs::create_directories(data_dir, ec);

    const std::string s_dir = to_utf8(adapter_dir.wstring());
    const std::string s_cfg = to_utf8(cfg_dir.wstring());
    const std::string s_data = to_utf8(data_dir.wstring());
    KilnNativeContext ctx{};
    ctx.size = sizeof ctx;
    ctx.abi_version = KILN_NATIVE_ABI_VERSION;
    ctx.phase = KILN_NATIVE_PHASE_BOOT;
    ctx.side = KILN_SIDE_CLIENT;
    ctx.api = kiln.api();
    ctx.owner = kiln.adapter_owner();
    ctx.module = adapter;
    ctx.id = {"greeneye-adapter", 16};
    ctx.version = {"1.0.0", 5};
    ctx.directory = {s_dir.data(), s_dir.size()};
    ctx.config_dir = {s_cfg.data(), s_cfg.size()};
    ctx.data_dir = {s_data.data(), s_data.size()};
    ctx.hooks_enabled = 1;
    ctx.play_once = KILN_PLAY_ONCE_NONE;

    bool init_crashed = false;
    DWORD crash_code = 0;
    uintptr_t crash_addr = 0;
    const int init_rc = call_adapter_init(init_fn, &ctx, &init_crashed, &crash_code, &crash_addr);

    json crashes = json::array();
    if (init_crashed) crashes.push_back(describe_crash(crash_code, crash_addr));

    const fs::path status_path = game_dir / L"kiln" / L"state" / L"greeneye.json";
    const fs::path report_path = game_dir / L"kiln" / L"state" / L"greeneye-adapter.json";
    auto read_json = [](const fs::path& p) -> json {
        const std::string s = read_text_file(p);
        json j = json::parse(s, nullptr, false);
        return j.is_discarded() ? json::object() : j;
    };

    // 5. Optional hot-reload pass: trigger <mod>\reload for every started mod and drive Kiln's client pre-tick.
    json hot_reload = nullptr;
    json gen1_report = nullptr;
    if (g_mode == "reload" && !init_crashed && init_rc == KILN_NATIVE_INIT_OK) {
        gen1_report = read_json(report_path);
        const json initial = read_json(status_path);
        std::vector<std::pair<std::string, fs::path>> targets;
        for (const json& m : initial.value("mods", json::array())) {
            if (m.value("status", std::string()) != "started") continue;
            const std::string id = m.value("id", std::string());
            const std::string folder = m.value("folder", std::string());
            if (!id.empty() && !folder.empty()) targets.emplace_back(id, fs::path(to_wide(folder)));
        }
        for (const auto& [id, folder] : targets) {
            std::ofstream(folder / L"reload") << "reload\n";
        }
        std::set<std::string> reloaded;
        // Watcher polls every 250ms, report::watch updates every 2000ms. Drive pre-tick up to 15s.
        for (int iter = 0; iter < 150; ++iter) {
            Sleep(100);
            kiln.fire_client_pre_tick();
            const json st = read_json(status_path);
            const json rep = read_json(report_path);
            std::map<std::string, unsigned> st_gen, rep_gen;
            for (const json& m : st.value("mods", json::array()))
                st_gen[m.value("id", std::string())] = m.value("generation", 0u);
            for (const json& m : rep.value("mods", json::array()))
                rep_gen[m.value("id", std::string())] = m.value("generation", 0u);
            reloaded.clear();
            for (const auto& [id, _] : targets) {
                if (st_gen[id] >= 2 && rep_gen[id] >= 2) reloaded.insert(id);
            }
            if (reloaded.size() == targets.size()) break;
        }
        json rel_arr = json::array(), not_rel_arr = json::array(), hl_status = json::object();
        for (const auto& [id, folder] : targets) {
            if (reloaded.count(id)) rel_arr.push_back(id);
            else not_rel_arr.push_back(id);
            const std::string hs = read_text_file(folder / L"hotload.status");
            if (!hs.empty()) hl_status[id] = hs;
        }
        hot_reload = {{"reloaded", rel_arr}, {"notReloaded", not_rel_arr}, {"hotloadStatus", hl_status}};
    }

    const json status_doc = read_json(status_path);
    const json report_doc = read_json(report_path);

    // 6. Inspect IAT bindings of loaded mod DLLs.
    const json imports_bound = collect_bound_imports(game_dir, adapter);

    // 7. Classify every notFound pattern in greeneye-adapter.json (0 matches vs >1 matches in orig_text).
    json nf_details = json::object();
    for (const json& m : report_doc.value("mods", json::array())) {
        const std::string id = m.value("id", std::string());
        json arr = json::array();
        for (const json& nf : m.value("notFound", json::array())) {
            const std::string pat = nf.value("pattern", std::string());
            arr.push_back({{"pattern", pat},
                           {"times", nf.value("times", 0)},
                           {"matchesInOrigText", count_pattern_matches(orig_text, pat)}});
        }
        if (!arr.empty()) nf_details[id] = std::move(arr);
    }

    // 8. Byte-for-byte .text diff strictly accounted against greeneye-adapter.json and adapterPlaces.
    const json text_diff =
        compute_text_diff(reinterpret_cast<uintptr_t>(base), text_base, orig_text, report_doc, gen1_report, kiln);

    // 9. Collect Kiln diagnostics.
    KilnHooksStats hstats{};
    hstats.size = sizeof hstats;
    if (const auto* hooks = static_cast<const KilnHooksApi*>(kiln.api()->service({KILN_HOOKS_SERVICE, 10}, 2))) {
        hooks->stats(&hstats);
    }
    json kiln_logs = json::array();
    for (const auto& l : kiln.logs()) kiln_logs.push_back({{"owner", l.owner}, {"level", l.level}, {"text", l.text}});

    json code_recs = json::array();
    for (const auto& r : kiln.code_records()) {
        code_recs.push_back({{"rva", r.address >= kcfg.image_base && r.address < kcfg.image_base + kcfg.image_size
                                         ? hex_rva(r.address - kcfg.image_base)
                                         : "external"},
                             {"length", r.length},
                             {"kind", r.kind},
                             {"label", r.label},
                             {"foreignBefore", r.foreign_before}});
    }
    json adapter_places = json::array();
    for (const auto& a : kiln.adapter_places()) {
        adapter_places.push_back({{"function", a.function},
                                  {"kind", a.kind},
                                  {"links", a.links},
                                  {"label", a.label},
                                  {"bytes", a.length},
                                  {"rva", a.address >= kcfg.image_base && a.address < kcfg.image_base + kcfg.image_size
                                              ? hex_rva(a.address - kcfg.image_base)
                                              : "external"}});
    }
    json in_place_recs = json::array();
    for (const auto& r : kiln.in_place_records()) {
        in_place_recs.push_back({{"owner", r.owner_name}, {"ref", r.ref}, {"rc", r.rc}});
    }

    // Collect any per-mod private *.log files written inside <game>\greeneye\<id>\ (bounded to 64 KiB each).
    json mod_logs = json::object();
    const fs::path ge_dir = game_dir / L"greeneye";
    if (fs::is_directory(ge_dir, ec)) {
        for (const auto& entry : fs::directory_iterator(ge_dir, ec)) {
            if (!entry.is_directory(ec)) continue;
            const std::string mid = to_utf8(entry.path().filename().wstring());
            for (const auto& f : fs::directory_iterator(entry.path(), ec)) {
                if (!f.is_regular_file(ec)) continue;
                const std::string ext = lower_ascii(to_utf8(f.path().extension().wstring()));
                if (ext != ".log") continue;
                std::string txt = read_text_file(f.path());
                if (txt.size() > 65536) txt.resize(65536);
                if (!txt.empty()) mod_logs[mid + "/" + to_utf8(f.path().filename().wstring())] = std::move(txt);
            }
        }
    }

    const int exit_code = (!init_crashed && init_rc == KILN_NATIVE_INIT_OK) ? 0 : 1;
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

    json out = {
        {"mode", g_mode},
        {"exitCode", exit_code},
        {"initRc", init_rc},
        {"elapsedMs", elapsed_ms},
        {"importsRestored", imports_restored},
        {"status", status_doc},
        {"report", report_doc},
        {"hooksTxt", read_text_file(game_dir / L"greeneye" / L"hooks.txt")},
        {"loaderLog", read_text_file(game_dir / L"kiln" / L"logs" / L"greeneye-loader.log")},
        {"modLogs", mod_logs},
        {"kilnLogs", kiln_logs},
        {"kilnStats",
         {{"targets", hstats.targets},
          {"detourTargets", hstats.detour_targets},
          {"handlers", hstats.handlers},
          {"rawLinks", hstats.raw_links},
          {"patches", hstats.patches},
          {"foreignBefore", hstats.foreign_before},
          {"targetsCap", hstats.targets_cap}}},
        {"kilnCodeRecords", code_recs},
        {"adapterPlaces", adapter_places},
        {"kilnNoteCount", kiln.note_records().size()},
        {"kilnInPlace", in_place_recs},
        {"kilnOpenedModules", kiln.opened_modules()},
        {"kilnGuarded", kiln.guarded_events()},
        {"kilnRevoked", kiln.revoked_owners()},
        {"importsBound", imports_bound},
        {"notFoundDetails", nf_details},
        {"textDiff", text_diff},
        {"crashes", crashes},
    };
    if (!g_solo_mod.empty()) out["mod"] = g_solo_mod;
    if (!hot_reload.is_null()) out["hotReload"] = hot_reload;

    if (!g_out_path.empty()) {
        fs::create_directories(g_out_path.parent_path(), ec);
        std::ofstream f(g_out_path, std::ios::binary | std::ios::trunc);
        f << out.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
        f.flush();
    }
    std::printf("rehearsal(%s%s): rc=%d elapsed=%lldms changed=%zuB unaccounted=%zu\n", g_mode.c_str(),
                g_solo_mod.empty() ? "" : (":" + g_solo_mod).c_str(), exit_code, static_cast<long long>(elapsed_ms),
                text_diff.value("changedBytes", size_t{0}), text_diff.value("unaccountedRuns", json::array()).size());
    std::fflush(nullptr);
    ExitProcess(static_cast<UINT>(exit_code));
}
