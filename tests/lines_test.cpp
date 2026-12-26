// SPDX-License-Identifier: MIT
// Integration tests for src/chat/lines.* and hot::ModOfAddress under Wine: real stand-in mod DLLs loaded through
// hot::StartMod (with hot reload / retired generations), a jump-only stand-in kiln.gate.functions wrap chain (so
// _ReturnAddress() is the real caller), and a stand-in kiln.chat service. No game.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "chat/lines.h"
#include "host/greeneye_internal.h"
#include "services/kiln_chat.h"
#include "services/kiln_gate_functions.h"

namespace kgreeneye {
void Log(const char*, ...) {}
void ModLog(size_t, const char*) {}
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
}  // namespace kgreeneye

namespace {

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
    ModHandleTable slots[16]{};
    std::atomic<int> count{0};
};

TestRegistry g_reg;

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* why) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL %s\n", why);
    } else {
        std::printf("PASS %s\n", why);
    }
}

// ---- stand-in game ui.dispatchCommand + jump-only wrap chain (mirrors Kiln's hooks_chain.cpp) ----
constexpr uint32_t kDispatchStableId = 0x00360003u;

std::mutex g_game_mu;
std::atomic<int> g_game_calls{0};
void* g_last_client = nullptr;
void* g_last_cmd_ptr = nullptr;
uint8_t g_last_cmd_bytes[2048] = {};
bool g_last_cmd_copied = false;

__declspec(noinline) void copy_cmd_body(void* dst, const void* src, size_t n) { std::memcpy(dst, src, n); }

