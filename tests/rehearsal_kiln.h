// SPDX-License-Identifier: MIT
// Stand-in Kiln for the rehearsal runner: mirrors Kiln's kiln.hooks, kiln.gate.functions, kiln.gate, kiln.start_guard,
// and kiln.ui rules against the real game exe's bytes without starting the game.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "kiln_api.h"
#include "nlohmann/json.hpp"
#include "services/kiln_gate.h"
#include "services/kiln_gate_functions.h"
#include "services/kiln_hooks.h"
#include "services/kiln_start_guard.h"
#include "services/kiln_ui.h"

namespace rehearsal {

// Matches the layout written into .reh + 0x80 by tools/rehearsal_exe.py.
struct RehearsalInfo {
    uint32_t magic;
    uint32_t orig_import_va;
    uint32_t orig_import_size;
    uint32_t orig_iat_va;
    uint32_t orig_iat_size;
    uint32_t orig_entry_va;
    uint32_t orig_size_of_image;
    uint32_t reh_va;
};
constexpr uint32_t kRehMagic = 0x52454831u;  // "REH1"

struct TableSymbol {
    std::string name;
    uint32_t rva = 0;
};

struct TableFunc {
    std::string id, symbol, display_name, capability;
    uint32_t stable_id = 0;
    uint32_t side = KILN_GF_SIDE_BOTH;
    uint32_t thread = KILN_GF_THREAD_ANY;
    uint32_t stability = KILN_GF_STABILITY_INTERNAL;
    uint32_t modes = 0;
    uint32_t rva = 0;
    uint32_t state = KILN_GF_STATE_UNRESOLVED;
};

struct TableCall {
    std::string name, display_name, func, callee, symbol, capability;
    uint32_t func_id = 0;
    uint32_t call_index = 0;
    uint32_t callee_id = 0;
    uint32_t side = KILN_GF_SIDE_BOTH;
    uint32_t rva = 0;
};

struct Table {
    std::string sha256;
    std::string side = "client";
    uint64_t steam_build = 0;
    bool verified = true;
    std::vector<TableSymbol> symbols;
    std::vector<std::pair<std::string, int64_t>> constants;
    std::vector<std::pair<std::string, bool>> features;
    std::vector<TableFunc> functions;
    std::vector<TableCall> calls;
    std::vector<std::string> in_place_fields;
};

bool load_table_json(const nlohmann::json& doc, Table& out, std::string& error);

// Decodes one x64 instruction length in [1..15], or 0 if invalid/truncated.
size_t x64_insn_len(const uint8_t* code, size_t max_len);

struct DecodedPrologue {
    size_t replaced = 0;
    bool ok = false;
    bool has_ip_rel = false;
    std::string error;
};

// SafetyHook-equivalent prologue analysis for an E9 (or FF25) detour of `need_bytes`.
DecodedPrologue analyze_prologue(const uint8_t* code, size_t avail, size_t need_bytes);

// Relocates `orig[0..replaced)` from `target` into `tramp` (near `target`), appending a jump to `target + replaced`.
// Returns bytes written to `tramp`, or 0 on error.
size_t build_trampoline(uintptr_t target, const uint8_t* orig, size_t replaced, uint8_t* tramp, size_t tramp_cap);

enum class EntryKind { Start, Leaf, Inside, Part, Between };

// Classifies `addr` inside the exe's .pdata unwind table (matching Kiln's sigdb::entry_of).
EntryKind pdata_entry_of(uintptr_t image_base, size_t image_size, const uint8_t* orig_text, uintptr_t text_base,
                         size_t text_size, uintptr_t addr, uintptr_t* func_start = nullptr);

// True if `site_addr` belongs to the function starting at `func_addr` (via .pdata chains).
bool pdata_same_function(uintptr_t image_base, size_t image_size, const uint8_t* orig_text, uintptr_t text_base,
                         size_t text_size, uintptr_t func_addr, uintptr_t site_addr);

struct CodeRecord {
    uintptr_t address = 0;
    size_t length = 0;
    std::string kind;  // "detour", "brought", "call", "patch"
    std::string label;
    KilnOwner owner = 0;
    bool foreign_before = false;
};

struct AdapterPlace {
    std::string function;  // Kiln function id if listed, else ""
    std::string kind;      // "wrap", "detour", "call"
    std::string label;
    uintptr_t address = 0;
    size_t length = 0;
    uint32_t links = 0;
};

struct NoteRecord {
    KilnOwner owner = 0;
    std::string owner_name;
    uintptr_t address = 0;
    size_t length = 0;
    std::string source;
};

struct InPlaceRecord {
    std::string owner_name;
    std::string ref;
    KilnResult rc = KILN_OK;
};

struct LogLine {
    std::string owner;
    int32_t level = 0;
    std::string text;
};

struct KilnConfig {
    std::filesystem::path game_dir;
    uintptr_t image_base = 0;
    size_t image_size = 0;
    uintptr_t text_base = 0;
    std::vector<uint8_t> orig_text;
    Table table;
    uint32_t targets_cap = 512;
};

class StandInKiln {
public:
    StandInKiln();
    ~StandInKiln();

    void init(const KilnConfig& cfg);
    void reset();

    const KilnApi* api() const;
    KilnOwner adapter_owner() const;

    void fire_client_pre_tick();

    std::vector<CodeRecord> code_records() const;
    std::vector<AdapterPlace> adapter_places() const;
    std::vector<NoteRecord> note_records() const;
    std::vector<InPlaceRecord> in_place_records() const;
    std::vector<LogLine> logs() const;
    std::vector<std::string> opened_modules() const;
    std::vector<std::string> guarded_events() const;
    std::vector<std::string> revoked_owners() const;
};

}  // namespace rehearsal
