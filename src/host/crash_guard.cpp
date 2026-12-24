// SPDX-License-Identifier: MIT
#include "crash_guard.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#ifdef _WIN32
#include <share.h>
#endif

namespace kgreeneye {
namespace fs = std::filesystem;

namespace {
// One entry is one line; an id from a mod.json may hold anything.
std::string one_line(std::string s) {
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return s;
}

template <class T>
bool number(const char*& p, const char* end, T* out) {
    const auto r = std::from_chars(p, end, *out);
    if (r.ec != std::errc{} || r.ptr == end || *r.ptr != '\t') return false;
    p = r.ptr + 1;
    return true;
}
}  // namespace

bool CrashGuard::stamp(const fs::path& dll, Entry* out) {
    std::error_code ec;
    out->size = fs::file_size(dll, ec);
    if (ec) return false;
    out->time = static_cast<int64_t>(fs::last_write_time(dll, ec).time_since_epoch().count());
    return !ec;
}

// "<size>\t<time>\t<id>"
bool CrashGuard::parse(const std::string& line, Entry* out) {
    const char* p = line.data();
    const char* const end = p + line.size();
    if (!number(p, end, &out->size) || !number(p, end, &out->time) || p == end) return false;
    out->id.assign(p, end);
    return true;
}

std::string CrashGuard::text(const Entry& e) {
    return std::to_string(e.size) + "\t" + std::to_string(e.time) + "\t" + e.id + "\n";
}

void CrashGuard::write_list() const {
    std::error_code ec;
    if (list_.empty()) {
        fs::remove(list_file(), ec);
        return;
    }
    std::ofstream f(list_file(), std::ios::binary | std::ios::trunc);
    f << "# These Greeneye mods closed the game while they started, so the Greeneye Adapter leaves them out until their DLL\n"
         "# changes (an update). Delete this file to try them all again.\n";
    for (const Entry& e : list_) f << text(e);
}

std::string CrashGuard::init(const fs::path& state_dir) {
    dir_ = state_dir;
    list_.clear();
    std::string line;
    Entry e;
    if (std::ifstream f(list_file(), std::ios::binary); f)
        while (std::getline(f, line))
            if (!line.empty() && line[0] != '#' && parse(line, &e)) list_.push_back(e);

    const fs::path mark = dir_ / kMarkName;
    bool left = false;
    if (std::ifstream f(mark, std::ios::binary); f) left = std::getline(f, line) && parse(line, &e);
    std::error_code ec;
    fs::remove(mark, ec);
    if (!left) return {};
    std::erase_if(list_, [&](const Entry& o) { return o.id == e.id; });
    list_.push_back(e);
    write_list();
    return e.id;
}

bool CrashGuard::skip(const std::string& id, const fs::path& dll, bool* changed) {
    if (changed) *changed = false;
    const auto it = std::find_if(list_.begin(), list_.end(), [key = one_line(id)](const Entry& e) { return e.id == key; });
    if (it == list_.end()) return false;
    Entry now;
    if (stamp(dll, &now) && now.size == it->size && now.time == it->time) return true;
    list_.erase(it);
    write_list();
    if (changed) *changed = true;
    return false;
}

void CrashGuard::begin(const std::string& id, const fs::path& dll) {
    Entry e;
    if (dir_.empty() || mark_ || !stamp(dll, &e)) return;
    e.id = one_line(id);
    const fs::path mark = dir_ / kMarkName;
#ifdef _WIN32
    mark_ = _wfsopen(mark.c_str(), L"wb", _SH_DENYRW);
#else
    mark_ = std::fopen(mark.c_str(), "wb");
#endif
    if (!mark_) return;
    const std::string line = text(e);
    std::fwrite(line.data(), 1, line.size(), mark_);
    std::fflush(mark_);  // Windows has it now, whatever becomes of this process
}

void CrashGuard::end() {
    if (!mark_) return;
    std::fclose(mark_);
    mark_ = nullptr;
    std::error_code ec;
    fs::remove(dir_ / kMarkName, ec);
}

}  // namespace kgreeneye
