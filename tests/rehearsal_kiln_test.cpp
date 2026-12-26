// SPDX-License-Identifier: MIT
// Unit tests for rehearsal_kiln (run under Wine): verifies x64 instruction decoding/relocation, .pdata checks,
// kiln.hooks (raw_detour, raw_detour_ex, code_state, read_original, open_module, target cap), kiln.gate.functions
// (wrap, find_call, wrap_call, linker stub, restore on unsubscribe), kiln.gate (bind_foreign, declare_in_place),
// kiln.ui, and client pre-tick dispatch.
#include "rehearsal_kiln.h"
#include "services/kiln_chat.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace rehearsal;

static int g_passed = 0, g_failed = 0;
static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    ok ? ++g_passed : ++g_failed;
}

// Test functions placed in this exe's .text with proper .pdata SEH entries (plus a leaf and a linker E9 stub).
asm(R"(
    .intel_syntax noprefix
    .text
    .macro PUB name
    .globl \name
    .def \name
    .scl 2
    .type 32
    .endef
    .p2align 4
\name:
    .endm

    PUB rk_add
    .seh_proc rk_add
    push rbx
    .seh_pushreg rbx
    sub rsp, 0x20
    .seh_stackalloc 0x20
    .seh_endprologue
    mov rbx, rcx
    lea rax, [rbx + rdx]
    add rsp, 0x20
    pop rbx
    ret
    .seh_endproc

    PUB rk_brought
    .seh_proc rk_brought
    push rbx
    .seh_pushreg rbx
    sub rsp, 0x20
    .seh_stackalloc 0x20
    .seh_endprologue
    mov rax, rcx
    add rax, 10
    add rsp, 0x20
    pop rbx
    ret
    .seh_endproc

    PUB rk_callee
    .seh_proc rk_callee
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    lea eax, [rcx + 3]
    add rsp, 0x28
    ret
    .seh_endproc

    PUB rk_stub_callee
    jmp rk_callee
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3

    PUB rk_caller
    .seh_proc rk_caller
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    .globl rk_call_direct
rk_call_direct:
    call rk_callee
    mov ecx, eax
    .globl rk_call_stub
rk_call_stub:
    call rk_stub_callee
    add rsp, 0x28
    ret
    .seh_endproc

    PUB rk_leaf
    lea eax, [rcx + 1]
    ret

    .section .rdata,"dr"
    .p2align 4
rk_rip_float:
    .float 42.5
    .text
    PUB rk_rip_leaf
    movss xmm0, dword ptr [rip + rk_rip_float]
    ret

    PUB rk_cap1
    .seh_proc rk_cap1
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    mov eax, 1
    add rsp, 0x28
    ret
    .seh_endproc

    PUB rk_cap2
    .seh_proc rk_cap2
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    mov eax, 2
    add rsp, 0x28
    ret
    .seh_endproc

    .p2align 4
    .att_syntax
)");

extern "C" {
int64_t rk_add(int64_t a, int64_t b);
int64_t rk_brought(int64_t a);
int32_t rk_callee(int32_t x);
int32_t rk_stub_callee(int32_t x);
int32_t rk_caller(int32_t x);
int32_t rk_leaf(int32_t x);
float rk_rip_leaf();
int32_t rk_cap1();
int32_t rk_cap2();
extern uint8_t rk_call_direct[];
extern uint8_t rk_call_stub[];
}

static std::vector<std::string> g_order;
using AddFn = int64_t (*)(int64_t, int64_t);
static AddFn g_orig_a = nullptr, g_orig_b = nullptr, g_orig_hi = nullptr;
static AddFn g_orig_adp_lo = nullptr, g_orig_adp_hi = nullptr;
static int64_t hook_a(int64_t a, int64_t b) { g_order.push_back("a"); return g_orig_a(a, b) + 1; }
static int64_t hook_b(int64_t a, int64_t b) { g_order.push_back("b"); return g_orig_b(a, b) + 10; }
static int64_t hook_hi(int64_t a, int64_t b) { g_order.push_back("hi"); return g_orig_hi(a, b) + 100; }
static int64_t hook_adp_lo(int64_t a, int64_t b) { g_order.push_back("adp_lo"); return g_orig_adp_lo(a, b) + 1000; }
static int64_t hook_adp_hi(int64_t a, int64_t b) { g_order.push_back("adp_hi"); return g_orig_adp_hi(a, b) + 10000; }

