// SPDX-License-Identifier: MIT
// Controller input capture tests (LANE-3C-PAD): exercises hot.cpp, src/input/pad.*, src/input/state.*, and
// src/imports/bind.cpp against a stand-in xinput1_4.dll (with real first bytes), stand-in mods that filter and read as
// input_binds.h does, a stand-in Kiln XInput hook on top, a stand-in KilnUiApi, and a stand-in winmm joyGetPosEx DLL.
// Run under Wine via tests/pad.sh.
#include "../src/host/hot.cpp"

#include <mmsystem.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "imports/bind.h"
#include "input/pad.h"
#include "input/state.h"
#include "kiln/place.h"
#include "kiln/same_code.h"
#include "kiln_native.h"
#include "nlohmann/json.hpp"
#include "record.h"
#include "services/kiln_ui.h"

namespace fs = std::filesystem;
namespace place = kgreeneye::place;
namespace record = kgreeneye::record;
namespace input = kgreeneye::input;

namespace kgreeneye {
void Log(const char*, ...) {}
void ModLog(size_t, const char*) {}
std::string Narrow(const std::wstring& w) { return kcompat::to_utf8(w); }
std::wstring Wide(const std::string& s) { return kcompat::to_wide(s); }
}  // namespace kgreeneye

namespace {

constexpr uint16_t kBtnA = 0x1000;
constexpr uint16_t kBtnB = 0x2000;
constexpr uint16_t kBtnX = 0x4000;
constexpr uint16_t kBtnY = 0x8000;
constexpr uint16_t kBtnLB = 0x0100;
constexpr uint16_t kBtnGuide = 0x0400;
constexpr uint32_t kBitLT = 1u << 16;
constexpr uint32_t kBitRT = 1u << 17;

struct PadGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct PadXState {
    DWORD dwPacketNumber;
    PadGamepad Gamepad;
};
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, PadXState*);
using SetStateFn = void (*)(DWORD, DWORD, DWORD, uint16_t, uint8_t, uint8_t, int16_t, int16_t, int16_t, int16_t);
using GetCallsFn = uint32_t (*)(DWORD);
using JoySetFn = void (*)(UINT, MMRESULT, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD);

struct PadModObs {
    uint32_t tag;
    uint32_t detour_calls;
    uint32_t detour_ex_calls;
    uint16_t last_seen_buttons;
    uint8_t last_seen_lt;
    uint8_t last_seen_rt;
    DWORD last_seen_packet;
    uint32_t b_edges;
    bool hooked;
    bool hooked_ex;
};

int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what, const std::string& detail = "") {
    std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    std::fflush(stdout);
    ok ? ++g_pass : ++g_fail;
}

// Wait for GetTickCount64() to advance so src/input/state.cpp's per-tick cache refreshes cleanly.
void next_tick() {
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() == t0) Sleep(1);
}

// ---- Stand-in KilnUiApi --------------------------------------------------------------------------------------------
std::atomic<uint8_t> g_capturing{0};
std::atomic<bool> g_keys_blocked{false};

KilnResult KILN_CALL fake_ui_status(KilnUiStatus* out) {
    if (!out || out->size < sizeof(KilnUiStatus)) return KILN_ERR_INVALID_ARGUMENT;
    std::memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->capturing = g_capturing.load(std::memory_order_acquire);
    return KILN_OK;
}
bool KILN_CALL fake_mod_keys_blocked() { return g_keys_blocked.load(std::memory_order_acquire); }

KilnUiApi make_fake_ui() {
    KilnUiApi ui{};
    ui.header.size = sizeof(KilnUiApi);
    ui.header.version = KILN_UI_VERSION;
    ui.status = &fake_ui_status;
    ui.mod_keys_blocked = &fake_mod_keys_blocked;
    return ui;
}

void set_capture(bool on) {
    g_capturing.store(on ? 1 : 0, std::memory_order_release);
    next_tick();
}

// ---- Stand-in kiln.hooks (chains raw_detour on opened modules, newest first) ---------------------------------------
struct FakeLink {
    KilnHandle handle;
    int priority;
    std::string label;
    void* fn;
    uint8_t* cont;
};
struct FakeChain {
    uint8_t* entry;
    uint8_t* trampoline;
    std::vector<FakeLink> links;
};
std::map<uintptr_t, FakeChain> g_chains;
KilnHandle g_next_handle = 1;

uint8_t* jump_cell(void* to) {
    auto* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    const uint8_t head[] = {0xFF, 0x25, 10, 0, 0, 0};
    std::memcpy(t, head, 6);
    std::memcpy(t + 16, &to, 8);
    FlushInstructionCache(GetCurrentProcess(), t, 32);
    return t;
}
void point(uint8_t* cell, void* to) { InterlockedExchangePointer(reinterpret_cast<void* volatile*>(cell + 16), to); }
void relink(FakeChain& c) {
    for (size_t i = 0; i < c.links.size(); ++i)
        point(c.links[i].cont, i + 1 < c.links.size() ? c.links[i + 1].fn : static_cast<void*>(c.trampoline));
    point(c.entry, c.links.empty() ? static_cast<void*>(c.trampoline) : c.links[0].fn);
}

KilnResult KILN_CALL fake_open_module(KilnOwner, KilnStr name, KilnHooksModule* out) {
    std::string s(name.ptr, name.len);
    HMODULE m = GetModuleHandleW(kcompat::to_wide(s).c_str());
    if (!m) {
        const size_t slash = s.find_last_of("\\/");
        if (slash != std::string::npos) m = GetModuleHandleW(kcompat::to_wide(s.substr(slash + 1)).c_str());
    }
    if (!m) return KILN_ERR_NOT_FOUND;
    out->base = reinterpret_cast<uintptr_t>(m);
    return KILN_OK;
}

KilnResult KILN_CALL fake_raw_detour(KilnOwner, uintptr_t target, const KilnHookOrder* order, void* fn, void** original,
                                     KilnHandle* out) {
    auto it = g_chains.find(target);
    if (it == g_chains.end()) {
        auto* p = reinterpret_cast<uint8_t*>(target);
        size_t len = 0;
        while (len < 14) {
            const size_t n = kgreeneye::instruction_length(p + len, 16);
            if (!n || p[len] == 0xE8 || p[len] == 0xE9 || (p[len] & 0xF0) == 0x70) return KILN_ERR_UNAVAILABLE;
            len += n;
        }
        auto* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        std::memcpy(t, p, len);
        const uint8_t back[] = {0xFF, 0x25, 0, 0, 0, 0};
        std::memcpy(t + len, back, 6);
        const uintptr_t to = target + len;
        std::memcpy(t + len + 6, &to, 8);
        FlushInstructionCache(GetCurrentProcess(), t, 128);
        FakeChain c{jump_cell(t), t, {}};
        std::vector<uint8_t> jmp(len, 0x90);
        std::memcpy(jmp.data(), back, 6);
        std::memcpy(jmp.data() + 6, &c.entry, 8);
        DWORD old = 0;
        VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &old);
        std::memcpy(p, jmp.data(), len);
        VirtualProtect(p, len, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, len);
        it = g_chains.emplace(target, std::move(c)).first;
    }
    FakeChain& c = it->second;
    const int prio = order ? order->priority : 0;
    const std::string label = order && order->label.ptr ? std::string(order->label.ptr, order->label.len) : "";
    auto pos = c.links.begin();
    while (pos != c.links.end() && pos->priority > prio) ++pos;
    FakeLink link{g_next_handle++, prio, label, fn, jump_cell(c.trampoline)};
    *original = link.cont;
    *out = link.handle;
    c.links.insert(pos, link);
    relink(c);
    return KILN_OK;
}

KilnResult KILN_CALL fake_revoke(KilnHandle handle) {
    for (auto& [_, c] : g_chains)
        for (auto it = c.links.begin(); it != c.links.end(); ++it)
            if (it->handle == handle) {
                c.links.erase(it);
                relink(c);
                return KILN_OK;
            }
    return KILN_ERR_NOT_FOUND;
}

KilnResult KILN_CALL fake_code_state(uintptr_t at, size_t, uint32_t* state, uint64_t* gen) {
    *state = g_chains.count(at) ? KILN_CODE_MANAGED : KILN_CODE_ORIGINAL;
    *gen = 1;
    return KILN_OK;
}

place::Placer g_placer;
KilnResult chain_place(const std::string& id, const place::Spot& spot, void* fn, void** orig, place::Chained* out) {
    return g_placer.place(1, id, spot, fn, orig, out);
}
void chain_remove(const place::Chained& link) { g_placer.remove(link); }
bool chain_kilns(uintptr_t at, size_t n) { return g_placer.kilns(at, n); }
const hot::ChainFns g_chain_fns{&chain_place, &chain_remove, &chain_kilns};

// ---- Stand-in Kiln XInput hook ON TOP of the mods (mirrors $K/native/services/ui/input.cpp) ------------------------
XInputGetStateFn g_kiln_next = nullptr;
XInputGetStateFn g_kiln_next_ex = nullptr;
uint32_t g_kiln_tail[4]{};
PadXState g_kiln_seen[4]{};
DWORD g_kiln_seen_rc[4]{};
PadXState g_kiln_seen_ex[4]{};

