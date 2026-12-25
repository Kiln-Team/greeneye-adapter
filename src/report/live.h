// SPDX-License-Identifier: MIT
// The report in the running game: the file is written after the start, and again from the adapter's own thread when the
// record says something new or a mod was reloaded. Never from a call of a mod or of the game.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "kiln_api.h"
#include "report.h"
#include "services/kiln_hooks.h"

namespace kgreeneye::report {

struct Source {
    const KilnApi* api = nullptr;
    const KilnHooksApi* hooks = nullptr;  // may be null
    std::filesystem::path file;           // <kiln>/state/greeneye-adapter.json
    bool server = false;
    std::string adapter;                  // the adapter's version
    bool reloads = false;                 // mods can be reloaded while the game runs
    std::vector<Mod> (*mods)() = nullptr;  // any thread, once start() was called
    void (*reloaded)() = nullptr;          // on the thread below, after a mod got another generation
    void (*log)(const std::string& line) = nullptr;
};

// Once, after the mods have started: writes the file, logs each started mod's line, and starts the thread, which looks at the
// record every two seconds. While nothing is new that is one number compared (with reloads on also each mod's generation).
// With no mods there is no thread. It needs no end: Kiln never unloads the DLL, and a file is replaced whole or not at all.
void start(const Source& source);

// What the DLL carries about the mods (knowledge/*.json). Any thread.
const nlohmann::json& knowledge();

}  // namespace kgreeneye::report