using BroughtFn = int64_t (*)(int64_t);
static BroughtFn g_orig_brought = nullptr;
static int64_t hook_brought(int64_t a) { return g_orig_brought(a) + 5; }

using CalleeFn = int32_t (*)(int32_t);
static CalleeFn g_orig_call1 = nullptr, g_orig_call2 = nullptr;
static int32_t hook_call1(int32_t x) { return g_orig_call1(x) + 100; }
static int32_t hook_call2(int32_t x) { return g_orig_call2(x) + 1000; }

using RipLeafFn = float (*)();
static RipLeafFn g_orig_rip_leaf = nullptr;
static float hook_rip_leaf() { return g_orig_rip_leaf() + 1.5f; }

static int g_tick_fired = 0;
static void KILN_CALL on_pre_tick(const KilnTickInfo*, void*) { ++g_tick_fired; }

static KilnStr ks(const char* s) { return {s, std::strlen(s)}; }

int main() {
    // 1. x64 instruction decoder checks
    {
        const uint8_t push_rbx[] = {0x53};
        const uint8_t sub_rsp_28[] = {0x48, 0x83, 0xEC, 0x28};
        const uint8_t mov_rip[] = {0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44};
        const uint8_t vmovaps[] = {0xC5, 0xF8, 0x28, 0x44, 0x24, 0x20};
        const uint8_t loop_insn[] = {0xE2, 0xFE, 0x90, 0x90, 0x90, 0x90};
        check(x64_insn_len(push_rbx, sizeof push_rbx) == 1, "x64 decode: push rbx = 1");
        check(x64_insn_len(sub_rsp_28, sizeof sub_rsp_28) == 4, "x64 decode: sub rsp, 0x28 = 4");
        check(x64_insn_len(mov_rip, sizeof mov_rip) == 7, "x64 decode: mov rax, [rip+disp32] = 7");
        check(x64_insn_len(vmovaps, sizeof vmovaps) == 6, "x64 decode: VEX2 vmovaps = 6");
        const DecodedPrologue bad = analyze_prologue(loop_insn, sizeof loop_insn, 5);
        check(!bad.ok, "analyze_prologue rejects loop instruction (E2)");
    }

    // Snapshot this exe's .text and headers for StandInKiln
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    uintptr_t text_base = 0;
    size_t text_size = 0;
    for (const auto *s = IMAGE_FIRST_SECTION(nt), *end = s + nt->FileHeader.NumberOfSections; s != end; ++s) {
        if (std::memcmp(s->Name, ".text", 6) == 0) {
            text_base = reinterpret_cast<uintptr_t>(base) + s->VirtualAddress;
            text_size = s->Misc.VirtualSize;
            break;
        }
    }
    const auto img_base = reinterpret_cast<uintptr_t>(base);
    const size_t img_size = nt->OptionalHeader.SizeOfImage;
    std::vector<uint8_t> orig_text(reinterpret_cast<const uint8_t*>(text_base),
                                   reinterpret_cast<const uint8_t*>(text_base) + text_size);

    // 2. .pdata entry_of and same_function
    {
        const auto add_addr = reinterpret_cast<uintptr_t>(&rk_add);
        const auto caller_addr = reinterpret_cast<uintptr_t>(&rk_caller);
        const auto call_direct_addr = reinterpret_cast<uintptr_t>(rk_call_direct);
        const auto leaf_addr = reinterpret_cast<uintptr_t>(&rk_leaf);
        check(pdata_entry_of(img_base, img_size, orig_text.data(), text_base, text_size, add_addr) == EntryKind::Start,
              "pdata_entry_of: rk_add is Start");
        check(pdata_entry_of(img_base, img_size, orig_text.data(), text_base, text_size, add_addr + 3) == EntryKind::Inside,
              "pdata_entry_of: rk_add+3 is Inside");
        check(pdata_entry_of(img_base, img_size, orig_text.data(), text_base, text_size, leaf_addr) == EntryKind::Leaf,
              "pdata_entry_of: rk_leaf is Leaf");
        check(pdata_same_function(img_base, img_size, orig_text.data(), text_base, text_size, caller_addr, call_direct_addr),
              "pdata_same_function: call site inside rk_caller");
        check(pdata_same_function(img_base, img_size, orig_text.data(), text_base, text_size, call_direct_addr,
                                  reinterpret_cast<uintptr_t>(rk_call_stub)),
              "pdata_same_function: interior anchor and later call share primary .pdata entry");
        check(!pdata_same_function(img_base, img_size, orig_text.data(), text_base, text_size, add_addr, call_direct_addr),
              "pdata_same_function: rejects site in another function");
    }

    // 3. Configure StandInKiln with test functions & named calls
    auto rva = [&](const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p) - img_base); };
    KilnConfig cfg;
    cfg.game_dir = fs::current_path() / "rk-test-game";
    cfg.image_base = img_base;
    cfg.image_size = img_size;
    cfg.text_base = text_base;
    cfg.orig_text = orig_text;
    cfg.targets_cap = 512;
    cfg.table.sha256 = "0123456789abcdef";
    cfg.table.side = "client";
    cfg.table.verified = true;
    cfg.table.features = {{"test.ok", true}, {"test.off", false}};
    cfg.table.symbols = {
        {"test/Add", rva(reinterpret_cast<const void*>(&rk_add))},
        {"test/AddMid", rva(reinterpret_cast<const void*>(&rk_add)) + 3},
        {"test/Caller", rva(reinterpret_cast<const void*>(&rk_caller))},
        {"test/Callee", rva(reinterpret_cast<const void*>(&rk_callee))},
        {"test/CallDirect", rva(rk_call_direct)},
        {"test/CallStub", rva(rk_call_stub)},
        {"test/CallBad", rva(reinterpret_cast<const void*>(&rk_add))},
    };
    cfg.table.functions = {
        {"test.add", "test/Add", "Add", "", 1, KILN_GF_SIDE_BOTH, 0, KILN_GF_STABILITY_ADVANCED,
         KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_CALL, rva(reinterpret_cast<const void*>(&rk_add)),
         KILN_GF_STATE_RESOLVED},
        {"test.callOnly", "test/Callee", "Callee", "", 2, KILN_GF_SIDE_BOTH, 0, KILN_GF_STABILITY_ADVANCED,
         KILN_GF_MODE_CALL, rva(reinterpret_cast<const void*>(&rk_callee)), KILN_GF_STATE_RESOLVED},
        {"test.caller", "test/Caller", "Caller", "", 3, KILN_GF_SIDE_BOTH, 0, KILN_GF_STABILITY_ADVANCED,
         KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER, rva(reinterpret_cast<const void*>(&rk_caller)),
         KILN_GF_STATE_RESOLVED},
        {"test.serverOnly", "test/Add", "ServerOnly", "", 4, KILN_GF_SIDE_SERVER, 0, KILN_GF_STABILITY_ADVANCED,
         KILN_GF_MODE_BEFORE, 0, KILN_GF_STATE_UNAVAILABLE},
    };
    cfg.table.calls = {
        {"test.caller#direct", "direct", "test.caller", "test.callOnly", "test/CallDirect", "", 3, 0, 2,
         KILN_GF_SIDE_BOTH, rva(rk_call_direct)},
        {"test.caller#stub", "stub", "test.caller", "test.callOnly", "test/CallStub", "", 3, 1, 2,
         KILN_GF_SIDE_BOTH, rva(rk_call_stub)},
        {"test.caller#bad", "bad", "test.caller", "test.callOnly", "test/CallBad", "", 3, 2, 2,
         KILN_GF_SIDE_BOTH, rva(reinterpret_cast<const void*>(&rk_add))},
    };
    cfg.table.in_place_fields = {"playerState[*].attributes.stamina", "playerState[*].velocity.x"};

    StandInKiln kiln;
    kiln.init(cfg);
    const KilnApi* api = kiln.api();
    check(api != nullptr && api->service != nullptr, "StandInKiln exposes KilnApi");
    const auto* hooks = api ? static_cast<const KilnHooksApi*>(api->service(ks(KILN_HOOKS_SERVICE), 2)) : nullptr;
    const auto* gf = api ? static_cast<const KilnGateFunctionsApi*>(api->service(ks(KILN_GATE_FUNCTIONS_SERVICE), 1)) : nullptr;
    const auto* gate = api ? static_cast<const KilnGateApi*>(api->service(ks(KILN_GATE_SERVICE), 1)) : nullptr;
    const auto* ui = api ? static_cast<const KilnUiApi*>(api->service(ks(KILN_UI_SERVICE), 1)) : nullptr;
    check(hooks && gf && gate && ui, "all stand-in services returned");
    if (!hooks || !gf || !gate || !ui) return 1;

    // 4. code_state ORIGINAL & read_original
    uint32_t st = 99;
    uint64_t gen = 0;
    const auto add_addr = reinterpret_cast<uintptr_t>(&rk_add);
    check(hooks->code_state(add_addr, 16, &st, &gen) == KILN_OK && st == KILN_CODE_ORIGINAL,
          "code_state reports ORIGINAL before hooks");
    uint8_t buf[16] = {};
    check(hooks->read_original(add_addr, buf, 16) == KILN_OK &&
              std::memcmp(buf, reinterpret_cast<const void*>(add_addr), 16) == 0,
          "read_original returns file bytes");
    check(hooks->read_original(0x1000, buf, 16) == KILN_ERR_INVALID_ARGUMENT,
          "read_original rejects address outside .text");

    // 5. wrap + raw_detour chaining, priority + KILN_HOOK_NEWEST_FIRST + entry_check
    KilnOwner o1 = 0, o2 = 0;
    check(gate->bind_foreign(kiln.adapter_owner(), ks("greeneye"), ks("mod1"), &o1) == KILN_OK && o1 != 0,
          "bind_foreign creates mod1 owner");
    check(gate->bind_foreign(kiln.adapter_owner(), ks("greeneye"), ks("mod2"), &o2) == KILN_OK && o2 != o1,
          "bind_foreign creates distinct mod2 owner");

    // entry_check refuses named mid-function symbol
    KilnHandle h_bad = 0;
    void* orig_bad = nullptr;
    check(hooks->raw_detour(o1, add_addr + 3, nullptr, reinterpret_cast<void*>(&hook_a), &orig_bad, &h_bad) ==
              KILN_ERR_UNAVAILABLE,
          "raw_detour refuses non-entry target named by sigdb symbol");

    // wrap mode/side checks
    check(gf->wrap(o1, 2, nullptr, reinterpret_cast<void*>(&hook_a), &orig_bad, &h_bad) == KILN_GF_ERR_MODE_DENIED,
          "wrap refuses call-only function");
    check(gf->wrap(o1, 4, nullptr, reinterpret_cast<void*>(&hook_a), &orig_bad, &h_bad) == KILN_GF_ERR_WRONG_SIDE,
          "wrap refuses server-only function on client");

    // wrap + chain ordering: hook_a (prio 1, NEWEST_FIRST), hook_b (prio 1, NEWEST_FIRST), hook_hi (prio 2)
    KilnHookOrder ord1{};
    ord1.size = sizeof ord1;
    ord1.priority = 1;
    ord1.label = ks("greeneye:mod1 test.add");
    ord1.flags = KILN_HOOK_NEWEST_FIRST;
    KilnHandle h_a = 0, h_b = 0, h_hi = 0;
    check(gf->wrap(o1, 1, &ord1, reinterpret_cast<void*>(&hook_a), reinterpret_cast<void**>(&g_orig_a), &h_a) == KILN_OK,
          "wrap installs hook_a on test.add");
    ord1.label = ks("greeneye:mod2 test.add");
    check(gf->wrap(o2, 1, &ord1, reinterpret_cast<void*>(&hook_b), reinterpret_cast<void**>(&g_orig_b), &h_b) == KILN_OK,
          "wrap chains hook_b on test.add");
    KilnHookOrder ord2 = ord1;
    ord2.priority = 2;
    ord2.label = ks("greeneye:mod1 hi");
    check(hooks->raw_detour(o1, add_addr, &ord2, reinterpret_cast<void*>(&hook_hi), reinterpret_cast<void**>(&g_orig_hi), &h_hi) ==
              KILN_OK,
          "raw_detour chains higher-priority hook_hi on same target");

    g_order.clear();
    const int64_t sum1 = rk_add(20, 22);
    check(sum1 == 20 + 22 + 100 + 10 + 1 && g_order == std::vector<std::string>{"hi", "b", "a"},
          "chain runs in priority DESC + NEWEST_FIRST order and computes correct sum");
    check(hooks->code_state(add_addr, 16, &st, &gen) == KILN_OK && st == KILN_CODE_MANAGED,
          "code_state reports MANAGED after wrap/raw_detour");

    // Unsubscribe hook_b and re-check
    check(gf->unsubscribe(h_b) == KILN_OK, "unsubscribe removes hook_b");
    g_order.clear();
    check(rk_add(20, 22) == 20 + 22 + 100 + 1 && g_order == std::vector<std::string>{"hi", "a"},
          "chain skips unsubscribed hook_b");

    // Two adapter-owned wrappers on the same function with distinct priorities (e.g. lane/lines on ui.dispatchCommand)
    KilnHookOrder ord_adp_lo{}, ord_adp_hi{};
    ord_adp_lo.size = sizeof ord_adp_lo;
    ord_adp_lo.priority = -10;
    ord_adp_lo.label = ks("greeneye-adapter:inner");
    ord_adp_hi.size = sizeof ord_adp_hi;
    ord_adp_hi.priority = 10;
    ord_adp_hi.label = ks("greeneye-adapter:outer");
    KilnHandle h_adp_lo = 0, h_adp_hi = 0;
    check(gf->wrap(kiln.adapter_owner(), 1, &ord_adp_lo, reinterpret_cast<void*>(&hook_adp_lo),
                   reinterpret_cast<void**>(&g_orig_adp_lo), &h_adp_lo) == KILN_OK &&
              gf->wrap(kiln.adapter_owner(), 1, &ord_adp_hi, reinterpret_cast<void*>(&hook_adp_hi),
                       reinterpret_cast<void**>(&g_orig_adp_hi), &h_adp_hi) == KILN_OK,
          "wrap supports multiple adapter-owned wrappers with distinct priorities on one function");
    g_order.clear();
    check(rk_add(20, 22) == 20 + 22 + 10000 + 100 + 1 + 1000 &&
              g_order == std::vector<std::string>{"adp_hi", "hi", "a", "adp_lo"},
          "adapter wrappers bracket mod links according to priority");
    const auto adp_places = kiln.adapter_places();
    check(adp_places.size() == 1 && adp_places[0].function == "test.add" && adp_places[0].kind == "wrap" &&
              adp_places[0].links == 2,
          "adapter_places reports function, kind, and link count for adapter-owned wrappers");
    check(gf->unsubscribe(h_adp_lo) == KILN_OK && gf->unsubscribe(h_adp_hi) == KILN_OK,
          "unsubscribe removes both adapter wrappers");

    // 6. raw_detour_ex: rejects bad boundary, accepts exact boundary, restores on last revoke
    const auto br_addr = reinterpret_cast<uintptr_t>(&rk_brought);
    const uint8_t br_prologue[] = {0x53, 0x48, 0x83, 0xEC, 0x20};  // push rbx; sub rsp, 0x20 (5 bytes)
    KilnHandle h_br = 0;
    // replaced_len=6 cuts inside `mov rax, rcx` (48 89 C8 = 3 bytes) -> must refuse with KILN_HOOKS_ERR_PROLOGUE
    check(hooks->raw_detour_ex(o1, br_addr, nullptr, reinterpret_cast<void*>(&hook_brought),
                               reinterpret_cast<void**>(&g_orig_brought), br_prologue, sizeof br_prologue, 6, &h_br) ==
              KILN_HOOKS_ERR_PROLOGUE,
          "raw_detour_ex refuses non-instruction-boundary replaced_len");
    char ref_buf[128] = {};
    size_t ref_len = 0;
    check(hooks->last_refusal(ref_buf, sizeof ref_buf, &ref_len) == KILN_OK && ref_len > 0,
          "last_refusal explains raw_detour_ex refusal");
    check(hooks->raw_detour_ex(o1, br_addr, nullptr, reinterpret_cast<void*>(&hook_brought),
                               reinterpret_cast<void**>(&g_orig_brought), br_prologue, sizeof br_prologue, 5, &h_br) ==
              KILN_OK,
          "raw_detour_ex accepts exact 5-byte boundary");
    check(rk_brought(7) == 7 + 10 + 5, "raw_detour_ex runs detour + brought prologue + tail");
    check(hooks->code_state(br_addr, 5, &st, &gen) == KILN_OK && st == KILN_CODE_MANAGED,
          "code_state reports MANAGED for raw_detour_ex");
    check(hooks->revoke(h_br) == KILN_OK, "revoke removes last raw_detour_ex link");
    check(hooks->code_state(br_addr, 5, &st, &gen) == KILN_OK && st == KILN_CODE_ORIGINAL,
          "revoking last raw_detour_ex link restores original bytes");
    check(rk_brought(7) == 7 + 10, "rk_brought runs original after raw_detour_ex restore");

    // 7. find_call & wrap_call (direct call + linker E9 stub + bad site + restore on unsubscribe)
    KilnGameCallPointInfo ci{};
    ci.size = sizeof ci;
    check(gf->find_call(ks("test.caller#direct"), &ci) == KILN_OK && ci.available == 1,
          "find_call reports direct call available");
    ci = {};
    ci.size = sizeof ci;
    check(gf->find_call(ks("test.caller#stub"), &ci) == KILN_OK && ci.available == 1,
          "find_call follows linker E9 stub and reports available");
    ci = {};
    ci.size = sizeof ci;
    check(gf->find_call(ks("test.caller#bad"), &ci) == KILN_OK && ci.available == 0 && ci.reason[0] != 0,
          "find_call refuses call site outside caller / not E8");

    KilnHandle h_c1 = 0, h_c2 = 0;
    check(gf->wrap_call(o1, ks("test.caller#direct"), nullptr, reinterpret_cast<void*>(&hook_call1),
                        reinterpret_cast<void**>(&g_orig_call1), &h_c1) == KILN_OK,
          "wrap_call wraps direct call");
    check(gf->wrap_call(o2, ks("test.caller#stub"), nullptr, reinterpret_cast<void*>(&hook_call2),
                        reinterpret_cast<void**>(&g_orig_call2), &h_c2) == KILN_OK,
          "wrap_call wraps linker-stub call");
    check(hooks->code_state(reinterpret_cast<uintptr_t>(rk_call_direct), 5, &st, &gen) == KILN_OK && st == KILN_CODE_MANAGED,
          "code_state reports MANAGED on wrapped call site");
    check(rk_caller(1) == ((1 + 3 + 100) + 3 + 1000), "wrap_call intercepts both direct and stub calls");
    check(gf->unsubscribe(h_c1) == KILN_OK && gf->unsubscribe(h_c2) == KILN_OK,
          "unsubscribe removes both call wrappers");
    check(hooks->code_state(reinterpret_cast<uintptr_t>(rk_call_direct), 5, &st, &gen) == KILN_OK && st == KILN_CODE_ORIGINAL,
          "unsubscribing last call wrapper restores original 5 bytes");
    check(rk_caller(1) == ((1 + 3) + 3), "rk_caller returns original result after call restore");

    // 7b. RIP-relative leaf function (like render.hideThreshold) relocates cleanly within 1 GiB
    KilnHandle h_rip = 0;
    check(hooks->raw_detour(o1, reinterpret_cast<uintptr_t>(&rk_rip_leaf), nullptr,
                            reinterpret_cast<void*>(&hook_rip_leaf), reinterpret_cast<void**>(&g_orig_rip_leaf),
                            &h_rip) == KILN_OK,
          "raw_detour relocates RIP-relative movss leaf function");
    check(rk_rip_leaf() == 44.0f, "RIP-relative movss leaf trampoline returns relocated float + detour delta");

    // 8. open_module
    KilnHooksModule hm{};
    hm.size = sizeof hm;
    check(hooks->open_module(o1, ks("kernel32.dll"), &hm) == KILN_OK && hm.base != 0 && hm.code_sections >= 1,
          "open_module opens kernel32.dll");
    hm = {};
    hm.size = sizeof hm;
    check(hooks->open_module(o1, ks("kiln-core.dll"), &hm) == KILN_ERR_UNAVAILABLE,
          "open_module refuses kiln-*.dll");

    const auto* chat = static_cast<const KilnChatApi*>(api->service(ks(KILN_CHAT_SERVICE), KILN_CHAT_VERSION));
    KilnChatHiddenStatus status{};
    status.size = sizeof status;
    check(chat && chat->hidden_status && chat->hidden_send && chat->hidden_status(&status) == KILN_OK &&
              status.client != KILN_CHAT_HIDDEN_WORKS && chat->hidden_send(o1, ks("a"), ks("b")) == KILN_ERR_UNAVAILABLE,
          "hidden chat exists at boot, without a world or a way to send");
    uintptr_t target = 0;
    check(gf->prepare_call && gf->prepare_call(o1, 1, 0, 0, &target) == KILN_OK && target == add_addr,
          "prepare_call returns the game's address without running it");
    check(gf->prepare_call && gf->prepare_call(o1, 3, 0, 0, &target) == KILN_GF_ERR_MODE_DENIED,
          "prepare_call rejects functions without call mode");

    // 9. declare_in_place & kiln.ui & tick callback
    check(gate->declare_in_place(o1, ks("playerState[*].attributes.stamina")) == KILN_OK,
          "declare_in_place accepts known instance field");
    check(gate->declare_in_place(o1, ks("playerState[*].velocity.z")) == KILN_ERR_NOT_FOUND,
          "declare_in_place refuses unknown field");
    check(gate->declare_in_place(o1, ks("playerState[].attributes.stamina")) != KILN_OK,
          "declare_in_place refuses a malformed key on a known field");
    KilnUiStatus uis{};
    uis.size = sizeof uis;
    check(ui->status(&uis) == KILN_OK && uis.capturing == 0 && !ui->mod_keys_blocked(),
          "kiln.ui reports non-capturing and keys unblocked");

    KilnHandle h_tick = 0;
    check(api->subscribe_world_tick(kiln.adapter_owner(), KILN_WORLD_CLIENT, KILN_TICK_PRE, &on_pre_tick, nullptr, &h_tick) ==
              KILN_OK,
          "subscribe_world_tick registers client pre-tick");
    kiln.fire_client_pre_tick();
    check(g_tick_fired == 1, "fire_client_pre_tick invokes callback");

    // 10. targets_cap enforcement
    KilnConfig small = cfg;
    small.targets_cap = 1;
    StandInKiln capped;
    capped.init(small);
    const auto* ch = static_cast<const KilnHooksApi*>(capped.api()->service(ks(KILN_HOOKS_SERVICE), 2));
    KilnHandle hc1 = 0, hc2 = 0;
    void *oc1 = nullptr, *oc2 = nullptr;
    check(ch->raw_detour(capped.adapter_owner(), reinterpret_cast<uintptr_t>(&rk_cap1), nullptr,
                         reinterpret_cast<void*>(&hook_a), &oc1, &hc1) == KILN_OK,
          "targets_cap=1 accepts first target");
    check(ch->raw_detour(capped.adapter_owner(), reinterpret_cast<uintptr_t>(&rk_cap2), nullptr,
                         reinterpret_cast<void*>(&hook_b), &oc2, &hc2) == KILN_ERR_UNAVAILABLE,
          "targets_cap=1 refuses second distinct target");
    KilnHooksStats stats{};
    stats.size = sizeof stats;
    check(ch->stats(&stats) == KILN_OK && stats.targets == 1 && stats.targets_cap == 1,
          "stats reports targets and targets_cap");

    std::printf("rehearsal_kiln_test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
