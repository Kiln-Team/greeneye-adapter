// SPDX-License-Identifier: MIT
// Which entries of a mod's import table are rebound: by the DLL they come from, and which module name is the bridge's.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace kgreeneye::imports {

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

template <class Char>
bool same_ignoring_case(const Char* a, size_t n, std::string_view b) {
    if (n != b.size()) return false;
    for (size_t i = 0; i < n; ++i)
        if (static_cast<uint32_t>(a[i]) > 127 || lower(static_cast<char>(a[i])) != lower(b[i])) return false;
    return true;
}

// The Windows DLLs that give the functions the adapter watches, the api-set names that stand for them included.
inline bool watched_dll(std::string_view dll) {
    for (std::string_view name : {"kernel32.dll", "kernelbase.dll", "user32.dll"})
        if (same_ignoring_case(dll.data(), dll.size(), name)) return true;
    for (std::string_view start : {"api-ms-win-", "ext-ms-win-"})
        if (dll.size() > start.size() && same_ignoring_case(dll.data(), start.size(), start)) return true;
    return false;
}

// `name` as GetModuleHandle takes it names kiln-greeneye.dll: any case, with or without its folder and extension.
template <class Char>
bool names_bridge(const Char* name) {
    if (!name) return false;
    const Char* base = name;
    size_t n = 0;
    for (const Char* p = name; *p; ++p, ++n) {
        if (n > 32768) return false;
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    const size_t len = static_cast<size_t>(name + n - base);
    return same_ignoring_case(base, len, "kiln-greeneye") || same_ignoring_case(base, len, "kiln-greeneye.dll");
}

}  // namespace kgreeneye::imports
