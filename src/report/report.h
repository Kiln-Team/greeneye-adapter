// SPDX-License-Identifier: MIT
// <kiln>/state/greeneye-adapter.json: per mod, every place it asked for and how it was done, by Kiln's name where there is
// one, what else had patched a place first, the changes it made to the code itself, what it did not find, and from what is
// known about the mod (knowledge/) the fields it writes by itself. Built from the record (record.h) on the adapter's own
// thread; no address of this computer is written, only offsets into the game's exe or into the DLL a place is in.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../record.h"
#include "services/kiln_gate.h"

namespace kgreeneye::report {

struct Mod {
    std::string id, name, version, status, reason;
    unsigned generation = 0;  // the active one; 0: none
    int index = -1;           // its place among the mods the adapter started (ModInfo); -1: not started
};

struct Header {
    std::string adapter, kiln, exe;  // exe: the sha256 of the game's exe
    bool verified = false;
    bool server = false;
    uint64_t now = 0;  // unix ms
};

struct Env {
    uintptr_t image = 0;  // the exe's base
    std::function<std::string(uintptr_t)> name;       // Kiln's id of the function that starts there; "": none
    std::function<uintptr_t(uintptr_t)> start;        // where the function around an address starts; 0: not known
    std::function<bool(uintptr_t, void*, size_t)> live, original;
    std::function<int(uintptr_t, size_t)> state;      // kiln.hooks code_state (KILN_CODE_*); -1: not known
    std::function<std::string(uintptr_t)> module;     // the file name of the module that holds an address; "": none
    std::function<uintptr_t(uintptr_t)> base;         // where that module starts; 0: none holds it. Null: all is the exe's
};

// What was at `at` before the adapter (a mod's hook) or a mod wrote there: kept the first time, for "before". Any thread.
void wrote(uintptr_t at, const uint8_t* before, size_t n);
void forget_writes();  // host tests

// One game function a mod calls by itself (src/kiln/uses.*), and whether kiln.gate.functions prepare_call bound it.
struct UsedFunction {
    std::string mod;
    std::string function;  // Kiln's id ("ui.dispatchCommand")
    bool bound = false;
    std::string why;       // empty when bound; else why it was not bound
    bool internal = false; // Kiln's internal tier: Kiln was not asked, `why` says so
};
void note_used(const UsedFunction& u);  // any thread
void forget_used();                     // host tests
uint64_t used_revision();
std::vector<UsedFunction> used_snapshot();

// `knowledge`: an array of the knowledge/<id>.json documents.
nlohmann::json build(const Header& header, const std::vector<Mod>& mods, const record::Snapshot& record,
                     const nlohmann::json& knowledge, const Env& env,
                     const std::vector<UsedFunction>& used = {});
// The game functions `id` calls itself on this side, from its knowledge ("calls").
std::vector<std::string> calls_of(const nlohmann::json& knowledge, const std::string& id, bool server);
// The fields of the game's things that `id`'s own code writes on this side, from its knowledge ("inPlace").
std::vector<std::string> in_place(const nlohmann::json& knowledge, const std::string& id, bool server);
// Says them to Kiln's Gate as `owner`'s, the mod's, which then names it among their writers (declare_in_place: nothing is
// applied and nothing put back). One line for the log about those it did not take; empty: all taken.
std::string declare_in_place(const KilnGateApi& gate, KilnOwner owner, const std::vector<std::string>& refs);

// The one line for kiln.log about a started mod of a report: "Air Time 1.4.0: 31 of 40 places by Kiln name (...)".
std::string line(const nlohmann::json& mod);

}  // namespace kgreeneye::report