uint32_t kiln_held(const PadGamepad& g) {
    return (g.wButtons & 0xF3FFu) | (g.bLeftTrigger >= 30 ? kBitLT : 0u) | (g.bRightTrigger >= 30 ? kBitRT : 0u);
}

DWORD kiln_poll(XInputGetStateFn next, DWORD user, PadXState* st, bool is_ex) {
    const DWORD r = next(user, st);
    if (user >= 4) return r;
    if (is_ex) {
        if (r == ERROR_SUCCESS && st) g_kiln_seen_ex[user] = *st;
    } else {
        g_kiln_seen_rc[user] = r;
        if (r == ERROR_SUCCESS && st) g_kiln_seen[user] = *st;
    }
    if (r != ERROR_SUCCESS || !st) {
        g_kiln_tail[user] = 0;
        return r;
    }
    const uint32_t h = kiln_held(st->Gamepad);
    if (g_capturing.load(std::memory_order_acquire)) {
        g_kiln_tail[user] = h;
        std::memset(&st->Gamepad, 0, sizeof(st->Gamepad));
    } else {
        g_kiln_tail[user] &= h;
        const uint32_t hide = g_kiln_tail[user];
        st->Gamepad.wButtons &= static_cast<WORD>(~(hide & 0xFFFFu));
        if (hide & kBitLT) st->Gamepad.bLeftTrigger = 0;
        if (hide & kBitRT) st->Gamepad.bRightTrigger = 0;
    }
    return r;
}

DWORD WINAPI hk_kiln_xinput(DWORD user, PadXState* st) { return kiln_poll(g_kiln_next, user, st, false); }
DWORD WINAPI hk_kiln_xinput_ex(DWORD user, PadXState* st) { return kiln_poll(g_kiln_next_ex, user, st, true); }

void install_kiln_top_hook(uint8_t* fn, void* hk, XInputGetStateFn* out_next) {
    void* target_next = nullptr;
    if (jumppatch::KindOf(fn) != jumppatch::None) {
        target_next = jumppatch::Destination(fn);
    } else {
        auto* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        std::memcpy(tramp, fn, 13);
        const uint8_t back[] = {0xFF, 0x25, 0, 0, 0, 0};
        std::memcpy(tramp + 13, back, 6);
        const uintptr_t ret = reinterpret_cast<uintptr_t>(fn + 13);
        std::memcpy(tramp + 19, &ret, 8);
        FlushInstructionCache(GetCurrentProcess(), tramp, 64);
        target_next = tramp;
    }
    *out_next = reinterpret_cast<XInputGetStateFn>(target_next);
    uint8_t patch[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    std::memcpy(patch + 2, &hk, 8);
    DWORD old = 0;
    VirtualProtect(fn, sizeof(patch), PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(fn, patch, sizeof(patch));
    VirtualProtect(fn, sizeof(patch), old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, sizeof(patch));
}

// ---- Mod helper ----------------------------------------------------------------------------------------------------
struct ModHandle {
    std::string id;
    fs::path dir;
    fs::path dll;
    hot::Mod* mod = nullptr;
    HMODULE current() const { return mod && mod->active.load() ? mod->active.load()->module : nullptr; }
    HMODULE gen(size_t i) const { return mod && i < mod->generations.size() ? mod->generations[i]->module : nullptr; }
    void set_filter(uint16_t mask, bool panel) const {
        if (auto* f = reinterpret_cast<void (*)(uint16_t, bool)>(GetProcAddress(current(), "PadModSetFilter")))
            f(mask, panel);
    }
    void reset_obs() const {
        if (auto* f = reinterpret_cast<void (*)()>(GetProcAddress(current(), "PadModResetObs"))) f();
    }
    PadModObs obs(HMODULE m = nullptr) const {
        PadModObs o{};
        if (!m) m = current();
        if (auto* f = reinterpret_cast<void (*)(PadModObs*)>(GetProcAddress(m, "PadModGetObs"))) f(&o);
        return o;
    }
    DWORD read(DWORD user, PadXState* st, HMODULE m = nullptr) const {
        if (!m) m = current();
        auto* f = reinterpret_cast<DWORD (*)(DWORD, PadXState*)>(GetProcAddress(m, "PadModRead"));
        return f ? f(user, st) : ERROR_DEVICE_NOT_CONNECTED;
    }
    DWORD read_ex(DWORD user, PadXState* st, HMODULE m = nullptr) const {
        if (!m) m = current();
        auto* f = reinterpret_cast<DWORD (*)(DWORD, PadXState*)>(GetProcAddress(m, "PadModReadEx"));
        return f ? f(user, st) : ERROR_DEVICE_NOT_CONNECTED;
    }
    void* orig_ptr(HMODULE m = nullptr) const {
        if (!m) m = current();
        auto* f = reinterpret_cast<void* (*)()>(GetProcAddress(m, "PadModGetOrigPtr"));
        return f ? f() : nullptr;
    }
};

fs::path exe_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}

ModHandle start_mod(const fs::path& root, const std::string& id, const std::string& name, const std::wstring& src_dll,
                    size_t index, bool* ok_out = nullptr) {
    ModHandle h;
    h.id = id;
    h.dir = root / kcompat::to_wide(id);
    fs::create_directories(h.dir);
    h.dll = h.dir / L"mod.dll";
    fs::copy_file(exe_dir() / src_dll, h.dll, fs::copy_options::overwrite_existing);
    hot::ModInfo info;
    info.id = id;
    info.name = name;
    info.version = "1.0";
    info.dir = h.dir.wstring() + L"\\";
    info.dll = h.dll.wstring();
    info.index = index;
    bool ok = false;
    hot::StartMod(info, &ok);
    if (ok_out) *ok_out = ok;
    h.mod = hot::g_mods.back().get();
    return h;
}

bool reload_mod(ModHandle& h, const std::wstring& new_src_dll) {
    fs::copy_file(exe_dir() / new_src_dll, h.dll, fs::copy_options::overwrite_existing);
    std::string why;
    hot::Generation* g = hot::Load(*h.mod, why);
    if (!g) return false;
    EnterCriticalSection(&hot::g_pendingLock);
    h.mod->pending = g;
    LeaveCriticalSection(&hot::g_pendingLock);
    hot::Poll();
    return h.mod->active.load() == g;
}

void remove_quiet(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(p, ec);
}

void print_row(const char* label, uint16_t hw, uint16_t modA_det, uint16_t modB_det, uint16_t modA_rd, uint16_t modB_rd,
               uint16_t kiln, uint16_t game) {
    std::printf("TABLE %-28s | hw=%04x | A.det=%04x B.det=%04x | A.rd=%04x B.rd=%04x | kiln=%04x | game=%04x\n",
                label, hw, modA_det, modB_det, modA_rd, modB_rd, kiln, game);
}

void setup_env(const fs::path& game_dir, int side, bool hot_reload, bool with_chain, bool with_ui, KilnUiApi* ui_storage,
               KilnHooksApi* hooks_storage) {
    fs::create_directories(game_dir);
    if (with_ui) {
        *ui_storage = make_fake_ui();
        input::use(ui_storage);
    } else {
        input::use(nullptr);
    }
    hot::Init(side, game_dir.wstring() + L"\\", hot_reload, nullptr, 0);
    if (with_chain) {
        *hooks_storage = {};
        hooks_storage->header.size = sizeof(KilnHooksApi);
        hooks_storage->header.version = KILN_HOOKS_VERSION;
        hooks_storage->raw_detour = &fake_raw_detour;
        hooks_storage->revoke = &fake_revoke;
        hooks_storage->open_module = &fake_open_module;
        hooks_storage->code_state = &fake_code_state;
        g_placer.use({hooks_storage, nullptr, nullptr, nullptr});
        hot::SetChain(&g_chain_fns);
    }
}

void verify_xinput_prologues(HMODULE xmod) {
    static const uint8_t kPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30};
    static const uint8_t kPrologueEx[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};
    auto* fn = reinterpret_cast<const uint8_t*>(GetProcAddress(xmod, "XInputGetState"));
    auto* fnEx = reinterpret_cast<const uint8_t*>(GetProcAddress(xmod, MAKEINTRESOURCEA(100)));
    check(fn && std::memcmp(fn, kPrologue, sizeof(kPrologue)) == 0, "stand-in xinput1_4 XInputGetState has real 13-byte prologue");
    check(fnEx && std::memcmp(fnEx, kPrologueEx, sizeof(kPrologueEx)) == 0, "stand-in xinput1_4 ordinal 100 has real 15-byte prologue");
}

