// SPDX-License-Identifier: MIT
// The game functions a mod calls by itself, told to Kiln: each is prepared once for the mod's owner
// (kiln.gate.functions prepare_call), so Kiln's lists name the mod as a user of it. The mod's own calls stay as they are.
#pragma once

#include <string>
#include <vector>

#include "kiln_api.h"

struct KilnGateFunctionsApi;

namespace kgreeneye::uses {

struct Env {
    const KilnApi* api = nullptr;
    const KilnGateFunctionsApi* functions = nullptr;  // may be null
    KilnOwner self = 0;                               // the adapter's own
    bool server = false;
    KilnOwner (*owner_of)(const std::string& mod_id) = nullptr;
    void (*log)(const std::string& line) = nullptr;
};

// After the mods started, with the ids of those that did.
void start(const Env& env, const std::vector<std::string>& mods);

}  // namespace kgreeneye::uses
