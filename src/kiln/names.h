// SPDX-License-Identifier: MIT
// gate: binder raw (names only: which of Kiln's listed game functions an address is)
// Kiln's own list of the game's functions (kiln.gate.functions) and of the calls it names, by address. Greeneye mods find a function by its code and use
// the address; this says which function that is, in Kiln's words. The adapter keeps no list of its own: a new Kiln or a new
// game build brings its own names. No Windows here: the host tests run it with a fake function service.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include "kiln_api.h"
#include "kiln_calls.g.h"
#include "services/kiln_gate_functions.h"

namespace kgreeneye::names {

struct Function {
    std::string id;      // "ui.playStateUi"
    std::string symbol;  // "ui/PlayStateUi"
    uint32_t stable_id = 0;
    uint32_t modes = 0;   // KILN_GF_MODE_*
    uint32_t thread = 0;  // KILN_GF_THREAD_*
    bool usable = false;  // Kiln would call and hook it now (resolved, and its capability is on)
};

class Table {
public:
    // Reads every function Kiln lists for this side whose address it knows. Without a service the table stays empty: nothing has
    // a name then, and everything else works the same. Two ids at one address (the linker folds equal functions): the one that
    // can be hooked, else the first.
    void read(const KilnGateFunctionsApi* gf);
    // The function that starts at `address`; null: Kiln lists none there. Valid until the next read().
    const Function* own(uintptr_t address) const;
    // The name of what `address` runs: own(address), or, for a stub that is nothing but a jump on (`E9 rel32` and padding, as
    // some call sites go through), the function it jumps to. For names and records only: a hook goes where the mod put it.
    const Function* at(uintptr_t address) const;
    // Where the function with this Kiln id starts, also an id folded with another one; 0: Kiln lists no address for it.
    uintptr_t address_of(std::string_view id) const;
    // How at() reads the game's code as it was (false: not the exe's code). Without it at() is own().
    using Code = bool (*)(uintptr_t at, void* out, size_t n);
    void set_code(Code code) { code_ = code; }
    size_t size() const { return by_address_.size(); }

    // Where the calls Kiln names are in this game: `symbol` is KilnApi's. One it can't resolve on this side is left out.
    using Symbol = KilnResult(KILN_CALL*)(KilnStr name, uintptr_t* out);
    void read_calls(Symbol symbol, const KilnCall* calls, size_t n);
    void read_calls(Symbol symbol) { read_calls(symbol, kKilnCalls, sizeof kKilnCalls / sizeof kKilnCalls[0]); }
    // Kiln's name of the call instruction at `address` ("<function>#<call>"); null: it names none there. Only a name: whether
    // that call may be wrapped is for find_call to say.
    const char* call_at(uintptr_t address) const;
    size_t calls() const { return calls_.size(); }

private:
    std::unordered_map<uintptr_t, Function> by_address_;
    std::unordered_map<std::string, uintptr_t> addresses_;
    std::unordered_map<uintptr_t, const char*> calls_;  // by the address of the call instruction
    Code code_ = nullptr;
};

// The adapter's table: read once, before the first mod starts, and never changed after that.
Table& table();

}  // namespace kgreeneye::names
