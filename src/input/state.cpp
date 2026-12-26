// SPDX-License-Identifier: MIT
#include "state.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "services/kiln_ui.h"

namespace kgreeneye::input {
namespace {

constexpr uint64_t kCaptured = 1, kKeys = 2;

std::atomic<const KilnUiApi*> g_ui{nullptr};
std::atomic<uint64_t> g_seen{0};  // the clock tick of the last question, shifted left by two, and its two answers

uint64_t ask(const KilnUiApi* ui) {
    uint64_t bits = 0;
    KilnUiStatus status{};
    status.size = sizeof status;
    if (ui->status(&status) == KILN_OK && status.capturing) bits = kCaptured | kKeys;
    if (ui->header.size >= offsetof(KilnUiApi, mod_keys_blocked) + sizeof(ui->mod_keys_blocked) && ui->mod_keys_blocked &&
        ui->mod_keys_blocked())
        bits |= kKeys;
    return bits;
}

uint64_t now() {
    const KilnUiApi* const ui = g_ui.load(std::memory_order_acquire);
    if (!ui) return 0;
    const uint64_t tick = GetTickCount64() << 2;
    const uint64_t seen = g_seen.load(std::memory_order_relaxed);
    if ((seen & ~(kCaptured | kKeys)) == tick) return seen;
    const DWORD error = GetLastError();  // a mod may read it after the Windows function this is asked for
    const uint64_t fresh = tick | ask(ui);
    SetLastError(error);
    g_seen.store(fresh, std::memory_order_relaxed);
    return fresh;
}

}  // namespace

void use(const KilnUiApi* ui) {
    g_ui.store(ui && ui->header.size >= offsetof(KilnUiApi, status) + sizeof(ui->status) && ui->status ? ui : nullptr,
               std::memory_order_release);
    g_seen.store(~(kCaptured | kKeys), std::memory_order_relaxed);
}

bool available() { return g_ui.load(std::memory_order_acquire) != nullptr; }

bool captured() { return now() & kCaptured; }
bool keys_blocked() { return now() & kKeys; }

}  // namespace kgreeneye::input