// ---- Scenario: ab / ba / own-jump (two mods in both orders, full who-sees-what table) -------------------------------
void run_table_scenario(bool reverse_order, bool with_chain) {
    const std::string tag = std::string(reverse_order ? "ba" : "ab") + (with_chain ? "-chain" : "-own");
    const fs::path root = exe_dir() / ("tmp_" + tag);
    remove_quiet(root);
    KilnUiApi ui{};
    KilnHooksApi hooks{};
    setup_env(root, kGreeneyeClient, false, with_chain, true, &ui, &hooks);

    HMODULE xmod = LoadLibraryW(L"xinput1_4.dll");
    check(xmod != nullptr, tag + ": loaded stand-in xinput1_4.dll");
    verify_xinput_prologues(xmod);
    auto set_hw = reinterpret_cast<SetStateFn>(GetProcAddress(xmod, "PadTestSetState"));
    auto get_calls = reinterpret_cast<GetCallsFn>(GetProcAddress(xmod, "PadTestGetCalls"));
    auto* xget = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, "XInputGetState"));
    auto* xget_ex = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, MAKEINTRESOURCEA(100)));
    auto* xcaps = reinterpret_cast<DWORD(WINAPI*)(DWORD, DWORD, void*)>(GetProcAddress(xmod, "XInputGetCapabilities"));
    auto* xset = reinterpret_cast<DWORD(WINAPI*)(DWORD, void*)>(GetProcAddress(xmod, "XInputSetState"));

    bool ok1 = false, ok2 = false;
    ModHandle modA, modB;
    if (!reverse_order) {
        modA = start_mod(root / L"mods", "mod-a", "Mod A", L"pad_mod_a.dll", 0, &ok1);
        modB = start_mod(root / L"mods", "mod-b", "Mod B", L"pad_mod_b.dll", 1, &ok2);
    } else {
        modB = start_mod(root / L"mods", "mod-b", "Mod B", L"pad_mod_b.dll", 0, &ok1);
        modA = start_mod(root / L"mods", "mod-a", "Mod A", L"pad_mod_a.dll", 1, &ok2);
    }
    check(ok1 && ok2, tag + ": both mods started");
    check(modA.obs().hooked && modA.obs().hooked_ex && modB.obs().hooked && modB.obs().hooked_ex,
          tag + ": both mods hooked XInputGetState and ordinal 100");

    // Kiln hooks on top AFTER the mods started (as real kiln.ui input_xinput_game_ready does).
    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget), reinterpret_cast<void*>(&hk_kiln_xinput), &g_kiln_next);
    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget_ex), reinterpret_cast<void*>(&hk_kiln_xinput_ex), &g_kiln_next_ex);

    // Verify record, hooks.txt and Describe name the mods and xinput1_4.dll, not our adapter.
    hot::WriteHookList();
    {
        std::ifstream hf(root / L"greeneye" / L"hooks.txt");
        std::string txt((std::istreambuf_iterator<char>(hf)), std::istreambuf_iterator<char>());
        check(txt.find("xinput1_4.dll+0x") != std::string::npos && txt.find("Mod A") != std::string::npos &&
                  txt.find("Mod B") != std::string::npos,
              tag + ": hooks.txt names xinput1_4.dll and the mods");
    }
    {
        const auto snap = record::snapshot();
        int modA_recs = 0, modB_recs = 0;
        for (const auto& p : snap.places) {
            if (p.mod == "mod-a" && (with_chain ? p.route == record::Route::Foreign && p.module == "xinput1_4.dll"
                                                : p.route == record::Route::OwnJump))
                ++modA_recs;
            if (p.mod == "mod-b" && (with_chain ? p.route == record::Route::Foreign && p.module == "xinput1_4.dll"
                                                : p.route == record::Route::OwnJump))
                ++modB_recs;
        }
        check(modA_recs == 2 && modB_recs == 2, tag + ": record names both mods and both xinput hooks");
    }
    {
        const auto desc = hot::Describe();
        check(desc.size() == 2 && desc[0].hooks == 2 && desc[1].hooks == 2 &&
                  desc[0].chained == (with_chain ? 2u : 0u),
              tag + ": Describe reports exact hook and chained counts");
    }

    // ---- 1. No capture ----
    set_capture(false);
    modA.set_filter(kBtnA, false);
    modB.set_filter(kBtnX, false);
    modA.reset_obs();
    modB.reset_obs();
    set_hw(0, ERROR_SUCCESS, 10, kBtnA | kBtnX | kBtnY | kBtnGuide, 200, 0, 1111, -2222, 3333, -4444);
    set_hw(1, ERROR_SUCCESS, 20, kBtnLB, 0, 150, 0, 0, 0, 0);
    set_hw(2, ERROR_DEVICE_NOT_CONNECTED, 0, 0, 0, 0, 0, 0, 0, 0);

    PadXState game_st{}, rdA{}, rdB{}, game_ex{};
    check(xget(0, &game_st) == ERROR_SUCCESS, tag + " [no-capture]: game XInputGetState succeeds");
    const auto oA1 = modA.obs(), oB1 = modB.obs();
    check(modA.read(0, &rdA) == ERROR_SUCCESS && modB.read(0, &rdB) == ERROR_SUCCESS, tag + " [no-capture]: mod reads succeed");
    print_row((tag + " no-capture").c_str(), kBtnA | kBtnX | kBtnY, oA1.last_seen_buttons, oB1.last_seen_buttons,
              rdA.Gamepad.wButtons, rdB.Gamepad.wButtons, g_kiln_seen[0].Gamepad.wButtons, game_st.Gamepad.wButtons);

    check(oA1.detour_calls == 1 && oB1.detour_calls == 1, tag + " [no-capture]: both detours ran once on game poll");
    check(g_kiln_seen[0].Gamepad.wButtons == kBtnY && game_st.Gamepad.wButtons == kBtnY && game_st.Gamepad.bLeftTrigger == 200 &&
              game_st.Gamepad.sThumbLX == 1111 && game_st.dwPacketNumber == 10,
          tag + " [no-capture]: game sees Y + trigger + stick (A and X filtered by mods)");
    const uint16_t wantA_rd = reverse_order ? static_cast<uint16_t>(kBtnA | kBtnY) : static_cast<uint16_t>(kBtnA | kBtnX | kBtnY);
    const uint16_t wantB_rd = reverse_order ? static_cast<uint16_t>(kBtnA | kBtnX | kBtnY) : static_cast<uint16_t>(kBtnX | kBtnY);
    check(rdA.Gamepad.wButtons == wantA_rd && rdB.Gamepad.wButtons == wantB_rd,
          tag + " [no-capture]: each mod's ReadPad sees what lies behind it");

    // Ordinal 100 (Guide bit 0x0400 passes through untouched when not captured)
    check(xget_ex(0, &game_ex) == ERROR_SUCCESS && game_ex.Gamepad.wButtons == (kBtnY | kBtnGuide),
          tag + " [no-capture]: ordinal 100 passes Guide bit through");

    // XInputGetCapabilities and XInputSetState stay untouched
    uint8_t caps_buf[32]{};
    uint32_t vib = 0;
    const uint32_t c_before = get_calls(2), s_before = get_calls(3);
    check(xcaps(0, 0, caps_buf) == ERROR_SUCCESS && xset(0, &vib) == ERROR_SUCCESS &&
              get_calls(2) == c_before + 1 && get_calls(3) == s_before + 1,
          tag + " [no-capture]: XInputGetCapabilities and XInputSetState pass straight through");

    // ---- 2. Capture begins with a button held (0 -> 1 while A is held, and Mod A's panel open!) ----
    // Before capture: A is held, Mod A's panel is open (hides 0xFFFF from game)
    modA.set_filter(0, true);  // panel open -> hides everything!
    set_hw(0, ERROR_SUCCESS, 11, kBtnA, 0, 0, 5000, 0, 0, 0);
    xget(0, &game_st);
    check(g_kiln_seen[0].Gamepad.wButtons == 0 && game_st.Gamepad.wButtons == 0,
          tag + " [pre-capture panel]: before capture, mod panel hides A");
    check(modA.read(0, &rdA) == ERROR_SUCCESS && rdA.Gamepad.wButtons == kBtnA,
          tag + " [pre-capture panel]: before capture, Mod A ReadPad sees A held");

    // Capture begins with A still held!
    set_capture(true);
    const uint32_t detA_before = modA.obs().detour_calls, detB_before = modB.obs().detour_calls;
    const uint32_t detA_ex_before = modA.obs().detour_ex_calls, detB_ex_before = modB.obs().detour_ex_calls;
    check(xget(0, &game_st) == ERROR_SUCCESS, tag + " [cap-begin]: game poll succeeds");
    check(xget_ex(0, &game_ex) == ERROR_SUCCESS, tag + " [cap-begin]: game ordinal-100 poll succeeds");
    check(modA.read(0, &rdA) == ERROR_SUCCESS && modB.read(0, &rdB) == ERROR_SUCCESS, tag + " [cap-begin]: mod reads succeed");
    print_row((tag + " cap-begin (A held)").c_str(), kBtnA, 0, 0, rdA.Gamepad.wButtons, rdB.Gamepad.wButtons,
              g_kiln_seen[0].Gamepad.wButtons, game_st.Gamepad.wButtons);

    check(modA.obs().detour_calls == detA_before && modB.obs().detour_calls == detB_before &&
              modA.obs().detour_ex_calls == detA_ex_before && modB.obs().detour_ex_calls == detB_ex_before,
          tag + " [cap-begin]: neither mod's detour runs while captured");
    check(g_kiln_seen[0].Gamepad.wButtons == kBtnA && g_kiln_seen[0].Gamepad.sThumbLX == 5000 &&
              g_kiln_seen[0].dwPacketNumber == 11,
          tag + " [cap-begin]: Kiln sees real A + stick (mod panel cannot steal buttons from Kiln)");
    check(game_st.Gamepad.wButtons == 0 && game_st.Gamepad.sThumbLX == 0 && game_st.dwPacketNumber == 11,
          tag + " [cap-begin]: game sees idle pad with packet preserved");
    check(rdA.Gamepad.wButtons == 0 && rdA.Gamepad.sThumbLX == 0 && rdA.dwPacketNumber == 11 &&
              rdB.Gamepad.wButtons == 0 && rdB.Gamepad.sThumbLX == 0 && rdB.dwPacketNumber == 11,
          tag + " [cap-begin]: both mods' ReadPad immediately see idle (A released) with packet preserved");
    // Disconnected pad stays disconnected
    PadXState disc{};
    check(modA.read(2, &disc) == ERROR_DEVICE_NOT_CONNECTED && modB.read(2, &disc) == ERROR_DEVICE_NOT_CONNECTED,
          tag + " [cap-begin]: disconnected pad keeps ERROR_DEVICE_NOT_CONNECTED");

    // ---- 3. During capture: release A, press B + LT=200 on pad 0, press X on pad 1 ----
    set_hw(0, ERROR_SUCCESS, 12, kBtnB, 200, 0, -9000, 8000, 0, 0);
    set_hw(1, ERROR_SUCCESS, 21, kBtnX, 0, 180, 0, 0, 0, 0);
    xget(0, &game_st);
    xget(1, &game_st);
    PadXState rdA_ex{};
    check(modA.read(0, &rdA) == ERROR_SUCCESS && rdA.Gamepad.wButtons == 0 && rdA.Gamepad.bLeftTrigger == 0 &&
              rdA.Gamepad.sThumbLX == 0 && rdA.dwPacketNumber == 12,
          tag + " [during-cap]: Mod A ReadPad sees idle pad (B+LT+sticks zeroed, packet 12)");
    check(modA.read_ex(0, &rdA_ex) == ERROR_SUCCESS && rdA_ex.Gamepad.wButtons == 0 && rdA_ex.Gamepad.bLeftTrigger == 0 &&
              rdA_ex.dwPacketNumber == 12,
          tag + " [during-cap]: Mod A ReadPadEx sees idle pad");
    check(g_kiln_seen[0].Gamepad.wButtons == kBtnB && g_kiln_seen[0].Gamepad.bLeftTrigger == 200 &&
              g_kiln_seen[1].Gamepad.wButtons == kBtnX && g_kiln_seen[1].Gamepad.bRightTrigger == 180,
          tag + " [during-cap]: Kiln sees real B+LT on pad 0 and X+RT on pad 1");

    // ---- 4. Capture ends with B + LT still held on pad 0 (plus newly pressed Y), and X released on pad 1 ----
    modA.set_filter(kBtnA, false);  // close panel, back to normal chord filter
    modB.set_filter(kBtnX, false);
    modA.reset_obs();
    modB.reset_obs();
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 13, kBtnB | kBtnY, 200, 0, 1234, 0, 0, 0);
    set_hw(1, ERROR_SUCCESS, 22, 0, 0, 0, 0, 0, 0, 0);  // pad 1 released X and RT

    check(xget(0, &game_st) == ERROR_SUCCESS, tag + " [cap-end]: game poll pad 0 succeeds");
    const auto oA_end = modA.obs(), oB_end = modB.obs();
    check(modA.read(0, &rdA) == ERROR_SUCCESS && modB.read(0, &rdB) == ERROR_SUCCESS, tag + " [cap-end]: mod reads pad 0 succeed");
    print_row((tag + " cap-end (B+LT+Y)").c_str(), kBtnB | kBtnY, oA_end.last_seen_buttons, oB_end.last_seen_buttons,
              rdA.Gamepad.wButtons, rdB.Gamepad.wButtons, g_kiln_seen[0].Gamepad.wButtons, game_st.Gamepad.wButtons);

    check(oA_end.detour_calls == 1 && oB_end.detour_calls == 1, tag + " [cap-end]: both detours ran once capture ended");
    check(oA_end.last_seen_buttons == kBtnY && oA_end.last_seen_lt == 0 && oA_end.b_edges == 0 &&
              oB_end.last_seen_buttons == kBtnY && oB_end.last_seen_lt == 0 && oB_end.b_edges == 0,
          tag + " [cap-end]: neither mod's detour sees held B or LT (sees new Y only)");
    check(rdA.Gamepad.wButtons == kBtnY && rdA.Gamepad.bLeftTrigger == 0 && rdA.Gamepad.sThumbLX == 1234 &&
              rdB.Gamepad.wButtons == kBtnY && rdB.Gamepad.bLeftTrigger == 0 && rdB.Gamepad.sThumbLX == 1234,
          tag + " [cap-end]: neither mod's ReadPad sees held B or LT (sees new Y + stick)");
    check(g_kiln_seen[0].Gamepad.wButtons == (kBtnB | kBtnY) && g_kiln_seen[0].Gamepad.bLeftTrigger == 200,
          tag + " [cap-end]: Kiln STILL sees real B + LT + Y (tail not stolen from Kiln)");
    check(game_st.Gamepad.wButtons == kBtnY && game_st.Gamepad.bLeftTrigger == 0,
          tag + " [cap-end]: game sees Y only (Kiln's tail hid B and LT)");

    // Even with the inner mod's panel open during tail, outer mod still doesn't see B and Kiln still sees B!
    (reverse_order ? modB : modA).set_filter(0, true);
    check(xget(0, &game_st) == ERROR_SUCCESS, tag + " [cap-end inner-panel]: game poll succeeds");
    check((reverse_order ? modA : modB).obs().b_edges == 0,
          tag + " [cap-end inner-panel]: outer mod still sees no B edge");
    check((g_kiln_seen[0].Gamepad.wButtons & kBtnB) != 0 && g_kiln_seen[0].Gamepad.bLeftTrigger == 200,
          tag + " [cap-end inner-panel]: Kiln STILL sees B + LT despite inner mod panel hiding everything");
    (reverse_order ? modB : modA).set_filter(reverse_order ? kBtnX : kBtnA, false);

    // Pad 1 (released X+RT) then presses X again -> works immediately (per-pad isolation from pad 0's tail!)
    xget(1, &game_st);
    set_hw(1, ERROR_SUCCESS, 23, kBtnX | kBtnB, 0, 180, 0, 0, 0, 0);
    check(modA.read(1, &rdA) == ERROR_SUCCESS && rdA.Gamepad.wButtons == (reverse_order ? kBtnB : (kBtnX | kBtnB)) &&
              rdA.Gamepad.bRightTrigger == 180,
          tag + " [per-pad]: pad 1 cleared independently of pad 0's still-held B+LT");

    // Pad 0 releases B while keeping LT=200 -> B clears, LT stays hidden!
    set_hw(0, ERROR_SUCCESS, 14, 0, 200, 0, 0, 0, 0, 0);
    xget(0, &game_st);
    set_hw(0, ERROR_SUCCESS, 15, kBtnB, 200, 0, 0, 0, 0, 0);
    xget(0, &game_st);
    modA.read(0, &rdA);
    check(rdA.Gamepad.wButtons == kBtnB && rdA.Gamepad.bLeftTrigger == 0 && modA.obs().b_edges == 1 &&
              game_st.Gamepad.wButtons == kBtnB && game_st.Gamepad.bLeftTrigger == 0,
          tag + " [tail release B]: after B came up, new B reaches mods and game while held LT stays hidden");

    // Pad 0 releases LT (< 30), then pulls LT again -> reaches mods and game!
    set_hw(0, ERROR_SUCCESS, 16, 0, 20, 0, 0, 0, 0, 0);
    xget(0, &game_st);
    set_hw(0, ERROR_SUCCESS, 17, 0, 180, 0, 0, 0, 0, 0);
    xget(0, &game_st);
    modA.read(0, &rdA);
    check(rdA.Gamepad.bLeftTrigger == 180 && game_st.Gamepad.bLeftTrigger == 180,
          tag + " [tail release LT]: after LT came up, new LT pull reaches mods and game");

    remove_quiet(root);
}

