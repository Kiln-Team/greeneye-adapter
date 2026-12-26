// SPDX-License-Identifier: MIT
#include "state.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "services/kiln_ui.h"
#include "services/kiln_ui_widgets.h"

namespace kgreeneye::input {
namespace {

constexpr uint64_t kCaptured = 1, kKeys = 2;

std::atomic<const KilnUiApi*> g_ui{nullptr};
std::atomic<uint64_t> g_seen{0};  // the clock tick of the last question, shifted left by two, and its two answers

// kiln.ui.widgets tells of the last frame Kiln drew. When its last window closes with a text field in use, nothing is drawn
// any more and "a text field has the keyboard" stays: it counts only while Kiln goes on drawing.
std::atomic<const KilnUiWidgetsApi*> g_widgets{nullptr};
constexpr uint64_t kDrawingMs = 250;
std::atomic<uint64_t> g_frame{0};     // the drawn frame seen last,
std::atomic<uint64_t> g_frame_at{0};  // when a new one last came,
std::atomic<uint64_t> g_look_at{0};   // and when anybody last looked

bool typing(const KilnUiWidgetsApi* widgets, uint64_t now) {
    KilnUiWidgetsInput input{};
    input.size = sizeof input;
    if (widgets->input(&input) != KILN_OK) return false;
    if (input.frame != g_frame.load(std::memory_order_acquire)) {
        // after a while without a look, another number only says that Kiln drew at some time since
        if (now - g_look_at.load(std::memory_order_relaxed) <= kDrawingMs) g_frame_at.store(now, std::memory_order_relaxed);
        g_frame.store(input.frame, std::memory_order_release);
    }
    g_look_at.store(now, std::memory_order_relaxed);
    return (input.flags & KILN_UI_INPUT_TEXT_ACTIVE) && now - g_frame_at.load(std::memory_order_relaxed) <= kDrawingMs;
}

uint64_t ask(const KilnUiApi* ui, uint64_t now) {
    uint64_t bits = 0;
    KilnUiStatus status{};
    status.size = sizeof status;
    if (ui->status(&status) == KILN_OK && status.capturing) bits = kCaptured | kKeys;
    if (ui->header.size >= offsetof(KilnUiApi, mod_keys_blocked) + sizeof(ui->mod_keys_blocked) && ui->mod_keys_blocked &&
        ui->mod_keys_blocked())
        bits |= kKeys;
    if (!bits)
        if (const KilnUiWidgetsApi* const widgets = g_widgets.load(std::memory_order_acquire); widgets && typing(widgets, now))
            bits = kKeys;
    return bits;
}

uint64_t now() {
    const KilnUiApi* const ui = g_ui.load(std::memory_order_acquire);
    if (!ui) return 0;
    const uint64_t clock = GetTickCount64(), tick = clock << 2;
    const uint64_t seen = g_seen.load(std::memory_order_relaxed);
    if ((seen & ~(kCaptured | kKeys)) == tick) return seen;
    const DWORD error = GetLastError();  // a mod may read it after the Windows function this is asked for
    const uint64_t fresh = tick | ask(ui, clock);
    SetLastError(error);
    g_seen.store(fresh, std::memory_order_relaxed);
    return fresh;
}

}  // namespace

void use(const KilnUiApi* ui, const KilnUiWidgetsApi* widgets) {
    g_widgets.store(widgets && widgets->header.size >= offsetof(KilnUiWidgetsApi, input) + sizeof(widgets->input) && widgets->input
                        ? widgets : nullptr, std::memory_order_release);
    g_ui.store(ui && ui->header.size >= offsetof(KilnUiApi, status) + sizeof(ui->status) && ui->status ? ui : nullptr,
               std::memory_order_release);
    g_seen.store(~(kCaptured | kKeys), std::memory_order_relaxed);
}

bool available() { return g_ui.load(std::memory_order_acquire) != nullptr; }

bool captured() { return now() & kCaptured; }
bool keys_blocked() { return now() & kKeys; }

}  // namespace kgreeneye::input
