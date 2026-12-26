// SPDX-License-Identifier: MIT
// The hidden chat lines a mod's client part sends to its server part, sent through Kiln (kiln.chat hidden_send).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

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

struct Split {
    std::string_view channel;
    std::string_view data;
};

// Splits a raw hidden-chat line at its first space into (channel, data) iff kiln.chat hidden_send will send it as a
// single plain line byte-for-byte equal to `raw`. max_line is the game's chat text limit (KILN_CHAT_MAX_TEXT).
bool plain_split(std::string_view raw, size_t max_line, Split* out, const char** why = nullptr) noexcept;

// Channels left on the mod's own path (all of the channel, never mixed): faster than Kiln's shared client pace.
bool channel_excluded(std::string_view channel, const char** why = nullptr) noexcept;

// On the client, before the first mod starts.
void start(const Env& env);

#ifdef GREENEYE_LINES_TEST
void reset_for_test();
void advance_clock_for_test(uint64_t ms);  // adds to the clock the queue is watched with
#endif

}  // namespace kgreeneye::lines
