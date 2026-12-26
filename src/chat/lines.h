// SPDX-License-Identifier: MIT
// The hidden chat lines a mod's client part sends to its server part, sent through Kiln (kiln.chat hidden_send).
#pragma once

#include <string>

#include "kiln_api.h"

struct KilnGateFunctionsApi;

namespace kgreeneye::lines {

struct Env {
    const KilnApi* api = nullptr;
    const KilnGateFunctionsApi* functions = nullptr;  // may be null
    KilnOwner self = 0;                               // the adapter's own
    KilnOwner (*owner_of)(const std::string& mod_id) = nullptr;
    void (*log)(const std::string& line) = nullptr;
};

// On the client, before the first mod starts.
void start(const Env& env);

}  // namespace kgreeneye::lines
