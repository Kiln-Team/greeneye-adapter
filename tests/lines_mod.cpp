// SPDX-License-Identifier: MIT
// Stand-in Greeneye mod DLL for tests/lines_test.cpp. Built twice (lines_mod.dll, lines_mod2.dll) so hot reload
// loads a genuinely distinct module image for generation 2 while generation 1 stays resident and retired.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include <greeneye/greeneye.h>

using DispatchFn = void (*)(void* client, void* cmd);

struct ModHandleTable {
    unsigned generation;
    HMODULE module;
    DWORD (*send_line)(DispatchFn dispatch, void* client, uint8_t cmd_id, uint8_t type, const char* text, size_t len,
                       size_t tail, DWORD seed_error);
    DWORD (*send_raw)(DispatchFn dispatch, void* client, void* cmd_ptr, DWORD seed_error);
    void (*send_threaded)(DispatchFn dispatch, void* client, uint8_t cmd_id, size_t tail, int threads, int per_thread,
                          const char* prefix);
    void (*set_qd_orig)(DispatchFn orig);
    DispatchFn qd_hook;
    DWORD (*send_via_qd_orig)(void* client, uint8_t cmd_id, uint8_t type, const char* text, size_t len, size_t tail,
                              DWORD seed_error);
    std::atomic<int>* qd_hook_calls;
};

struct TestRegistry {
    ModHandleTable slots[16];
    std::atomic<int> count;
};

namespace {

std::atomic<DispatchFn> g_qd_orig{nullptr};
std::atomic<int> g_qd_hook_calls{0};

__declspec(noinline) DWORD send_line(DispatchFn dispatch, void* client, uint8_t cmd_id, uint8_t type, const char* text,
                                     size_t len, size_t tail, DWORD seed_error) {
    alignas(16) uint8_t cmd[2048] = {};
    cmd[0] = cmd_id;
    cmd[1] = type;
    if (text && len > 0 && len <= sizeof(cmd) - 4) std::memcpy(cmd + 2, text, len);
    const auto u16_len = static_cast<uint16_t>(len);
    if (tail >= 4 && tail <= sizeof(cmd)) std::memcpy(cmd + tail - 2, &u16_len, sizeof u16_len);
    SetLastError(seed_error);
    dispatch(client, cmd);
    return GetLastError();
}

__declspec(noinline) DWORD send_raw(DispatchFn dispatch, void* client, void* cmd_ptr, DWORD seed_error) {
    SetLastError(seed_error);
    dispatch(client, cmd_ptr);
    return GetLastError();
}

__declspec(noinline) void send_threaded(DispatchFn dispatch, void* client, uint8_t cmd_id, size_t tail, int threads,
                                        int per_thread, const char* prefix) {
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(threads));
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([=] {
            for (int i = 0; i < per_thread; ++i) {
                char msg[96];
                std::snprintf(msg, sizeof msg, "%s t%d-%d", prefix, t, i);
                send_line(dispatch, client, cmd_id, 255, msg, std::strlen(msg), tail, 0x22220000u + static_cast<DWORD>(t));
                // Interleave a non-255 command (typed text) from the same thread.
                send_line(dispatch, client, cmd_id, 0, "typed", 5, tail, 0x33330000u + static_cast<DWORD>(t));
            }
        });
    }
    for (auto& w : workers) w.join();
}

// Mimics Quick Deposit: hooks ui.dispatchCommand at priority 1 (NEWEST_FIRST), forwards incoming calls to its
// continuation, and sends its own hidden lines directly through its continuation (bypassing the outermost wrapper).
// As in the real mods (a lease that ends after it) the call is not the last thing the detour does: a tail call would hide
// this DLL from what comes next.
__declspec(noinline) void qd_hook(void* client, void* cmd) {
    if (DispatchFn orig = g_qd_orig.load(std::memory_order_acquire)) orig(client, cmd);
    g_qd_hook_calls.fetch_add(1, std::memory_order_seq_cst);
}

void set_qd_orig(DispatchFn orig) { g_qd_orig.store(orig, std::memory_order_release); }

__declspec(noinline) DWORD send_via_qd_orig(void* client, uint8_t cmd_id, uint8_t type, const char* text, size_t len,
                                            size_t tail, DWORD seed_error) {
    DispatchFn orig = g_qd_orig.load(std::memory_order_acquire);
    if (!orig) return 0xFFFFFFFFu;
    alignas(16) uint8_t cmd[2048] = {};
    cmd[0] = cmd_id;
    cmd[1] = type;
    if (text && len > 0 && len <= sizeof(cmd) - 4) std::memcpy(cmd + 2, text, len);
    const auto u16_len = static_cast<uint16_t>(len);
    if (tail >= 4 && tail <= sizeof(cmd)) std::memcpy(cmd + tail - 2, &u16_len, sizeof u16_len);
    SetLastError(seed_error);
    orig(client, cmd);
    return GetLastError();
}

bool hot_prepare() { return true; }
bool hot_ready() { return true; }
void hot_resume() {}

const GreeneyeHot kHot = {sizeof(GreeneyeHot), &hot_prepare, &hot_ready, &hot_resume};

}  // namespace

extern "C" __declspec(dllexport) const GreeneyeHot* GreeneyeModHot() { return &kHot; }

GREENEYE_MOD_START {
    if (!host) return false;
    char buf[64] = {};
    // Hooks the game's function through the host, as Quick Deposit does.
    if (const DWORD k = GetEnvironmentVariableA("LINES_TEST_HOOK", buf, sizeof buf); k > 0 && k < sizeof buf) {
        auto* target = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(std::strtoull(buf, nullptr, 16)));
        void* orig = host->hook(target, reinterpret_cast<void*>(&qd_hook), 14, nullptr, 0);
        if (!orig) return false;
        g_qd_orig.store(reinterpret_cast<DispatchFn>(orig), std::memory_order_release);
    }
    const DWORD n = GetEnvironmentVariableA("LINES_TEST_REG_PTR", buf, sizeof buf);
    if (n > 0 && n < sizeof buf) {
        const auto addr = static_cast<uintptr_t>(std::strtoull(buf, nullptr, 16));
        if (addr) {
            auto* reg = reinterpret_cast<TestRegistry*>(addr);
            const int idx = reg->count.fetch_add(1, std::memory_order_acq_rel);
            if (idx >= 0 && idx < 16) {
                HMODULE self = nullptr;
                GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(&send_line), &self);
                reg->slots[idx] = {host->generation, self, &send_line, &send_raw, &send_threaded, &set_qd_orig, &qd_hook,
                                   &send_via_qd_orig, &g_qd_hook_calls};
            }
        }
    }
    return true;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