bool safe_copy_cmd(void* dst, const void* src, size_t n) {
    __try {
        copy_cmd_body(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void game_ui_dispatch_real(void* client, void* cmd) {
    g_game_calls.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(g_game_mu);
    g_last_client = client;
    g_last_cmd_ptr = cmd;
    g_last_cmd_copied = cmd != nullptr && safe_copy_cmd(g_last_cmd_bytes, cmd, 1030);
}

// 14-byte pure jump stub: FF 25 00 00 00 00 <8-byte target>. Zero stack modification -> _ReturnAddress() is caller's.
struct JumpStub {
    uint8_t* mem = nullptr;
    void init(void* target) {
        if (!mem) mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        mem[0] = 0xFF;
        mem[1] = 0x25;
        std::memset(mem + 2, 0, 4);
        set(target);
    }
    void set(void* target) {
        std::memcpy(mem + 6, &target, 8);
        FlushInstructionCache(GetCurrentProcess(), mem, 16);
    }
    DispatchFn fn() const { return reinterpret_cast<DispatchFn>(mem); }
};

struct FakeLink {
    KilnHandle handle = 0;
    KilnOwner owner = 0;
    int32_t priority = 0;
    bool newest_first = false;
    uint64_t seq = 0;
    std::string label;
    void* fn = nullptr;
    JumpStub cont;
};

struct FakeGfState {
    std::mutex mu;
    JumpStub entry;  // the function's start: Kiln's jump, the same bytes for as long as the test runs
    JumpStub head;   // where it leads: the first link of the chain
    std::vector<FakeLink*> links;
    KilnHandle next_handle = 1;
    uint64_t next_seq = 1;
    uint32_t func_state = KILN_GF_STATE_RESOLVED;
    uint32_t func_modes = KILN_GF_MODE_CALL | KILN_GF_MODE_OBSERVE | KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER;
    int wrap_calls = 0;
    int32_t refuse_priority = INT32_MIN;  // a wrap with this priority is refused

    void init() {
        head.init(reinterpret_cast<void*>(&game_ui_dispatch_real));
        entry.init(head.mem);
        rebuild_locked();
    }

    void rebuild_locked() {
        std::vector<FakeLink*> ordered = links;
        std::sort(ordered.begin(), ordered.end(), [](const FakeLink* a, const FakeLink* b) {
            if (a->priority != b->priority) return a->priority > b->priority;
            if (a->newest_first != b->newest_first) return a->newest_first;
            return a->newest_first ? a->seq > b->seq : a->seq < b->seq;
        });
        void* next = reinterpret_cast<void*>(&game_ui_dispatch_real);
        for (size_t i = ordered.size(); i-- > 0;) {
            ordered[i]->cont.set(next);
            next = ordered[i]->fn;
        }
        head.set(next);
    }

    void clear_all() {
        std::lock_guard lock(mu);
        for (FakeLink* l : links) l->cont.set(reinterpret_cast<void*>(&game_ui_dispatch_real));
        links.clear();
        wrap_calls = 0;
        rebuild_locked();
    }
};

FakeGfState g_gf_state;

KilnResult KILN_CALL fake_gf_find(KilnStr id, KilnGameFuncInfo* out) {
    if (!id.ptr || !out || out->size < sizeof(KilnGameFuncInfo)) return KILN_ERR_INVALID_ARGUMENT;
    if (std::string_view(id.ptr, id.len) != "ui.dispatchCommand") return KILN_ERR_NOT_FOUND;
    KilnGameFuncInfo info{};
    info.size = sizeof info;
    info.stable_id = kDispatchStableId;
    info.side = KILN_GF_SIDE_CLIENT;
    info.thread = KILN_GF_THREAD_CLIENT_MAIN;
    info.stability = KILN_GF_STABILITY_SERVICE;
    info.modes = g_gf_state.func_modes;
    info.state = g_gf_state.func_state;
    info.address = reinterpret_cast<uintptr_t>(g_gf_state.entry.mem);
    std::snprintf(info.id, sizeof info.id, "ui.dispatchCommand");
    *out = info;
    return KILN_OK;
}

KilnResult KILN_CALL fake_gf_wrap(KilnOwner owner, uint32_t stable_id, const KilnHookOrder* order, void* fn, void** original,
                                  KilnHandle* out) {
    if (!fn || stable_id != kDispatchStableId) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_gf_state.mu);
    ++g_gf_state.wrap_calls;
    if (order && order->priority == g_gf_state.refuse_priority) return KILN_ERR_UNAVAILABLE;
    auto* link = new FakeLink();
    link->handle = g_gf_state.next_handle++;
    link->owner = owner;
    link->seq = g_gf_state.next_seq++;
    if (order) {
        link->priority = order->priority;
        if (order->size >= offsetof(KilnHookOrder, flags) + sizeof(order->flags))
            link->newest_first = (order->flags & KILN_HOOK_NEWEST_FIRST) != 0;
        if (order->label.ptr) link->label.assign(order->label.ptr, order->label.len);
    }
    link->fn = fn;
    link->cont.init(reinterpret_cast<void*>(&game_ui_dispatch_real));
    if (original) *original = link->cont.mem;
    g_gf_state.links.push_back(link);
    g_gf_state.rebuild_locked();
    if (out) *out = link->handle;
    return KILN_OK;
}

KilnResult KILN_CALL fake_gf_unsubscribe(KilnHandle h) {
    std::lock_guard lock(g_gf_state.mu);
    for (auto it = g_gf_state.links.begin(); it != g_gf_state.links.end(); ++it) {
        if ((*it)->handle != h) continue;
        g_gf_state.links.erase(it);
        g_gf_state.rebuild_locked();
        return KILN_OK;
    }
    return KILN_ERR_NOT_FOUND;
}

// ---- stand-in kiln.chat + KilnApi ----
struct SentLine {
    KilnOwner owner = 0;
    std::string channel;
    std::string data;
};

struct FakeChatState {
    std::mutex mu;
    std::vector<SentLine> sent;
    uint8_t status_client = KILN_CHAT_HIDDEN_WORKS;
    std::string status_reason;
    KilnResult status_rc = KILN_OK;
    KilnResult send_rc = KILN_OK;
    int status_calls = 0;
    int send_calls = 0;
    std::vector<SentLine> queue;  // taken and not yet sent (play_queue sends them)
    uint64_t left = 0;            // lines that left the queue
    bool clobber_last_error = true;

    void reset() {
        std::lock_guard lock(mu);
        sent.clear();
        status_client = KILN_CHAT_HIDDEN_WORKS;
        status_reason.clear();
        status_rc = KILN_OK;
        send_rc = KILN_OK;
        status_calls = 0;
        send_calls = 0;
        queue.clear();
        left = 0;
    }
};

FakeChatState g_chat_state;

KilnResult KILN_CALL fake_hidden_status(KilnChatHiddenStatus* out) {
    if (g_chat_state.clobber_last_error) SetLastError(ERROR_ACCESS_DENIED);
    if (!out || out->size < sizeof(KilnChatHiddenStatus)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_chat_state.mu);
    ++g_chat_state.status_calls;
    if (g_chat_state.status_rc != KILN_OK) return g_chat_state.status_rc;
    KilnChatHiddenStatus st{};
    st.size = sizeof st;
    st.client = g_chat_state.status_client;
    st.waiting = static_cast<uint32_t>(g_chat_state.queue.size());
    st.sent = g_chat_state.left;
    std::snprintf(st.client_reason, sizeof st.client_reason, "%s", g_chat_state.status_reason.c_str());
    *out = st;
    return KILN_OK;
}

KilnResult KILN_CALL fake_hidden_send(KilnOwner owner, KilnStr channel, KilnStr data) {
    if (g_chat_state.clobber_last_error) SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    std::lock_guard lock(g_chat_state.mu);
    ++g_chat_state.send_calls;
    if (g_chat_state.send_rc != KILN_OK) return g_chat_state.send_rc;
    g_chat_state.sent.push_back(SentLine{
        owner,
        channel.ptr ? std::string(channel.ptr, channel.len) : std::string(),
        data.ptr ? std::string(data.ptr, data.len) : std::string(),
    });
    g_chat_state.queue.push_back(g_chat_state.sent.back());
    return KILN_OK;
}

struct FakeApiState {
    bool feature_hidden = true;
    bool has_cmd_const = true;
    bool has_tail_const = true;
    int64_t cmd_id = 0x78;
    int64_t tail = 0x404;
    const void* chat_service = nullptr;
};

FakeApiState g_api_state;

bool KILN_CALL fake_feature(KilnStr name) {
    if (!name.ptr) return false;
    return std::string_view(name.ptr, name.len) == "chat.hidden" && g_api_state.feature_hidden;
}

KilnResult KILN_CALL fake_constant(KilnStr name, int64_t* out) {
    if (!name.ptr || !out) return KILN_ERR_INVALID_ARGUMENT;
    const std::string_view key(name.ptr, name.len);
    if (key == "chat/cmd.send_chat") {
        if (!g_api_state.has_cmd_const) return KILN_ERR_NOT_FOUND;
        *out = g_api_state.cmd_id;
        return KILN_OK;
    }
    if (key == "chat/cmd.tail") {
        if (!g_api_state.has_tail_const) return KILN_ERR_NOT_FOUND;
        *out = g_api_state.tail;
        return KILN_OK;
    }
    return KILN_ERR_NOT_FOUND;
}

const void* KILN_CALL fake_service(KilnStr name, uint32_t min_version) {
    if (!name.ptr) return nullptr;
    if (std::string_view(name.ptr, name.len) == KILN_CHAT_SERVICE && min_version <= KILN_CHAT_VERSION)
        return g_api_state.chat_service;
    return nullptr;
}

KilnChatApi g_chat_api{};
KilnGateFunctionsApi g_gf_api{};
KilnApi g_kiln_api{};

// ---- log + owner capture ----
std::mutex g_log_mu;
std::vector<std::string> g_logs;
bool g_owner_zero = false;

void record_log(const std::string& line) {
    std::lock_guard lock(g_log_mu);
    g_logs.push_back(line);
}

void clear_logs() {
    std::lock_guard lock(g_log_mu);
    g_logs.clear();
}

int count_logs(std::string_view substr) {
    std::lock_guard lock(g_log_mu);
    int n = 0;
    for (const auto& s : g_logs)
        if (s.find(substr) != std::string::npos) ++n;
    return n;
}

KilnOwner owner_of_mod(const std::string& mod_id) {
    if (g_owner_zero) return 0;
    if (mod_id == "mod-a") return 101;
    if (mod_id == "mod-b") return 102;
    if (mod_id == "mod-qd") return 103;
    return 199;
}

__declspec(noinline) DWORD send_from_exe(DispatchFn dispatch, void* client, uint8_t cmd_id, uint8_t type, const char* text,
                                         size_t len, size_t tail, DWORD seed_error) {
    alignas(16) uint8_t cmd[2048] = {};
    cmd[0] = cmd_id;
    cmd[1] = type;
    if (text && len > 0) std::memcpy(cmd + 2, text, len);
    const auto u16_len = static_cast<uint16_t>(len);
    std::memcpy(cmd + tail - 2, &u16_len, sizeof u16_len);
    SetLastError(seed_error);
    dispatch(client, cmd);
    return GetLastError();
}

// Sends the first `n` waiting lines as Kiln does: the game's function, called at its start, from outside every mod.
void play_queue(void* client, int n) {
    for (int i = 0; i < n; ++i) {
        SentLine line;
        {
            std::lock_guard lock(g_chat_state.mu);
            if (g_chat_state.queue.empty()) return;
            line = g_chat_state.queue.front();
            g_chat_state.queue.erase(g_chat_state.queue.begin());
            ++g_chat_state.left;
        }
        const std::string raw = line.data.empty() ? line.channel : line.channel + " " + line.data;
        send_from_exe(g_gf_state.entry.fn(), client, 0x78, 255, raw.data(), raw.size(), 0x404, 0);
    }
}

void setup_default_apis() {
    g_chat_api = {};
    g_chat_api.header = {sizeof(KilnChatApi), KILN_CHAT_VERSION};
    g_chat_api.hidden_send = &fake_hidden_send;
    g_chat_api.hidden_status = &fake_hidden_status;

    g_gf_api = {};
    g_gf_api.header = {sizeof(KilnGateFunctionsApi), KILN_GATE_FUNCTIONS_VERSION};
    g_gf_api.find = &fake_gf_find;
    g_gf_api.wrap = &fake_gf_wrap;
    g_gf_api.unsubscribe = &fake_gf_unsubscribe;

    g_kiln_api = {};
    g_kiln_api.size = sizeof(KilnApi);
    g_kiln_api.abi_version = KILN_ABI_VERSION;
    g_kiln_api.feature = &fake_feature;
    g_kiln_api.constant = &fake_constant;
    g_kiln_api.service = &fake_service;

    g_api_state = {};
    g_api_state.chat_service = &g_chat_api;
    g_gf_state.func_state = KILN_GF_STATE_RESOLVED;
    g_gf_state.func_modes = KILN_GF_MODE_CALL | KILN_GF_MODE_OBSERVE | KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER;
    g_gf_state.refuse_priority = INT32_MIN;
    g_owner_zero = false;
}

kgreeneye::lines::Env make_env() {
    return kgreeneye::lines::Env{&g_kiln_api, &g_gf_api, 1u, &owner_of_mod, &record_log};
}

void restart_lines() {
    kgreeneye::lines::reset_for_test();
    g_gf_state.clear_all();
    g_chat_state.reset();
    g_game_calls = 0;
    clear_logs();
    kgreeneye::lines::start(make_env());
}

}  // namespace

int main() {
    namespace fs = std::filesystem;

    // Publish g_reg address so stand-in mod DLLs register their generations cleanly.
    char reg_hex[32];
    std::snprintf(reg_hex, sizeof reg_hex, "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&g_reg)));
    SetEnvironmentVariableA("LINES_TEST_REG_PTR", reg_hex);

    g_gf_state.init();
    setup_default_apis();

    // Prepare real mod directories and load three stand-in mod DLLs via hot::StartMod (with hotReload=true).
    wchar_t cwd_buf[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, cwd_buf);
    const fs::path cwd(cwd_buf);
    const fs::path mods_root = cwd / L"lines_test_mods";
    std::error_code ec;
    fs::remove_all(mods_root, ec);

    auto make_mod_dir = [&](const wchar_t* name, const wchar_t* src_dll) -> hot::ModInfo {
        const fs::path dir = mods_root / name;
        fs::create_directories(dir, ec);
        const fs::path dst = dir / L"mod.dll";
        fs::copy_file(cwd / src_dll, dst, fs::copy_options::overwrite_existing);
        hot::ModInfo info;
        info.id = kgreeneye::Narrow(name);
        info.name = info.id;
        info.version = "1.0.0";
        info.dir = dir.wstring() + L"\\";
        info.dll = dst.wstring();
        return info;
    };

    hot::Init(kGreeneyeClient, cwd.wstring() + L"\\", true, nullptr, 0);

    const hot::ModInfo info_a = make_mod_dir(L"mod-a", L"lines_mod.dll");
    const hot::ModInfo info_b = make_mod_dir(L"mod-b", L"lines_mod.dll");
    const hot::ModInfo info_qd = make_mod_dir(L"mod-qd", L"lines_mod.dll");

    bool ok_a = false, ok_b = false, ok_qd = false;
    hot::StartMod(info_a, &ok_a);
    hot::StartMod(info_b, &ok_b);
    hot::StartMod(info_qd, &ok_qd);
    check(ok_a && ok_b && ok_qd && g_reg.count.load() == 3, "stand-in mod DLLs started through hot::StartMod");
    if (!ok_a || !ok_b || !ok_qd || g_reg.count.load() < 3) return 1;

    const ModHandleTable mod_a = g_reg.slots[0];
    const ModHandleTable mod_b = g_reg.slots[1];
    const ModHandleTable mod_qd = g_reg.slots[2];

    // 1. Lock-free hot::ModOfAddress checks
    const char* look_exe = hot::ModOfAddress(reinterpret_cast<uintptr_t>(&send_from_exe));
    const char* look_a = hot::ModOfAddress(reinterpret_cast<uintptr_t>(mod_a.send_line));
    const char* look_b = hot::ModOfAddress(reinterpret_cast<uintptr_t>(mod_b.send_line));
    const char* look_qd = hot::ModOfAddress(reinterpret_cast<uintptr_t>(mod_qd.send_line));
    check(hot::ModOfAddress(0) == nullptr && look_exe == nullptr, "hot::ModOfAddress returns null for 0 and exe code");
    check(look_a && std::string_view(look_a) == "mod-a" && look_b && std::string_view(look_b) == "mod-b" && look_qd &&
              std::string_view(look_qd) == "mod-qd",
          "hot::ModOfAddress resolves each loaded mod DLL to its mod id");

    // 2. Normal mod direct send (outer_dispatch) + GetLastError + log once
    restart_lines();
    void* fake_client = reinterpret_cast<void*>(0x12345678);
    constexpr DWORD kErrSeed = 0x13572468u;
    const DWORD err1 = mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H 123", 10, 0x404, kErrSeed);
    const DWORD err2 = mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/qdh1", 5, 0x404, kErrSeed + 1);
    const DWORD err3 =
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/loot Caf\xC3\xA9 \xE2\x98\x83", 15, 0x404, kErrSeed + 2);
    const DWORD err4 = mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1  a   b ", 12, 0x404, kErrSeed + 3);
    const std::string max_line = std::string("/loot ") + std::string(KILN_CHAT_MAX_TEXT - 6, 'x');
    const DWORD err5 =
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, max_line.data(), max_line.size(), 0x404, kErrSeed + 4);
    check(g_game_calls.load() == 0, "normal mod hidden lines skip game ui.dispatchCommand");
    check(g_chat_state.sent.size() == 5 && g_chat_state.sent[0].owner == 101 && g_chat_state.sent[0].channel == "RAD1" &&
              g_chat_state.sent[0].data == "H 123" && g_chat_state.sent[1].channel == "/qdh1" &&
              g_chat_state.sent[1].data.empty() && g_chat_state.sent[2].channel == "/loot" &&
              g_chat_state.sent[2].data == "Caf\xC3\xA9 \xE2\x98\x83" && g_chat_state.sent[3].data == " a   b " &&
              g_chat_state.sent[4].data.size() == KILN_CHAT_MAX_TEXT - 6,
          "normal mod sends route exact (owner, channel, data) to kiln.chat hidden_send");
    check(err1 == kErrSeed && err2 == kErrSeed + 1 && err3 == kErrSeed + 2 && err4 == kErrSeed + 3 && err5 == kErrSeed + 4,
          "GetLastError preserved on intercepted hidden sends");
    check(count_logs("mod-a: hidden chat lines go through kiln.chat") == 1 && g_logs.size() == 1,
          "logged exactly once for 5 sent lines from mod-a (no per-message spam)");

    // 3. Call from outside any mod (exe / Kiln) passes through untouched with no log
    const DWORD err_exe = send_from_exe(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0x55551111u);
    check(g_game_calls.load() == 1 && g_chat_state.sent.size() == 5 && err_exe == 0x55551111u && g_logs.size() == 1,
          "type-255 call from outside any mod passes straight to game without logging");

    // 4. Non-hidden calls from a mod (wrong cmd id, type != 255, null/bad cmd pointer) pass untouched without logging
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x01, 255, "RAD1 H", 6, 0x404, 0x6001u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 0, "/loot on", 8, 0x404, 0x6002u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 4, "notice", 6, 0x404, 0x6003u);
    const DWORD err_null = mod_a.send_raw(g_gf_state.entry.fn(), fake_client, nullptr, 0x6004u);
    const DWORD err_bad = mod_a.send_raw(g_gf_state.entry.fn(), fake_client, reinterpret_cast<void*>(0x1000), 0x6005u);
    check(g_game_calls.load() == 6 && g_chat_state.sent.size() == 5 && g_logs.size() == 1 && err_null == 0x6004u &&
              err_bad == 0x6005u,
          "non-chat, non-255, null and unreadable cmd calls pass untouched with no log and preserved LastError");

    // 5. Quick-Deposit-style mod hooking ui.dispatchCommand at priority 1 (NEWEST_FIRST) and calling *original directly
    restart_lines();
    {
        KilnHookOrder qd_order{};
        qd_order.size = sizeof qd_order;
        qd_order.priority = 1;
        qd_order.flags = KILN_HOOK_NEWEST_FIRST;
        qd_order.label = KilnStr{"greeneye:mod-qd", 15};
        void* qd_orig = nullptr;
        KilnHandle qd_handle = 0;
        const KilnResult wrc =
            g_gf_api.wrap(103u, kDispatchStableId, &qd_order, reinterpret_cast<void*>(mod_qd.qd_hook), &qd_orig, &qd_handle);
        check(wrc == KILN_OK && qd_orig != nullptr, "Quick-Deposit-style hook installed at priority 1");
        mod_qd.set_qd_orig(reinterpret_cast<DispatchFn>(qd_orig));
        mod_qd.qd_hook_calls->store(0);

        // QD sends its own hidden lines through *original (bypasses outer_dispatch -> caught by inner_dispatch!)
        const DWORD e1 = mod_qd.send_via_qd_orig(fake_client, 0x78, 255, "/qdh1", 5, 0x404, 0x7001u);
        const DWORD e2 = mod_qd.send_via_qd_orig(fake_client, 0x78, 255, "/qdk1 101:5", 11, 0x404, 0x7002u);
        const DWORD e3 = mod_qd.send_via_qd_orig(fake_client, 0x78, 255, "/qdk1+ 202:0", 12, 0x404, 0x7003u);
        check(g_game_calls.load() == 0 && g_chat_state.sent.size() == 3 && g_chat_state.sent[0].owner == 103 &&
                  g_chat_state.sent[0].channel == "/qdh1" && g_chat_state.sent[1].channel == "/qdk1" &&
                  g_chat_state.sent[1].data == "101:5" && g_chat_state.sent[2].channel == "/qdk1+" &&
                  g_chat_state.sent[2].data == "202:0" && e1 == 0x7001u && e2 == 0x7002u && e3 == 0x7003u,
              "Quick-Deposit-style sends through *original route via inner wrapper to kiln.chat in order");
        check(count_logs("mod-qd: hidden chat lines go through kiln.chat") == 1,
              "Quick-Deposit-style mod logged once on first routed line");

        // QD sends a non-255 inventory command through *original -> passes straight to game
        mod_qd.send_via_qd_orig(fake_client, 0x22, 0, "move", 4, 0x404, 0x7004u);
        check(g_game_calls.load() == 1 && g_chat_state.sent.size() == 3,
              "Quick-Deposit-style non-255 command through *original passes to game");

        // Kiln's own type-255 send (from outside any mod) enters outer -> qd_hook -> inner -> game WITHOUT looping or misattribution!
        const int before_qd = mod_qd.qd_hook_calls->load();
        send_from_exe(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0x7005u);
        check(g_game_calls.load() == 2 && g_chat_state.sent.size() == 3 && mod_qd.qd_hook_calls->load() == before_qd + 1,
              "Kiln/exe type-255 call passes outer -> QD hook -> inner -> game without looping or misattributing to QD");

        // Another mod's fallback (/ummp1) enters outer -> qd_hook -> inner -> game: logged once for mod-b, never misattributed to mod-qd!
        mod_b.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/ummp1 1 H 0", 12, 0x404, 0x7006u);
        check(g_game_calls.load() == 3 && g_chat_state.sent.size() == 3 && count_logs("mod-b:") == 1 &&
                  count_logs("mod-qd: hidden chat lines stay") == 0,
              "another mod's fallback passes through QD hook -> inner -> game without misattributing to QD");
    }

    // 6. Channel exclusion (/ummp1 excluded, /ummc1 allowed on same mod)
    restart_lines();
    const DWORD e_excl = mod_b.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/ummp1 1 A 100 1 2 3 4 5 Pin", 28,
                                         0x404, 0x8001u);
    mod_b.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/ummp1 1 A 101 2 3 4 5 6 Pin2", 29, 0x404, 0x8002u);
    mod_b.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/ummc1 L 12 34", 14, 0x404, 0x8003u);
    check(g_game_calls.load() == 2 && e_excl == 0x8001u && g_chat_state.sent.size() == 1 &&
              g_chat_state.sent[0].owner == 102 && g_chat_state.sent[0].channel == "/ummc1" &&
              g_chat_state.sent[0].data == "L 12 34",
          "excluded /ummp1 stays on mod's own path while /ummc1 on same mod routes through kiln.chat");
    check(count_logs("/ummp1") == 1 && count_logs("mod-b:") == 2 &&
              count_logs("mod-b: hidden chat lines go through kiln.chat") == 1,
          "one fallback log line (with reason) and one routed log line for mod-b across multiple sends");
    check(count_logs("mod-b: hidden chat lines of /ummp1 stay on the mod's own path") == 1,
          "the log line of an excluded channel names the channel, not all of the mod's lines");
    g_chat_state.send_rc = KILN_ERR_BUFFER_TOO_SMALL;
    mod_b.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/ummc1 L 12 35", 14, 0x404, 0x8004u);
    check(g_game_calls.load() == 3 && count_logs("queue is full") == 1,
          "a refusal is still logged for a mod whose excluded channel was logged before");

    // 7. Non-plain lines fall back untouched (trailing space, invalid UTF-8, control byte, frame prefix, >32 ch, >1024 len, len 0)
    restart_lines();
    const std::string long_ch = std::string(33, 'C') + " x";
    const std::string over_max = std::string("/loot ") + std::string(KILN_CHAT_MAX_TEXT - 5, 'x');  // 1025 bytes
    const DWORD ef1 = mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/qdh1 ", 6, 0x404, 0x9001u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/loot \x80\xFF", 8, 0x404, 0x9002u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/loot a\nb", 9, 0x404, 0x9003u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 ~1 7 1/2 YWJj", 18, 0x404, 0x9004u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, long_ch.data(), long_ch.size(), 0x404, 0x9005u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, over_max.data(), over_max.size(), 0x404, 0x9006u);
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "", 0, 0x404, 0x9007u);
    check(g_game_calls.load() == 7 && g_chat_state.sent.empty() && ef1 == 0x9001u &&
              count_logs("mod-a: hidden chat lines stay on the mod's own path") == 1,
          "all 7 non-plain line forms fall back untouched and log once");

    // 8. hidden_status != WORKS (NOT_IN_GAME, REFUSED, UNSUPPORTED, error rc)
    auto test_status_fallback = [&](uint8_t st_val, const char* reason, KilnResult st_rc, const char* label) {
        restart_lines();
        g_chat_state.status_client = st_val;
        g_chat_state.status_reason = reason;
        g_chat_state.status_rc = st_rc;
        const DWORD err = mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0xA001u);
        const bool ok = g_game_calls.load() == 1 && g_chat_state.send_calls == 0 && err == 0xA001u &&
                        count_logs("mod-a: hidden chat lines stay on the mod's own path") == 1 &&
                        (*reason == '\0' || count_logs(reason) == 1);
        check(ok, label);
    };
    test_status_fallback(KILN_CHAT_HIDDEN_NOT_IN_GAME, "not in a world", KILN_OK,
                         "hidden_status NOT_IN_GAME falls back without calling hidden_send");
    test_status_fallback(KILN_CHAT_HIDDEN_REFUSED, "this server refuses hidden lines", KILN_OK,
                         "hidden_status REFUSED falls back without calling hidden_send");
    test_status_fallback(KILN_CHAT_HIDDEN_UNSUPPORTED, "chat.hidden off on this build", KILN_OK,
                         "hidden_status UNSUPPORTED falls back without calling hidden_send");
    test_status_fallback(KILN_CHAT_HIDDEN_WORKS, "", KILN_ERR_UNAVAILABLE,
                         "hidden_status error rc falls back without calling hidden_send");

    // 9. hidden_send refusals + owner_of == 0
    auto test_send_refusal = [&](KilnResult rc, const char* label) {
        restart_lines();
        g_chat_state.send_rc = rc;
        const DWORD err = mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0xB001u);
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0xB002u);
        check(g_game_calls.load() == 2 && g_chat_state.send_calls == 2 && err == 0xB001u &&
                  count_logs("mod-a: hidden chat lines stay on the mod's own path") == 1,
              label);
    };
    test_send_refusal(KILN_ERR_BUFFER_TOO_SMALL, "hidden_send KILN_ERR_BUFFER_TOO_SMALL (queue full) falls back and logs once");
    test_send_refusal(KILN_ERR_UNAVAILABLE, "hidden_send KILN_ERR_UNAVAILABLE falls back and logs once");
    test_send_refusal(KILN_ERR_REVOKED, "hidden_send KILN_ERR_REVOKED falls back and logs once");
    test_send_refusal(KILN_ERR_INVALID_ARGUMENT, "hidden_send KILN_ERR_INVALID_ARGUMENT falls back and logs once");

    restart_lines();
    g_owner_zero = true;
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0xB100u);
    check(g_game_calls.load() == 1 && g_chat_state.send_calls == 0 &&
              count_logs("mod-a: hidden chat lines stay on the mod's own path") == 1,
          "owner_of returning 0 falls back and logs once");
    g_owner_zero = false;

    // 10. Multi-threaded sends from a mod's own worker threads + concurrent main-thread sends
    restart_lines();
    g_chat_state.clobber_last_error = false;
    std::thread main_sender([&] {
        for (int i = 0; i < 20; ++i) {
            char msg[64];
            std::snprintf(msg, sizeof msg, "RAD1 m-%d", i);
            mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, msg, std::strlen(msg), 0x404, 0xC001u);
        }
    });
    mod_a.send_threaded(g_gf_state.entry.fn(), fake_client, 0x78, 0x404, 2, 40, "RAD1");
    main_sender.join();
    g_chat_state.clobber_last_error = true;
    bool all_owner_a = true;
    for (const auto& s : g_chat_state.sent)
        if (s.owner != 101 || s.channel != "RAD1") all_owner_a = false;
    check(g_chat_state.sent.size() == 100 && g_game_calls.load() == 80 && all_owner_a &&
              count_logs("mod-a: hidden chat lines go through kiln.chat") == 1,
          "concurrent worker threads + main thread route all 100 hidden lines, pass 80 typed lines, log once");

    // 11. Retired generation via real hot reload (Gen 1 retired, Gen 2 active)
    restart_lines();
    hot::StartWatcher();
    fs::copy_file(cwd / L"lines_mod2.dll", mods_root / L"mod-a" / L"mod.dll", fs::copy_options::overwrite_existing);
    {
        std::ofstream f(mods_root / L"mod-a" / L"reload");
        f << "1\n";
    }
    bool reloaded = false;
    for (int attempt = 0; attempt < 40 && !reloaded; ++attempt) {
        Sleep(100);
        hot::PollFromKiln();
        for (const auto& st : hot::Describe()) {
            if (st.id == "mod-a" && st.generation == 2 && st.generations == 2) reloaded = true;
        }
    }
    check(reloaded && g_reg.count.load() == 4, "mod-a hot-reloaded to generation 2 (generation 1 retired)");
    if (reloaded && g_reg.count.load() >= 4) {
        const ModHandleTable mod_a_gen2 = g_reg.slots[3];
        check(mod_a_gen2.module != mod_a.module && mod_a_gen2.generation == 2,
              "generation 2 is a distinct loaded DLL image from retired generation 1");
        const char* id_g1 = hot::ModOfAddress(reinterpret_cast<uintptr_t>(mod_a.send_line));
        const char* id_g2 = hot::ModOfAddress(reinterpret_cast<uintptr_t>(mod_a_gen2.send_line));
        check(id_g1 && std::string_view(id_g1) == "mod-a" && id_g2 && std::string_view(id_g2) == "mod-a",
              "hot::ModOfAddress resolves both retired generation 1 and active generation 2 safely");
        mod_a_gen2.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 gen2", 9, 0x404, 0xD001u);
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 gen1", 9, 0x404, 0xD002u);
        check(g_game_calls.load() == 0 && g_chat_state.sent.size() == 2 && g_chat_state.sent[0].data == "gen2" &&
                  g_chat_state.sent[1].data == "gen1",
              "active generation 2 and lingering retired generation 1 both send without crash or UAF");
        g_chat_state.send_rc = KILN_ERR_REVOKED;
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 revoked", 12, 0x404, 0xD003u);
        check(g_game_calls.load() == 1 && g_chat_state.send_calls == 3 && g_chat_state.sent.size() == 2,
              "retired generation with revoked owner falls back cleanly to game");
    }

    // 12. Non-default command ID (proves zero hardcoded game command number!)
    setup_default_apis();
    g_api_state.cmd_id = 0x74;  // pre-2026-12-01 build command id
    restart_lines();
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 old", 8, 0x404, 0xE001u);  // wrong id now!
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x74, 255, "RAD1 new", 8, 0x404, 0xE002u);  // matches constant!
    check(g_game_calls.load() == 1 && g_chat_state.sent.size() == 1 && g_chat_state.sent[0].data == "new",
          "command id comes from Kiln constant chat/cmd.send_chat (0x74), not hardcoded 0x78");

    // 13. Missing / older services and missing/bad constants -> no wrapper installed, calls go straight to game
    auto test_inactive = [&](const char* label, auto mutate) {
        setup_default_apis();
        kgreeneye::lines::reset_for_test();
        g_gf_state.clear_all();
        g_chat_state.reset();
        g_game_calls = 0;
        clear_logs();
        auto env = make_env();
        mutate(env);
        kgreeneye::lines::start(env);
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, static_cast<uint8_t>(g_api_state.cmd_id), 255, "RAD1 H", 6,
                        0x404, 0xF001u);
        check(g_gf_state.wrap_calls == 0 && g_game_calls.load() == 1 && g_chat_state.send_calls == 0 &&
                  g_logs.size() == 1 && count_logs("hidden chat lines stay on each mod's own path (") == 1,
              label);
    };

    test_inactive("no kiln.chat service -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_api_state.chat_service = nullptr;
    });
    test_inactive("older kiln.chat without hidden_send -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_chat_api.header.size = static_cast<uint32_t>(offsetof(KilnChatApi, hidden_send));
    });
    test_inactive("older kiln.chat without hidden_status -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_chat_api.header.size = static_cast<uint32_t>(offsetof(KilnChatApi, hidden_status));
    });
    test_inactive("chat.hidden feature off -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_api_state.feature_hidden = false;
    });
    test_inactive("missing chat/cmd.send_chat constant -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_api_state.has_cmd_const = false;
    });
    test_inactive("missing chat/cmd.tail constant -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_api_state.has_tail_const = false;
    });
    test_inactive("unexpected chat/cmd.tail constant -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_api_state.tail = 0x204;
    });
    test_inactive("null kiln.gate.functions -> no crash, no wrapper", [&](kgreeneye::lines::Env& env) {
        env.functions = nullptr;
    });
    test_inactive("older kiln.gate.functions without wrap -> no crash, no wrapper", [&](kgreeneye::lines::Env&) {
        g_gf_api.header.size = static_cast<uint32_t>(offsetof(KilnGateFunctionsApi, wrap));
    });
    test_inactive("unresolved ui.dispatchCommand -> no wrapper installed", [&](kgreeneye::lines::Env&) {
        g_gf_state.func_state = KILN_GF_STATE_UNRESOLVED;
    });

    // 14. Kiln refuses the inner wrapper: said once, everything else as before
    setup_default_apis();
    g_gf_state.refuse_priority = 0;
    restart_lines();
    mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "RAD1 H", 6, 0x404, 0xF101u);
    check(g_chat_state.sent.size() == 1 && g_game_calls.load() == 0 &&
              count_logs("a mod that sends through its own hook keeps its own path") == 1,
          "a refused inner wrapper is said once and the outer one still routes");

    // 15. A queue of Kiln's that takes lines and sends none: the mods' lines must not end in it
    setup_default_apis();
    restart_lines();
    auto send_a = [&](const char* text) {
        mod_a.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, text, std::strlen(text), 0x404, 0xF201u);
    };
    send_a("RAD1 one");
    kgreeneye::lines::advance_clock_for_test(3000);
    send_a("RAD1 two");
    check(g_chat_state.sent.size() == 2 && g_game_calls.load() == 0, "lines that wait 3 s stay with Kiln's queue");
    kgreeneye::lines::advance_clock_for_test(3000);
    send_a("RAD1 three");
    send_a("RAD1 four");
    check(g_chat_state.sent.size() == 2 && g_game_calls.load() == 2 && count_logs("sends none") == 1,
          "after 6 s without one sent line the mod's own path is taken, said once");
    play_queue(fake_client, 1);  // it moves after all, one line still waits
    send_a("RAD1 five");
    check(g_chat_state.sent.size() == 3 && g_chat_state.queue.size() == 2, "the queue moved: its lines go through it again");
    for (int i = 0; i < 4; ++i) {  // never empty, but moving
        kgreeneye::lines::advance_clock_for_test(4000);
        play_queue(fake_client, 1);
        send_a("RAD1 slow");
    }
    check(g_chat_state.sent.size() == 7 && count_logs("sends none") == 1, "a slow queue that moves is not taken for a stuck one");
    {
        std::lock_guard lock(g_chat_state.mu);
        g_chat_state.queue.clear();  // the world changed: Kiln drops what waited
    }
    kgreeneye::lines::advance_clock_for_test(60000);
    send_a("RAD1 next world");
    check(g_chat_state.sent.size() == 8, "lines dropped with their world are not taken for a stuck queue");

    // 16. A mod whose hook of the function is Greeneye's own jump, in front of Kiln's chain: Kiln's own call of the function
    // goes through that mod's code first. No line may go round in circles. (Last: the jump stays.)
    setup_default_apis();
    restart_lines();
    char entry_hex[32];
    std::snprintf(entry_hex, sizeof entry_hex, "%llx",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_gf_state.entry.mem)));
    SetEnvironmentVariableA("LINES_TEST_HOOK", entry_hex);
    bool ok_jump = false;
    const std::string jump_said = hot::StartMod(make_mod_dir(L"mod-jump", L"lines_mod.dll"), &ok_jump);
    SetEnvironmentVariableA("LINES_TEST_HOOK", nullptr);
    const ModHandleTable mod_jump = g_reg.slots[(std::max)(0, g_reg.count.load() - 1)];
    if (!ok_jump) std::printf("mod-jump: %s\n", jump_said.c_str());
    check(ok_jump, "a mod whose hook is Greeneye's own jump started");
    if (ok_jump) {
        send_a("RAD1 H");
        mod_jump.send_line(g_gf_state.entry.fn(), fake_client, 0x78, 255, "/loot on", 8, 0x404, 0xF301u);
        for (int i = 0; i < 5; ++i) play_queue(fake_client, 100);
        check(mod_jump.qd_hook_calls->load() == 2, "the jump runs once for each line");
        check(g_game_calls.load() == 2 && g_chat_state.queue.empty(), "with an own jump in front each line reaches the game once");
        // Every caller looks like the mod with the jump from here, so that is the name in the log.
        check(count_logs("own jump in front of Kiln's hook") == 1 && count_logs("mod-jump:") == 1,
              "and the log names the mod with the jump, once");
        const int before = g_game_calls.load();
        send_from_exe(g_gf_state.entry.fn(), fake_client, 0x78, 255, "KILN 1", 6, 0x404, 0);  // a Kiln mod's line, sent by Kiln
        for (int i = 0; i < 5; ++i) play_queue(fake_client, 100);
        check(g_game_calls.load() == before + 1 && g_chat_state.send_calls == 0, "and a line Kiln itself sends does too");
    }

    kgreeneye::lines::reset_for_test();
    hot::Stop();
    Sleep(300);  // let watcher exit cleanly before teardown
    fs::remove_all(mods_root, ec);

    std::printf("lines_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
