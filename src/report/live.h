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
    std::vector<Mod> (*mods)() = nullptr;  // any thread, once start() was called
    void (*log)(const std::string& line) = nullptr;
};

// Once, after the mods have started: writes the file, logs each started mod's line, and starts the thread.
void start(const Source& source);

}  // namespace kgreeneye::report
