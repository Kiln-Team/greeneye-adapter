// SPDX-License-Identifier: MIT
// Who starts the Greeneye mods of this process. Greeneye Loader, kiln-greeneye and the adapter all take the same named
// mutex, "Local\Greeneye-Loader-<pid>"; whoever finds it taken starts nothing. While Kiln cannot yet be told that a mod
// hosts them, the development mod dev/claim takes it before kiln-greeneye starts and marks it as the adapter's with a second name.
#pragma once
#include <windows.h>

#include <cstdio>

namespace adapter {

enum class Claim { Ours, KilnGreeneye, Other, Failed };

inline void claim_name(wchar_t (&out)[64], const wchar_t* what) { swprintf_s(out, L"Local\\%s-%lu", what, GetCurrentProcessId()); }

// Creates the named mutex and keeps it for the life of the process. False: it was there already, or could not be made.
inline bool take(const wchar_t* what, bool* already) {
    wchar_t name[64];
    claim_name(name, what);
    HANDLE h = CreateMutexW(nullptr, FALSE, name);
    *already = h && GetLastError() == ERROR_ALREADY_EXISTS;
    if (h && *already) CloseHandle(h);
    return h && !*already;
}

inline bool there(const wchar_t* what) {
    wchar_t name[64];
    claim_name(name, what);
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name);
    if (h) CloseHandle(h);
    return h != nullptr;
}

constexpr const wchar_t* kLoader = L"Greeneye-Loader";
constexpr const wchar_t* kReserved = L"Greeneye-Adapter-Claim";

}  // namespace adapter
