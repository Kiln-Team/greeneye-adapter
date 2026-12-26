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

struct ModCalls {
    std::string mod;
    std::vector<std::string> ids;
    std::vector<std::string> host_ids;  // on a client: what the mod's server part calls, asked for once a world is hosted here
};

// Once, after the mods started, with the ids of those that did. A hot reload changes nothing here: the owner is the mod's.
void start(const Env& env, const std::vector<std::string>& mods);
// The same with the functions given.
void start_calls(const Env& env, const std::vector<ModCalls>& mods);
#ifdef GREENEYE_USES_TEST
void reset();
#endif

}  // namespace kgreeneye::uses
