// SPDX-License-Identifier: MIT
// A Greeneye mod that took the whole game down while it started is left out at the next starts, until its DLL changes (an
// update) or the player deletes the list, as Greeneye Loader 1.2.4 does (its crashguard.cpp). Without it, one broken mod
// keeps the game from starting at all.
//
// begin() writes which mod starts, end() removes that again. A start that faults is caught by the host, so the file is
// left over only when the process ended inside the start. The next init() puts that mod on the list. Only the start itself
// is watched: a crash later in the game can't be pinned on one mod this way. The file stays open in between, and Windows lets
// nobody else at it: a second server started from the same folder meanwhile takes no healthy start for a crash.
//
// The two files are the adapter's own, in kiln/state/. Greeneye Loader's list (greeneye\crashguard.txt) is neither read nor
// written: what crashed under one loader may run under the other.
#pragma once
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace kgreeneye {

class CrashGuard {
public:
    static constexpr const char* kListName = "greeneye-adapter-crashguard.txt";
    static constexpr const char* kMarkName = "greeneye-adapter-starting.txt";

    CrashGuard() = default;
    ~CrashGuard() {
        if (mark_) std::fclose(mark_);  // the process ends inside a start: the mark stays
    }
    CrashGuard(const CrashGuard&) = delete;
    CrashGuard& operator=(const CrashGuard&) = delete;

    // Picks up what the last start left behind. The id of the mod it put on the list, or empty.
    std::string init(const std::filesystem::path& state_dir);
    // Whether to leave this mod out. A mod whose DLL has changed since leaves the list; `changed` says so.
    bool skip(const std::string& id, const std::filesystem::path& dll, bool* changed = nullptr);
    void begin(const std::string& id, const std::filesystem::path& dll);
    void end();

    std::filesystem::path list_file() const { return dir_ / kListName; }

private:
    struct Entry {
        uint64_t size = 0;
        int64_t time = 0;
        std::string id;
    };
    static bool stamp(const std::filesystem::path& dll, Entry* out);
    static bool parse(const std::string& line, Entry* out);
    static std::string text(const Entry& e);
    void write_list() const;

    std::filesystem::path dir_;
    std::vector<Entry> list_;
    std::FILE* mark_ = nullptr;
};

}  // namespace kgreeneye