// ---- Scenario: reload (hot reload during capture, declined reload, dropped hook, declined first start) -------------
void run_reload_scenario() {
    const fs::path root = exe_dir() / "tmp_reload";
    remove_quiet(root);
    KilnUiApi ui{};
    KilnHooksApi hooks{};
    setup_env(root, kGreeneyeClient, true, true, true, &ui, &hooks);

    HMODULE xmod = LoadLibraryW(L"xinput1_4.dll");
    auto set_hw = reinterpret_cast<SetStateFn>(GetProcAddress(xmod, "PadTestSetState"));
    auto* xget = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, "XInputGetState"));
    auto* xget_ex = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, MAKEINTRESOURCEA(100)));

    // 1. Declined first start: mod hooks XInputGetState then returns false.
    bool ok_dec = true;
    ModHandle dec = start_mod(root / L"mods", "mod-dec", "Decline Mod", L"pad_mod_decline.dll", 0, &ok_dec);
    check(!ok_dec, "reload [declined-first]: declined mod did not become active");
    HMODULE dec_mod = dec.gen(0);

    // 2. Real mod A (gen 1: filters A = 0x1000)
    bool okA = false;
    ModHandle modA = start_mod(root / L"mods", "mod-a", "Mod A", L"pad_mod_a.dll", 1, &okA);
    check(okA, "reload [gen1]: Mod A gen 1 started");
    HMODULE gen1 = modA.current();
    void* orig_gen1 = modA.orig_ptr(gen1);

    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget), reinterpret_cast<void*>(&hk_kiln_xinput), &g_kiln_next);
    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget_ex), reinterpret_cast<void*>(&hk_kiln_xinput_ex), &g_kiln_next_ex);
    hot::g_starting = false;  // enable Poll()

    // Stray read on declined mod's retained original does not crash
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 1, kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    PadXState st{};
    check(dec.read(0, &st, dec_mod) == ERROR_SUCCESS, "reload [declined-first]: stray ReadPad on declined mod stays safe");

    // Verify gen 1 filters A (not Y)
    xget(0, &st);
    check(st.Gamepad.wButtons == kBtnY && modA.obs(gen1).detour_calls == 1, "reload [gen1]: gen 1 filters A");

    // Enter capture and RELOAD Mod A to v2 (filters Y = 0x8000) DURING capture!
    set_capture(true);
    set_hw(0, ERROR_SUCCESS, 2, kBtnB | kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    check(reload_mod(modA, L"pad_mod_v2.dll"), "reload [during-cap]: Mod A reloaded to gen 2 during capture");
    HMODULE gen2 = modA.current();
    check(gen2 != gen1 && modA.obs(gen2).tag == 20, "reload [during-cap]: gen 2 is active");
    check(modA.orig_ptr(gen2) == orig_gen1, "reload [during-cap]: OwnSlot reused the same pad slot and original");

    const uint32_t g1_calls_before = modA.obs(gen1).detour_calls;
    const uint32_t g2_calls_before = modA.obs(gen2).detour_calls;
    xget(0, &st);
    PadXState rd_g1{}, rd_g2{};
    check(modA.read(0, &rd_g2, gen2) == ERROR_SUCCESS && rd_g2.Gamepad.wButtons == 0 && rd_g2.dwPacketNumber == 2,
          "reload [during-cap]: gen 2 ReadPad sees idle during capture");
    check(modA.read(0, &rd_g1, gen1) == ERROR_SUCCESS && rd_g1.Gamepad.wButtons == 0 && rd_g1.dwPacketNumber == 2,
          "reload [during-cap]: retired gen 1 ReadPad still returns idle safely");
    check(modA.obs(gen1).detour_calls == g1_calls_before && modA.obs(gen2).detour_calls == g2_calls_before,
          "reload [during-cap]: neither gen 1 nor gen 2 detour runs during capture");
    check(g_kiln_seen[0].Gamepad.wButtons == (kBtnB | kBtnA | kBtnY),
          "reload [during-cap]: Kiln still sees real hardware state during reload-in-capture");

    // End capture with B still held, A+Y released then A+Y pressed again
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 3, kBtnB, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    check(modA.obs(gen1).detour_calls == g1_calls_before && modA.obs(gen2).detour_calls == g2_calls_before + 1,
          "reload [after-cap]: gen 2 detour (not gen 1) runs when capture ends");
    check(modA.obs(gen2).b_edges == 0 && g_kiln_seen[0].Gamepad.wButtons == kBtnB && st.Gamepad.wButtons == 0,
          "reload [after-cap]: B still hidden from gen 2 and game, visible to Kiln");

    // Release B, press A | Y -> gen 2 filters Y (leaves A!)
    set_hw(0, ERROR_SUCCESS, 4, 0, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    set_hw(0, ERROR_SUCCESS, 5, kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    check(st.Gamepad.wButtons == kBtnA && modA.obs(gen1).detour_calls == g1_calls_before,
          "reload [after-cap]: gen 2 filters Y and leaves A (gen 1 retired)");

    // Declined reload (gen 3 declines): gen 2 must stay active!
    check(!reload_mod(modA, L"pad_mod_decline.dll"), "reload [declined-reload]: gen 3 declined");
    check(modA.current() == gen2, "reload [declined-reload]: gen 2 remains active");
    set_hw(0, ERROR_SUCCESS, 6, kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    check(st.Gamepad.wButtons == kBtnA, "reload [declined-reload]: gen 2 filter still works after declined reload");

    // Reload that drops XInput hook (gen 4): must pass straight through!
    check(reload_mod(modA, L"pad_mod_drop.dll"), "reload [drop-hook]: gen 4 (no XInput hook) loaded");
    set_hw(0, ERROR_SUCCESS, 7, kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    check(st.Gamepad.wButtons == (kBtnA | kBtnY), "reload [drop-hook]: dropped hook passes straight through");

    remove_quiet(root);
}

// ---- Scenario: overflow (more XInput hooks than kPadSlots -> falls back to direct hook as today) -------------------
void run_overflow_scenario() {
    const fs::path root = exe_dir() / "tmp_overflow";
    remove_quiet(root);
    KilnUiApi ui{};
    KilnHooksApi hooks{};
    setup_env(root, kGreeneyeClient, false, true, true, &ui, &hooks);

    HMODULE xmod = LoadLibraryW(L"xinput1_4.dll");
    auto set_hw = reinterpret_cast<SetStateFn>(GetProcAddress(xmod, "PadTestSetState"));
    auto* xget = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, "XInputGetState"));

    // Fill all kPadSlots slots directly (2 per mod would be 32 mods; fill via claim so the very next mod overflows).
    std::vector<int> claimed;
    while (kgreeneye::input::g_pad_hook.claim) {
        void *d = nullptr, *o = nullptr;
        const int slot = kgreeneye::input::g_pad_hook.claim(reinterpret_cast<const void*>(xget), &d, &o);
        if (slot < 0) break;
        claimed.push_back(slot);
    }
    check(!claimed.empty(), "overflow: pad hook claimed its full table (" + std::to_string(claimed.size()) + " slots)");

    // Next mod hooking XInput must still succeed and fall back cleanly to today's direct hook!
    bool ok = false;
    ModHandle modA = start_mod(root / L"mods", "mod-over", "Overflow Mod", L"pad_mod_a.dll", 0, &ok);
    check(ok && modA.obs().hooked, "overflow: mod still starts and hooks XInput when pad slots are full");
    bool has_pad_slot = false;
    void* orig = modA.orig_ptr();
    for (const auto& s : hot::g_slots)
        if (s->owner == modA.mod && s->target == reinterpret_cast<uint8_t*>(xget) && s->base != orig) has_pad_slot = true;
    check(!has_pad_slot, "overflow: slot fell back to unwrapped direct hook");

    set_capture(true);
    set_hw(0, ERROR_SUCCESS, 1, kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    PadXState st{};
    check(xget(0, &st) == ERROR_SUCCESS && st.Gamepad.wButtons == kBtnY && modA.obs().detour_calls == 1,
          "overflow: fallback hook runs directly as today without crashing");

    for (int s : claimed) kgreeneye::input::g_pad_hook.release(s);
    remove_quiet(root);
}

// ---- Scenario: no-ui / server (without kiln.ui or on a server: nothing is placed, exact today's hooks) -------------
void run_inactive_scenario(bool server) {
    const std::string tag = server ? "server" : "no-ui";
    const fs::path root = exe_dir() / ("tmp_" + tag);
    remove_quiet(root);
    KilnUiApi ui{};
    KilnHooksApi hooks{};
    // On server: even if KilnUiApi existed (it wouldn't), side == kGreeneyeServer disables pad wrapping.
    setup_env(root, server ? kGreeneyeServer : kGreeneyeClient, false, true, false, &ui, &hooks);

    HMODULE xmod = LoadLibraryW(L"xinput1_4.dll");
    auto set_hw = reinterpret_cast<SetStateFn>(GetProcAddress(xmod, "PadTestSetState"));
    auto* xget = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, "XInputGetState"));

    bool ok = false;
    ModHandle modA = start_mod(root / L"mods", "mod-a", "Mod A", L"pad_mod_a.dll", 0, &ok);
    check(ok && modA.obs().hooked, tag + ": mod starts and hooks XInput");

    bool any_wrapped = false;
    void* orig = modA.orig_ptr();
    for (const auto& s : hot::g_slots)
        if (s->owner == modA.mod && s->target == reinterpret_cast<uint8_t*>(xget) && s->base != orig) any_wrapped = true;
    check(!any_wrapped, tag + ": no pad wrapper placed");

    set_hw(0, ERROR_SUCCESS, 1, kBtnA | kBtnY, 0, 0, 0, 0, 0, 0);
    PadXState st{};
    check(xget(0, &st) == ERROR_SUCCESS && st.Gamepad.wButtons == kBtnY && modA.obs().detour_calls == 1,
          tag + ": hook behaves identically to today");

    // joyGetPosEx through GetProcAddress also returns the raw pointer when kiln.ui is absent!
    kgreeneye::imports::Watch w{};
    kgreeneye::imports::install(w);
    bool ok2 = false;
    ModHandle modB = start_mod(root / L"mods", "mod-b", "Mod B", L"pad_mod_b.dll", 1, &ok2);
    check(ok2, tag + ": second mod loaded with imports bound");
    HMODULE winmm = LoadLibraryW(L"pad_winmm.dll");
    void* real_joy = reinterpret_cast<void*>(GetProcAddress(winmm, "joyGetPosEx"));
    void *got_joy = nullptr, *got_ord = nullptr, *got_other = nullptr, *got_miss = nullptr;
    DWORD miss_err = 0, joy_err = 0;
    JOYINFOEX ji{};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    auto call_joy = reinterpret_cast<MMRESULT (*)(HMODULE, UINT, JOYINFOEX*, void**, void**, void**, void**, DWORD*, DWORD*)>(
        GetProcAddress(modB.current(), "PadModCallJoy"));
    call_joy(winmm, 0, &ji, &got_joy, &got_ord, &got_other, &got_miss, &miss_err, &joy_err);
    check(got_joy == real_joy, tag + ": joyGetPosEx returns real address without kiln.ui");

    remove_quiet(root);
}

// ---- Scenario: joy (winmm joyGetPosEx via src/imports/bind.cpp GetProcAddress) -------------------------------------
void run_joy_scenario() {
    const fs::path root = exe_dir() / "tmp_joy";
    remove_quiet(root);
    KilnUiApi ui{};
    KilnHooksApi hooks{};
    setup_env(root, kGreeneyeClient, false, true, true, &ui, &hooks);

    kgreeneye::imports::Watch w{};
    kgreeneye::imports::install(w);

    bool ok = false;
    ModHandle modA = start_mod(root / L"mods", "mod-a", "Mod A", L"pad_mod_a.dll", 0, &ok);
    check(ok, "joy: mod started with imports bound");

    HMODULE winmm = LoadLibraryW(L"pad_winmm.dll");
    check(winmm != nullptr, "joy: loaded stand-in pad_winmm.dll");
    auto set_joy = reinterpret_cast<JoySetFn>(GetProcAddress(winmm, "PadJoySetState"));
    void* real_joy = reinterpret_cast<void*>(GetProcAddress(winmm, "joyGetPosEx"));
    void* real_ord = reinterpret_cast<void*>(GetProcAddress(winmm, MAKEINTRESOURCEA(100)));
    void* real_other = reinterpret_cast<void*>(GetProcAddress(winmm, "OtherProc"));

    auto call_joy = reinterpret_cast<MMRESULT (*)(HMODULE, UINT, JOYINFOEX*, void**, void**, void**, void**, DWORD*, DWORD*)>(
        GetProcAddress(modA.current(), "PadModCallJoy"));

    // 1. Not captured: passes through byte for byte; other names, ordinals, and errors stay exact
    set_capture(false);
    set_joy(0, JOYERR_NOERROR, 65000, 100, 50000, 12000, 40000, 20000, 0x0005u, 2, 9000);
    set_joy(1, JOYERR_UNPLUGGED, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    JOYINFOEX ji{};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    void *got_joy = nullptr, *got_ord = nullptr, *got_other = nullptr, *got_miss = nullptr;
    DWORD miss_err = 0, joy_err = 0;
    MMRESULT r = call_joy(winmm, 0, &ji, &got_joy, &got_ord, &got_other, &got_miss, &miss_err, &joy_err);
    check(got_joy != nullptr && got_joy != real_joy, "joy: GetProcAddress(\"joyGetPosEx\") returns adapter wrapper");
    check(got_ord == real_ord && got_other == real_other && got_miss == nullptr && miss_err == ERROR_PROC_NOT_FOUND,
          "joy: ordinals, other names, and missing-export errors pass through untouched");
    check(r == JOYERR_NOERROR && ji.dwXpos == 65000 && ji.dwYpos == 100 && ji.dwZpos == 50000 && ji.dwRpos == 12000 &&
              ji.dwUpos == 40000 && ji.dwVpos == 20000 && ji.dwButtons == 0x0005u && ji.dwButtonNumber == 2 &&
              ji.dwPOV == 9000,
          "joy [no-capture]: real joystick values pass through untouched");

    // 2. Captured: axes where they were at rest (the first reading), buttons 0, POV centred, unplugged stays unplugged
    set_capture(true);
    set_joy(0, JOYERR_NOERROR, 1, 65535, 3, 65535, 5, 65535, 0x0005u, 2, 18000);  // the player moves about in Kiln's page
    ji = {};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    r = call_joy(winmm, 0, &ji, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(r == JOYERR_NOERROR && ji.dwXpos == 65000 && ji.dwYpos == 100 && ji.dwZpos == 50000 && ji.dwRpos == 12000 &&
              ji.dwUpos == 40000 && ji.dwVpos == 20000 && ji.dwButtons == 0 && ji.dwButtonNumber == 0 &&
              ji.dwPOV == JOY_POVCENTERED,
          "joy [captured]: every axis comes back at rest with no buttons");
    ji = {};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    r = call_joy(winmm, 1, &ji, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(r == JOYERR_UNPLUGGED, "joy [captured]: unplugged joystick keeps JOYERR_UNPLUGGED");

    // 3. Capture ends with button 0x0004 still held, plus new button 0x0008 -> 0x0004 hidden until released!
    set_capture(false);
    set_joy(0, JOYERR_NOERROR, 40000, 32768, 32768, 32768, 32768, 32768, 0x000Cu, 2, JOY_POVCENTERED);
    ji = {};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    r = call_joy(winmm, 0, &ji, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(r == JOYERR_NOERROR && ji.dwButtons == 0x0008u && ji.dwButtonNumber == 1 && ji.dwXpos == 40000,
          "joy [cap-end]: button held during capture stays hidden, new button passes through");

    // Release 0x0004, then press 0x0004 again -> passes through
    set_joy(0, JOYERR_NOERROR, 32768, 32768, 32768, 32768, 32768, 32768, 0, 0, JOY_POVCENTERED);
    call_joy(winmm, 0, &ji, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    set_joy(0, JOYERR_NOERROR, 32768, 32768, 32768, 32768, 32768, 32768, 0x0004u, 1, JOY_POVCENTERED);
    call_joy(winmm, 0, &ji, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(ji.dwButtons == 0x0004u && ji.dwButtonNumber == 1, "joy [tail-release]: button works again once released");

    // A mod past the watched ones (the 65th) talks to Windows itself.
    bool ok_far = false;
    ModHandle far_mod = start_mod(root / L"mods", "mod-far", "Mod 65", L"pad_mod_b.dll", kgreeneye::imports::kWatched, &ok_far);
    void* far_joy = nullptr;
    if (ok_far)
        reinterpret_cast<decltype(call_joy)>(GetProcAddress(far_mod.current(), "PadModCallJoy"))(
            winmm, 0, &ji, &far_joy, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(ok_far && far_joy == real_joy, "joy: an unwatched mod gets Windows' own joyGetPosEx");

    // 4. The map mod's question "is a pad in use?" (its first reading is the pad at rest, any axis more than 12000 away
    //    counts): a pad on the table with triggers that rest at 0 is never in use, whenever Kiln's page opens and closes.
    struct MapMod {
        bool known = false;
        DWORD rest[6]{};
        bool in_use(const JOYINFOEX& j) {
            const DWORD axes[6] = {j.dwXpos, j.dwYpos, j.dwZpos, j.dwRpos, j.dwUpos, j.dwVpos};
            if (!known) {
                std::memcpy(rest, axes, sizeof axes);
                known = true;
                return false;
            }
            for (int a = 0; a < 6; ++a)
                if (std::abs(static_cast<long>(axes[a]) - static_cast<long>(rest[a])) > 12000) return true;
            return j.dwButtons != 0 || (j.dwPOV != JOY_POVCENTERED && j.dwPOV != 0xffffu);
        }
    };
    auto ask = [&](UINT id, MapMod& m) {
        JOYINFOEX j{};
        j.dwSize = sizeof(j);
        j.dwFlags = JOY_RETURNALL;
        return call_joy(winmm, id, &j, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) == JOYERR_NOERROR && m.in_use(j);
    };
    for (const bool page_first : {false, true}) {
        const std::string when = page_first ? "joy [rest, first read under Kiln's page]" : "joy [rest, first read in play]";
        const UINT id = page_first ? 3 : 2;
        MapMod map;
        set_capture(page_first);
        set_joy(id, JOYERR_NOERROR, 32767, 32767, 32767, 32767, 0, 0, 0, 0, JOY_POVCENTERED);
        check(!ask(id, map), when + ": first reading");
        set_capture(true);
        check(!ask(id, map), when + ": opening Kiln's page is no controller input");
        set_joy(id, JOYERR_NOERROR, 65535, 0, 32767, 32767, 65535, 0, 3, 2, 9000);
        check(!ask(id, map), when + ": using the pad in Kiln's page is no input for the mod");
        set_joy(id, JOYERR_NOERROR, 32767, 32767, 32767, 32767, 0, 0, 0, 0, JOY_POVCENTERED);
        set_capture(false);
        check(!ask(id, map), when + ": the pad on the table is not in use after the page closed");
        set_joy(id, JOYERR_NOERROR, 65535, 32767, 32767, 32767, 0, 0, 0, 0, JOY_POVCENTERED);
        check(ask(id, map), when + ": a moved stick in play is");
    }
    // Another pad on the same number rests elsewhere.
    MapMod other;
    set_joy(2, JOYERR_UNPLUGGED, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    ask(2, other);
    set_joy(2, JOYERR_NOERROR, 32767, 32767, 0, 65535, 32767, 32767, 0, 0, JOY_POVCENTERED);
    check(!ask(2, other), "joy [replugged]: first reading");
    set_capture(true);
    check(!ask(2, other), "joy [replugged]: its own resting place counts");
    set_capture(false);

    remove_quiet(root);
}

// ---- Scenario: three (three mods stacked on XInputGetState + ordinal 100) ------------------------------------------
void run_three_scenario() {
    const fs::path root = exe_dir() / "tmp_three";
    remove_quiet(root);
    KilnUiApi ui{};
    KilnHooksApi hooks{};
    setup_env(root, kGreeneyeClient, false, true, true, &ui, &hooks);

    HMODULE xmod = LoadLibraryW(L"xinput1_4.dll");
    auto set_hw = reinterpret_cast<SetStateFn>(GetProcAddress(xmod, "PadTestSetState"));
    auto* xget = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, "XInputGetState"));
    auto* xget_ex = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, MAKEINTRESOURCEA(100)));

    bool ok1 = false, ok2 = false, ok3 = false;
    ModHandle modA = start_mod(root / L"mods", "mod-a", "Mod A", L"pad_mod_a.dll", 0, &ok1);
    ModHandle modB = start_mod(root / L"mods", "mod-b", "Mod B", L"pad_mod_b.dll", 1, &ok2);
    ModHandle modC = start_mod(root / L"mods", "mod-c", "Mod C", L"pad_mod_c.dll", 2, &ok3);
    check(ok1 && ok2 && ok3, "three: all three mods started");

    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget), reinterpret_cast<void*>(&hk_kiln_xinput), &g_kiln_next);
    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget_ex), reinterpret_cast<void*>(&hk_kiln_xinput_ex), &g_kiln_next_ex);

    constexpr uint16_t kDpadUp = 0x0001;
    // No capture: A filters A, B filters X, C filters DpadUp; Y reaches Kiln and game.
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 1, kBtnA | kBtnX | kDpadUp | kBtnY, 0, 0, 0, 0, 0, 0);
    PadXState st{}, rdA{}, rdB{}, rdC{};
    xget(0, &st);
    check(st.Gamepad.wButtons == kBtnY && g_kiln_seen[0].Gamepad.wButtons == kBtnY,
          "three [no-capture]: all three filters apply in order");

    // Capture: none of the 3 detours runs, Kiln sees all 4 buttons, all 3 ReadPad see 0.
    modA.reset_obs();
    modB.reset_obs();
    modC.reset_obs();
    set_capture(true);
    set_hw(0, ERROR_SUCCESS, 2, kBtnB | kBtnA | kBtnX | kDpadUp, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    modA.read(0, &rdA);
    modB.read(0, &rdB);
    modC.read(0, &rdC);
    check(modA.obs().detour_calls == 0 && modB.obs().detour_calls == 0 && modC.obs().detour_calls == 0,
          "three [captured]: none of the 3 mod detours runs");
    check(g_kiln_seen[0].Gamepad.wButtons == (kBtnB | kBtnA | kBtnX | kDpadUp) && st.Gamepad.wButtons == 0,
          "three [captured]: Kiln sees full hardware state, game sees idle");
    check(rdA.Gamepad.wButtons == 0 && rdB.Gamepad.wButtons == 0 && rdC.Gamepad.wButtons == 0,
          "three [captured]: all three mods' ReadPad see idle");

    // Capture ends with B held and Y newly pressed: none of the 3 detours or ReadPads sees B; Kiln sees B | Y; game sees Y.
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 3, kBtnB | kBtnY, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    modA.read(0, &rdA);
    modB.read(0, &rdB);
    modC.read(0, &rdC);
    check(modA.obs().b_edges == 0 && modB.obs().b_edges == 0 && modC.obs().b_edges == 0 &&
              rdA.Gamepad.wButtons == kBtnY && rdB.Gamepad.wButtons == kBtnY && rdC.Gamepad.wButtons == kBtnY,
          "three [cap-end]: none of the 3 mods sees held B in detour or ReadPad");
    check(g_kiln_seen[0].Gamepad.wButtons == (kBtnB | kBtnY) && st.Gamepad.wButtons == kBtnY,
          "three [cap-end]: Kiln sees B | Y and game sees Y");

    // The Guide button only comes through ordinal 100: a read of the plain export in between says nothing about it.
    set_hw(0, ERROR_SUCCESS, 4, 0, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    set_capture(true);
    set_hw(0, ERROR_SUCCESS, 5, kBtnGuide, 0, 0, 0, 0, 0, 0);
    xget_ex(0, &st);
    xget(0, &st);
    set_capture(false);
    xget(0, &st);
    PadXState guide{};
    check(modA.read_ex(0, &guide) == ERROR_SUCCESS && guide.Gamepad.wButtons == 0,
          "three [guide]: Guide held for Kiln stays hidden from the mods");
    set_hw(0, ERROR_SUCCESS, 6, 0, 0, 0, 0, 0, 0, 0);
    xget_ex(0, &st);
    set_hw(0, ERROR_SUCCESS, 7, kBtnGuide, 0, 0, 0, 0, 0, 0);
    check(modA.read_ex(0, &guide) == ERROR_SUCCESS && guide.Gamepad.wButtons == kBtnGuide,
          "three [guide]: pressed again it reaches them");

    remove_quiet(root);
}

// ---- Scenario: dll (real built greeneye-adapter.dll via kiln_native_init, verifying /OPT:REF /OPT:ICF) -------------
namespace dll_e2e {
fs::path g_game;
KilnUiApi g_ui{};
KilnHooksApi g_hooks{};
std::atomic<KilnOwner> g_next_owner{10};

KilnStr KILN_CALL version() { return {"1.0.0-pad", 9}; }
void KILN_CALL log(KilnOwner, int32_t, KilnStr) {}
KilnResult KILN_CALL build_info(KilnBuildInfo* out) {
    std::strcpy(out->exe_sha256, "pad");
    return KILN_OK;
}
KilnResult KILN_CALL path(int32_t kind, char* buf, size_t cap, size_t* len) {
    const char* part = kind == KILN_PATH_GAME ? "" : kind == KILN_PATH_KILN ? "kiln" : kind == KILN_PATH_LOGS ? "kiln\\logs"
                     : kind == KILN_PATH_STATE ? "kiln\\state" : nullptr;
    if (!part) return KILN_ERR_NOT_FOUND;
    const std::string p = *part ? (g_game / part).string() : g_game.string();
    *len = p.size();
    if (p.size() > cap) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(buf, p.data(), p.size());
    return KILN_OK;
}
KilnOwner KILN_CALL owner_create(KilnStr) { return g_next_owner.fetch_add(1); }
void KILN_CALL owner_revoke(KilnOwner) {}
KilnResult KILN_CALL post(KilnOwner, KilnTaskFn, void*) { return KILN_ERR_UNAVAILABLE; }
uint32_t KILN_CALL side() { return KILN_SIDE_CLIENT; }
KilnResult KILN_CALL tick(KilnOwner, uint32_t, int32_t, KilnTickFn, void*, KilnHandle* out) { return *out = 1, KILN_OK; }
KilnResult KILN_CALL engine_host(KilnStr engine, KilnEngineHostInfo* out) {
    if (std::string_view(engine.ptr, engine.len) != "greeneye") return KILN_ERR_NOT_FOUND;
    out->id = out->name = {"greeneye-adapter", 16};
    out->phase = KILN_NATIVE_PHASE_BOOT;
    return KILN_OK;
}
KilnUiTickFn g_ui_frame = nullptr;
KilnResult KILN_CALL subscribe_ui_tick(KilnOwner, KilnUiTickFn fn, void*, KilnHandle* out) {
    g_ui_frame = fn;
    return *out = 2, KILN_OK;
}
const void* KILN_CALL service(KilnStr name, uint32_t) {
    const std::string_view s(name.ptr, name.len);
    if (s == KILN_UI_SERVICE) return &g_ui;
    if (s == KILN_HOOKS_SERVICE) return &g_hooks;
    return nullptr;
}
}  // namespace dll_e2e

void run_dll_scenario(bool hot_reload) {
    const fs::path root = exe_dir() / "tmp_dll_e2e";
    remove_quiet(root);
    dll_e2e::g_game = root;
    dll_e2e::g_ui = make_fake_ui();
    dll_e2e::g_ui.subscribe_ui_tick = &dll_e2e::subscribe_ui_tick;
    dll_e2e::g_hooks = {};
    dll_e2e::g_hooks.header.size = sizeof(KilnHooksApi);
    dll_e2e::g_hooks.header.version = KILN_HOOKS_VERSION;
    dll_e2e::g_hooks.raw_detour = &fake_raw_detour;
    dll_e2e::g_hooks.revoke = &fake_revoke;
    dll_e2e::g_hooks.open_module = &fake_open_module;
    dll_e2e::g_hooks.code_state = &fake_code_state;

    // Stage mod-a and mod-b into <game>/greeneye/
    auto stage = [&](const char* id, const char* name, const wchar_t* src) {
        const fs::path d = root / "greeneye" / id;
        fs::create_directories(d);
        fs::copy_file(exe_dir() / src, d / (std::string(id) + ".dll"), fs::copy_options::overwrite_existing);
        std::ofstream(d / "mod.json") << nlohmann::json{{"id", id}, {"name", name}, {"version", "1.0"}, {"side", "client"}, {"api", 2}};
    };
    stage("mod-a", "Mod A", L"pad_mod_a.dll");
    stage("mod-b", "Mod B", L"pad_mod_b.dll");
    if (hot_reload) {
        std::ofstream(root / "greeneye" / "hotreload.enable");
        stage("quick-deposit", "Quick Deposit", L"pad_mod_drop.dll");
    }

    HMODULE xmod = LoadLibraryW(L"xinput1_4.dll");
    auto set_hw = reinterpret_cast<SetStateFn>(GetProcAddress(xmod, "PadTestSetState"));
    auto* xget = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, "XInputGetState"));
    auto* xget_ex = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xmod, MAKEINTRESOURCEA(100)));

    static KilnApi api{};
    api.size = sizeof api;
    api.version = &dll_e2e::version;
    api.log = &dll_e2e::log;
    api.build_info = &dll_e2e::build_info;
    api.path = &dll_e2e::path;
    api.owner_create = &dll_e2e::owner_create;
    api.owner_revoke = &dll_e2e::owner_revoke;
    api.post = &dll_e2e::post;
    api.side = &dll_e2e::side;
    api.subscribe_world_tick = &dll_e2e::tick;
    api.service = &dll_e2e::service;
    api.engine_host = &dll_e2e::engine_host;
    static KilnNativeContext ctx{};
    ctx.size = sizeof ctx;
    ctx.abi_version = KILN_NATIVE_ABI_VERSION;
    ctx.phase = KILN_NATIVE_PHASE_BOOT;
    ctx.side = KILN_SIDE_CLIENT;
    ctx.api = &api;
    ctx.owner = 1;
    ctx.hooks_enabled = 1;

    HMODULE adapter = LoadLibraryW((exe_dir().parent_path() / L"mod\\greeneye-adapter\\greeneye-adapter.dll").c_str());
    check(adapter != nullptr, "dll: loaded built greeneye-adapter.dll");
    auto init = adapter ? reinterpret_cast<KilnNativeInitFn>(reinterpret_cast<void*>(GetProcAddress(adapter, KILN_NATIVE_INIT_DEFAULT))) : nullptr;
    check(init && init(&ctx) == KILN_NATIVE_INIT_OK, "dll: kiln_native_init succeeded");
    if (hot_reload) {
        const fs::path dir = root / "greeneye" / "quick-deposit";
        auto text = [](const fs::path& path) {
            std::ifstream file(path);
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        const std::string log = text(root / "kiln" / "logs" / "greeneye-loader.log");
        check(log.find("UiCommandLoop=not listed; UiDispatch=not listed") != std::string::npos,
              "dll: missing Kiln names say nothing about whether Quick Deposit found the functions");
        check(log.find("hot reload: Kiln UI frame") != std::string::npos,
              "dll: hot reload reports the UI subscription without looking for a prologue");
        const auto status = dir / "hotload.status";
        std::ofstream(dir / "reload");
        const ULONGLONG until = GetTickCount64() + 5000;
        while (GetTickCount64() < until && !text(status).starts_with("pending: generation 2")) Sleep(10);
        check(text(status).starts_with("pending: generation 2"), "dll: the watcher has a new generation ready");
        const KilnUiScreen screen{};
        if (dll_e2e::g_ui_frame) dll_e2e::g_ui_frame(&screen, nullptr);
        check(text(status).starts_with("active generation 2"), "dll: one UI frame swaps generations without a world tick");
        return;
    }
    check(dll_e2e::g_ui_frame != nullptr, "dll: looks at the input once per frame of the game's UI, hot reload off");
    const KilnUiScreen screen{};
    if (dll_e2e::g_ui_frame) dll_e2e::g_ui_frame(&screen, nullptr);

    HMODULE mA = GetModuleHandleW((root / L"greeneye\\mod-a\\mod-a.dll").c_str());
    HMODULE mB = GetModuleHandleW((root / L"greeneye\\mod-b\\mod-b.dll").c_str());
    check(mA != nullptr && mB != nullptr, "dll: adapter loaded both mods");
    auto obsA = [&] { PadModObs o{}; reinterpret_cast<void (*)(PadModObs*)>(GetProcAddress(mA, "PadModGetObs"))(&o); return o; };
    auto rdA_fn = reinterpret_cast<DWORD (*)(DWORD, PadXState*)>(GetProcAddress(mA, "PadModRead"));

    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget), reinterpret_cast<void*>(&hk_kiln_xinput), &g_kiln_next);
    install_kiln_top_hook(reinterpret_cast<uint8_t*>(xget_ex), reinterpret_cast<void*>(&hk_kiln_xinput_ex), &g_kiln_next_ex);

    // No capture
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 1, kBtnA | kBtnX | kBtnY, 0, 0, 0, 0, 0, 0);
    PadXState st{}, rd{};
    xget(0, &st);
    check(st.Gamepad.wButtons == kBtnY && obsA().detour_calls == 1, "dll [no-capture]: real DLL runs mods normally");

    // Capture active
    set_capture(true);
    set_hw(0, ERROR_SUCCESS, 2, kBtnB | kBtnA, 200, 0, 4000, 0, 0, 0);
    xget(0, &st);
    rdA_fn(0, &rd);
    check(obsA().detour_calls == 1 && g_kiln_seen[0].Gamepad.wButtons == (kBtnB | kBtnA) && st.Gamepad.wButtons == 0 &&
              rd.Gamepad.wButtons == 0 && rd.Gamepad.bLeftTrigger == 0 && rd.dwPacketNumber == 2,
          "dll [captured]: real greeneye-adapter.dll skips mod detour, gives Kiln real pad and mod idle pad");

    // Capture ends with B held
    set_capture(false);
    set_hw(0, ERROR_SUCCESS, 3, kBtnB | kBtnY, 0, 0, 0, 0, 0, 0);
    xget(0, &st);
    rdA_fn(0, &rd);
    check(obsA().detour_calls == 2 && obsA().b_edges == 0 && rd.Gamepad.wButtons == kBtnY &&
              g_kiln_seen[0].Gamepad.wButtons == (kBtnB | kBtnY) && st.Gamepad.wButtons == kBtnY,
          "dll [cap-end]: real greeneye-adapter.dll hides B tail from mod while restoring it for Kiln");

    // joyGetPosEx through the real DLL's bind.cpp
    HMODULE winmm = LoadLibraryW(L"pad_winmm.dll");
    auto set_joy = reinterpret_cast<JoySetFn>(GetProcAddress(winmm, "PadJoySetState"));
    auto call_joy = reinterpret_cast<MMRESULT (*)(HMODULE, UINT, JOYINFOEX*, void**, void**, void**, void**, DWORD*, DWORD*)>(
        GetProcAddress(mA, "PadModCallJoy"));
    set_capture(true);
    set_joy(0, JOYERR_NOERROR, 65000, 100, 50000, 12000, 40000, 20000, 0x0003u, 2, 9000);
    JOYINFOEX ji{};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    MMRESULT jr = call_joy(winmm, 0, &ji, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(jr == JOYERR_NOERROR && ji.dwXpos == 65000 && ji.dwYpos == 100 && ji.dwButtons == 0 && ji.dwPOV == JOY_POVCENTERED,
          "dll [joy]: real greeneye-adapter.dll wraps GetProcAddress(\"joyGetPosEx\"): at rest, no buttons while captured");

    remove_quiet(root);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "ab";
    if (mode == "ab") run_table_scenario(false, true);
    else if (mode == "ba") run_table_scenario(true, true);
    else if (mode == "own-jump") run_table_scenario(false, false);
    else if (mode == "three") run_three_scenario();
    else if (mode == "reload") run_reload_scenario();
    else if (mode == "overflow") run_overflow_scenario();
    else if (mode == "no-ui") run_inactive_scenario(false);
    else if (mode == "server") run_inactive_scenario(true);
    else if (mode == "joy") run_joy_scenario();
    else if (mode == "dll" || mode == "dll-reload") run_dll_scenario(mode == "dll-reload");
    else {
        std::printf("FAIL unknown mode: %s\n", mode.c_str());
        return 2;
    }
    std::printf("pad_test %s: %d passed, %d failed\n", mode.c_str(), g_pass, g_fail);
    return g_fail ? 1 : 0;
}
