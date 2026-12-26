// SPDX-License-Identifier: MIT
// Where Greeneye's hooks and redirected calls go: hot.cpp (the production hook owner) over a fake Kiln, on stand-in game
// functions and DLLs, under Wine, no game. The fake kiln.hooks is a small chain that really patches the functions; the fake
// function service has wrap, as a later Kiln does. From kiln-greeneye's tests/chain_test.cpp.
//   tools/run exec <worktree> --need wine --need xwin --need clang -- bash tests/hooks.sh
#include "../src/host/hot.cpp"

#include "hooks_game.h"
#include "kiln/names.h"
#include "kiln/same_code.h"

using kgreeneye::record::Route;
namespace place = kgreeneye::place;
namespace names = kgreeneye::names;
namespace record = kgreeneye::record;

// ---------------------------------------------------------------------------------------------------------------------
// The game: functions with unwind data, a call site for each, and a stub that only jumps on. game K gives
// ((7a + b + K) ^ 0x5A5A) + K; their first 16 bytes move without fixing up.
namespace {
std::atomic<int> g_real[64];
}
extern "C" uint64_t game_body(uint64_t a, uint64_t b, uint64_t k) {
    ++g_real[k];
    return ((a * 7 + b + k) ^ 0x5A5Aull) + k;
}
asm(R"(
    .intel_syntax noprefix
    .text
    .macro GAME k
    .globl game\k
    .def game\k
    .scl 2
    .type 32
    .endef
    .p2align 4
game\k:
    .seh_proc game\k
    push rbx
    .seh_pushreg rbx
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    sub rsp, 0x80
    .seh_stackalloc 0x80
    .seh_endprologue
    mov rbx, rcx
    mov rsi, rdx
    mov r8d, \k
    call game_body
    add rsp, 0x80
    pop rdi
    pop rsi
    pop rbx
    ret
    .seh_endproc
    .endm
    GAME 1
    GAME 2
    GAME 3
    GAME 4
    GAME 5
    GAME 6
    GAME 7
    GAME 8
    GAME 9
    GAME 10
    GAME 11
    GAME 12
    GAME 13
    GAME 14
    GAME 15
    GAME 16
    GAME 17
    GAME 18
    GAME 19
    GAME 20
    GAME 21
    GAME 22
    GAME 23
    GAME 24
    GAME 25
    GAME 26
    GAME 27
    GAME 28
    GAME 29
    GAME 31
    GAME 32
    GAME 38
    GAME 39
    GAME 46
    GAME 47
    GAME 48
    GAME 49
    GAME 50
    GAME 51
    GAME 52
    GAME 53
    GAME 54
    GAME 55
    GAME 56
    GAME 57
    .p2align 4
    .globl game_leaf
    .def game_leaf
    .scl 2
    .type 32
    .endef
game_leaf:
    mov rax, rcx
    add rax, rcx
    add rax, rcx
    add rax, rdx
    add rax, 2
    ret
    .p2align 4
    .globl game_stub
    .def game_stub
    .scl 2
    .type 32
    .endef
game_stub:
    .byte 0xE9
    .long game20 - . - 4
    .p2align 4, 0xCC
    .globl game_ui_loop
    .def game_ui_loop
    .scl 2
    .type 32
    .endef
    .p2align 4
game_ui_loop:
    .seh_proc game_ui_loop
    .byte 0x40
    push rbx
    .seh_pushreg rbx
    push rbp
    .seh_pushreg rbp
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    push r12
    .seh_pushreg r12
    push r13
    .seh_pushreg r13
    push r14
    .seh_pushreg r14
    push r15
    .seh_pushreg r15
    sub rsp, 0x98
    .seh_stackalloc 0x98
    .seh_endprologue
    lea rax, [rcx + 0x34F10]
    add rsp, 0x98
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
    .seh_endproc
    .att_syntax
)");
#define DECL(K) extern "C" uint64_t game##K(uint64_t, uint64_t);
DECL(1) DECL(2) DECL(3) DECL(4) DECL(5) DECL(6) DECL(7) DECL(8) DECL(9) DECL(10) DECL(11) DECL(12) DECL(13) DECL(14)
DECL(15) DECL(16) DECL(17) DECL(18) DECL(19) DECL(20) DECL(21) DECL(22) DECL(23) DECL(24) DECL(25) DECL(26)
DECL(27) DECL(28) DECL(29) DECL(31) DECL(32) DECL(38) DECL(39)
DECL(46) DECL(47) DECL(48) DECL(49) DECL(50) DECL(51) DECL(52) DECL(53) DECL(54) DECL(55) DECL(56) DECL(57)
extern "C" uint64_t game_leaf(uint64_t, uint64_t);  // no unwind data
extern "C" void game_stub();
extern "C" void game_ui_loop(void*);
// Call sites. Nothing else may name a game function by address: the tests take each one from its call (callee()).
#define SITE(N, K) \
    __declspec(noinline) uint64_t site##N(uint64_t a, uint64_t b) { return game##K(a, b) + 1; }
SITE(1, 1) SITE(2, 2) SITE(3, 3) SITE(4, 4) SITE(5, 5) SITE(6, 6) SITE(7, 7) SITE(8, 8) SITE(9, 9) SITE(10, 10)
SITE(11, 11) SITE(12, 12) SITE(13, 13) SITE(14, 14) SITE(15, 15) SITE(16, 16) SITE(17, 17) SITE(18, 18) SITE(19, 19)
SITE(20, 20) SITE(21, 21) SITE(22, 22) SITE(23, 23) SITE(24, 24) SITE(25, 25) SITE(26, 26) SITE(27, 27) SITE(28, 28) SITE(29, 29)
SITE(30, 10)  // a second caller of game10
SITE(31, 31)
// More calls of one function, each its own code (equal functions could be folded into one).
#define CALLER(N) \
    __declspec(noinline) uint64_t site##N(uint64_t a, uint64_t b) { \
        static volatile uint64_t one = 1; \
        return game32(a, b) + one; \
    }
SITE(32, 32) CALLER(33) CALLER(34) CALLER(35) CALLER(36) CALLER(37) SITE(38, 38) SITE(39, 39) CALLER(40) CALLER(41) CALLER(42)
CALLER(43) CALLER(44) CALLER(45) CALLER(58) CALLER(59) CALLER(60) CALLER(61)
SITE(46, 46) SITE(47, 47) SITE(48, 48) SITE(49, 49) SITE(50, 50) SITE(51, 51) SITE(52, 52) SITE(53, 53) SITE(54, 54)
SITE(55, 55) SITE(56, 56) SITE(57, 57)
__declspec(noinline) uint64_t site_stub(uint64_t a, uint64_t b) {
    return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t)>(&game_stub)(a, b) + 1;
}
namespace {
uint64_t (*volatile g_pointer)(uint64_t, uint64_t) = &game11;  // game11's address is also kept as a pointer

using Fn = uint64_t (*)(uint64_t, uint64_t);
const Fn g_sites[] = {nullptr, &site1, &site2, &site3, &site4, &site5, &site6, &site7, &site8, &site9, &site10, &site11,
                      &site12, &site13, &site14, &site15, &site16, &site17, &site18, &site19, &site20, &site21, &site22,
                      &site23, &site24, &site25, &site26, &site27, &site28, &site29, &site30, &site31, &site32, &site33,
                      &site34, &site35, &site36, &site37, &site38, &site39, &site40, &site41, &site42, &site43, &site44,
                      &site45, &site46, &site47, &site48, &site49, &site50, &site51, &site52, &site53, &site54,
                      &site55, &site56, &site57, &site58, &site59, &site60, &site61};
uint64_t want(int k, uint64_t a = 2, uint64_t b = 3) { return ((a * 7 + b + k) ^ 0x5A5Aull) + k; }

// The call in site function `site` and where it goes, read from the code at run time.
uint8_t* call_in(Fn site) {
    auto* p = reinterpret_cast<uint8_t*>(site);
    for (size_t i = 0, n; i < 64 && (n = kgreeneye::instruction_length(p + i, 16)) != 0; i += n)
        if (p[i] == 0xE8) return p + i;
    return nullptr;
}
uint8_t* site_call(int n) { return call_in(g_sites[n]); }
uint8_t* callee(int n) {
    uint8_t* at = site_call(n);
    int32_t d;
    std::memcpy(&d, at + 1, 4);
    return at + 5 + d;
}

int g_fail = 0, g_pass = 0;
void check(bool ok, const std::string& what, const std::string& detail = "") {
    std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    std::fflush(stdout);
    ok ? ++g_pass : ++g_fail;
}

// ---------------------------------------------------------------------------------------------------------------------
// The fake kiln.hooks: a target jumps to the first link, each link's continuation to the next, the last to the copied
// prologue. Higher priority first, among equals the newest first.
struct Link {
    KilnHandle handle;
    int priority;
    std::string label;
    void* fn;
    uint8_t* cont;
};
struct Chain {
    uint8_t* entry;
    uint8_t* trampoline;
    std::vector<Link> links;
};
std::map<uintptr_t, Chain>& chains() {
    static auto& c = *new std::map<uintptr_t, Chain>;
    return c;
}
KilnHandle g_next = 1;
uint32_t g_pad_targets = 0;
constexpr KilnOwner kDeadOwner = 77, kNoWrapOwner = 99;
void* g_refused_entry = nullptr;  // the entry of the last hook refused for a revoked owner

uint8_t* jump_cell(void* to) {
    auto* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    const uint8_t head[] = {0xFF, 0x25, 10, 0, 0, 0};
    std::memcpy(t, head, 6);
    std::memcpy(t + 16, &to, 8);
    return t;
}
void point(uint8_t* cell, void* to) { InterlockedExchangePointer(reinterpret_cast<void* volatile*>(cell + 16), to); }
void relink(Chain& c) {
    for (size_t i = 0; i < c.links.size(); ++i)
        point(c.links[i].cont, i + 1 < c.links.size() ? c.links[i + 1].fn : static_cast<void*>(c.trampoline));
    point(c.entry, c.links.empty() ? static_cast<void*>(c.trampoline) : c.links[0].fn);
}
// `brought` (raw_detour_ex) is run in place of the first `replaced` bytes, when this hook is the first on the target.
KilnResult install(uintptr_t target, int priority, const std::string& label, void* fn, void** original, KilnHandle* out,
                   const uint8_t* brought = nullptr, size_t brought_len = 0, size_t replaced = 0) {
    auto it = chains().find(target);
    if (it == chains().end()) {
        auto* p = reinterpret_cast<uint8_t*>(target);
        size_t len = replaced;
        while (!brought && len < 14) {
            const size_t n = kgreeneye::instruction_length(p + len, 16);
            if (!n || p[len] == 0xE8 || p[len] == 0xE9 || (p[len] & 0xF0) == 0x70) return KILN_ERR_UNAVAILABLE;  // entry check
            len += n;
        }
        if (len < 14) return KILN_ERR_UNAVAILABLE;
        const size_t copied = brought ? brought_len : len;
        auto* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        std::memcpy(t, brought ? brought : p, copied);
        const uint8_t back[] = {0xFF, 0x25, 0, 0, 0, 0};
        std::memcpy(t + copied, back, 6);
        const uintptr_t to = target + len;
        std::memcpy(t + copied + 6, &to, 8);
        Chain c{jump_cell(t), t, {}};
        std::vector<uint8_t> jmp(len, 0x90);
        std::memcpy(jmp.data(), back, 6);
        std::memcpy(jmp.data() + 6, &c.entry, 8);
        DWORD old;
        VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &old);
        std::memcpy(p, jmp.data(), len);
        VirtualProtect(p, len, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, len);
        it = chains().emplace(target, std::move(c)).first;
    }
    Chain& c = it->second;
    Link link{g_next++, priority, label, fn, jump_cell(c.trampoline)};
    *original = link.cont;
    *out = link.handle;
    auto at = c.links.begin();
    while (at != c.links.end() && at->priority > priority) ++at;
    c.links.insert(at, link);
    relink(c);
    return KILN_OK;
}
KilnResult drop(KilnHandle h) {
    for (auto& [target, c] : chains())
        for (auto it = c.links.begin(); it != c.links.end(); ++it)
            if (it->handle == h) return c.links.erase(it), relink(c), KILN_OK;
    return KILN_ERR_NOT_FOUND;
}
std::string labels(const void* target) {
    std::string s;
    if (auto it = chains().find(reinterpret_cast<uintptr_t>(target)); it != chains().end())
        for (const Link& l : it->second.links) s += (s.empty() ? "" : ",") + l.label;
    return s;
}

std::vector<uintptr_t>& opened() {
    static auto& v = *new std::vector<uintptr_t>;
    return v;
}
bool hookable_address(uintptr_t target) {
    uintptr_t base;
    size_t size;
    hot::ImageSpan(base, size);
    if (target >= base && target < base + size) return true;
    MEMORY_BASIC_INFORMATION mbi{};
    for (const uintptr_t m : opened())
        if (VirtualQuery(reinterpret_cast<void*>(target), &mbi, sizeof mbi) &&
            reinterpret_cast<uintptr_t>(mbi.AllocationBase) == m)
            return true;
    return false;
}
KilnResult KILN_CALL t_raw_detour(KilnOwner owner, uintptr_t target, const KilnHookOrder* order, void* fn, void** original,
                                  KilnHandle* out) {
    if (owner == kDeadOwner) return g_refused_entry = fn, KILN_ERR_REVOKED;
    if (!fn || !hookable_address(target)) return KILN_ERR_INVALID_ARGUMENT;
    return install(target, order->priority, std::string(order->label.ptr, order->label.len), fn, original, out);
}
int g_ex_calls = 0, g_ex_busy = 0;   // the tries; how many of the next ones find a thread in the bytes
const char* g_ex_refuse = nullptr;  // why the bytes are refused
std::string g_refusal;
KilnResult KILN_CALL t_raw_detour_ex(KilnOwner owner, uintptr_t target, const KilnHookOrder* order, void* fn, void** original,
                                     const void* prologue, size_t prologue_len, size_t replaced, KilnHandle* out) {
    ++g_ex_calls;
    g_refusal.clear();
    if (owner == kDeadOwner) return g_refused_entry = fn, KILN_ERR_REVOKED;
    if (g_ex_busy > 0) {
        --g_ex_busy;
        g_refusal = "a thread stands in the replaced bytes";
        return static_cast<KilnResult>(KILN_HOOKS_ERR_UNCHECKED);
    }
    if (g_ex_refuse) return g_refusal = g_ex_refuse, static_cast<KilnResult>(KILN_HOOKS_ERR_PROLOGUE);
    if (!fn || !hookable_address(target) || !prologue || !prologue_len || prologue_len > KILN_HOOKS_PROLOGUE_MAX ||
        replaced < 5 || replaced > KILN_HOOKS_PROLOGUE_REPLACED_MAX)
        return KILN_ERR_INVALID_ARGUMENT;
    return install(target, order->priority, std::string(order->label.ptr, order->label.len), fn, original, out,
                   static_cast<const uint8_t*>(prologue), prologue_len, replaced);
}
KilnResult KILN_CALL t_last_refusal(char* buf, size_t cap, size_t* len) {
    if (len) *len = g_refusal.size();
    if (!buf || cap <= g_refusal.size()) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(buf, g_refusal.c_str(), g_refusal.size() + 1);
    return KILN_OK;
}
KilnResult KILN_CALL t_revoke(KilnHandle h) { return drop(h); }
KilnResult KILN_CALL t_stats(KilnHooksStats* out) {
    out->targets = static_cast<uint32_t>(chains().size()) + g_pad_targets;
    out->targets_cap = 512;
    return KILN_OK;
}
bool wrapped_call(uintptr_t site);  // below
KilnResult KILN_CALL t_code_state(uintptr_t address, size_t, uint32_t* state, uint64_t* generation) {
    *state = chains().count(address) || wrapped_call(address) ? KILN_CODE_MANAGED : KILN_CODE_ORIGINAL;
    *generation = 0;
    return KILN_OK;
}
KilnResult KILN_CALL t_open_module(KilnOwner, KilnStr name, KilnHooksModule* out) {
    const std::string n(name.ptr, name.len);
    HMODULE h = GetModuleHandleA(n.c_str());
    if (!h) return KILN_ERR_NOT_FOUND;
    if (n.ends_with("hooks_test_dll2.dll")) return KILN_ERR_UNAVAILABLE;  // one Kiln keeps closed
    opened().push_back(reinterpret_cast<uintptr_t>(h));
    out->base = reinterpret_cast<uintptr_t>(h);
    return KILN_OK;
}

// ---- the fake function service ----------------------------------------------------------------
struct Listed {
    std::string id;
    uintptr_t address;
    uint32_t modes;
};
std::vector<Listed>& listed() {
    static auto& v = *new std::vector<Listed>;
    return v;
}
constexpr uint32_t kHookable = KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_OVERRIDE;
uint32_t KILN_CALL gf_count() { return static_cast<uint32_t>(listed().size()); }
KilnResult KILN_CALL gf_at(uint32_t i, KilnGameFuncInfo* out) {
    std::snprintf(out->id, sizeof out->id, "%s", listed()[i].id.c_str());
    out->stable_id = i + 1;
    out->modes = listed()[i].modes;
    out->state = KILN_GF_STATE_RESOLVED;
    out->address = listed()[i].address;
    return KILN_OK;
}
// ---- the fake named calls ---------------------------------------------------------------------
// A wrapped call leads to a cell near it, that to the first wrapper, each wrapper's continuation to the next and the last
// one's to the callee; the last one removed puts the call back.
struct Named {
    std::string name, callee;  // "<function>#<call>" and the callee's id
    uint8_t* site;
    uint8_t original[5];
    std::string reason;           // not empty: find_call says it is not available
    KilnResult refuse = KILN_OK;  // what wrap_call says although find_call said yes
};
std::vector<Named>& named() {
    static auto& v = *new std::vector<Named>;
    return v;
}
struct CallChain {
    uint8_t* entry;
    void* callee;
    std::vector<Link> links;
};
std::map<uint8_t*, CallChain>& call_chains() {
    static auto& c = *new std::map<uint8_t*, CallChain>;
    return c;
}
bool wrapped_call(uintptr_t site) { return call_chains().count(reinterpret_cast<uint8_t*>(site)); }
void write_call(uint8_t* site, const uint8_t* bytes) {
    DWORD old;
    VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(site, bytes, 5);
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
}
void relink_call(CallChain& c) {
    for (size_t i = 0; i < c.links.size(); ++i)
        point(c.links[i].cont, i + 1 < c.links.size() ? c.links[i + 1].fn : c.callee);
    point(c.entry, c.links.empty() ? c.callee : c.links[0].fn);
}
Named* find_named(KilnStr name) {
    for (Named& n : named())
        if (n.name == std::string(name.ptr, name.len)) return &n;
    return nullptr;
}
KilnResult KILN_CALL t_symbol(KilnStr name, uintptr_t* out) {
    Named* n = find_named(KilnStr{name.ptr + 4, name.len - 4});  // "sym/<name>"
    if (!n) return KILN_ERR_NOT_FOUND;
    *out = reinterpret_cast<uintptr_t>(n->site);
    return KILN_OK;
}
// Kiln takes a call whose bytes are the game's own, or its own.
bool call_free(const Named& n) { return call_chains().count(n.site) || !std::memcmp(n.site, n.original, 5); }
KilnResult KILN_CALL gf_find_call(KilnStr name, KilnGameCallPointInfo* out) {
    const Named* n = find_named(name);
    if (!n) return KILN_ERR_NOT_FOUND;
    const std::string reason = !n->reason.empty() ? n->reason : call_free(*n) ? "" : "another mod changed the call";
    out->available = reason.empty();
    std::snprintf(out->callee, sizeof out->callee, "%s", n->callee.c_str());
    std::snprintf(out->reason, sizeof out->reason, "%s", reason.c_str());
    return KILN_OK;
}
KilnResult KILN_CALL gf_wrap_call(KilnOwner owner, KilnStr name, const KilnHookOrder* order, void* fn, void** original,
                                  KilnHandle* out) {
    Named* n = find_named(name);
    if (!n) return KILN_ERR_NOT_FOUND;
    if (owner == kDeadOwner) return KILN_ERR_REVOKED;
    if (owner == kNoWrapOwner || n->refuse != KILN_OK) return n->refuse != KILN_OK ? n->refuse : KILN_ERR_UNAVAILABLE;
    if (!call_free(*n)) return KILN_ERR_UNAVAILABLE;
    auto it = call_chains().find(n->site);
    if (it == call_chains().end()) {
        int32_t rel;
        std::memcpy(&rel, n->original + 1, 4);
        CallChain c{jumppatch::AllocNear(n->site, 32), n->site + 5 + rel, {}};
        const uint8_t head[] = {0xFF, 0x25, 10, 0, 0, 0};
        std::memcpy(c.entry, head, 6);
        std::memcpy(c.entry + 16, &c.callee, 8);
        uint8_t call[5] = {0xE8};
        const int32_t to = static_cast<int32_t>(c.entry - (n->site + 5));
        std::memcpy(call + 1, &to, 4);
        write_call(n->site, call);
        it = call_chains().emplace(n->site, std::move(c)).first;
    }
    CallChain& c = it->second;
    Link link{g_next++, order->priority, std::string(order->label.ptr, order->label.len), fn, jump_cell(c.callee)};
    *original = link.cont;
    *out = link.handle;
    auto at = c.links.begin();
    while (at != c.links.end() && at->priority > order->priority) ++at;
    c.links.insert(at, link);
    relink_call(c);
    return KILN_OK;
}
KilnResult drop_call(KilnHandle h) {
    for (auto it = call_chains().begin(); it != call_chains().end(); ++it) {
        CallChain& c = it->second;
        for (auto link = c.links.begin(); link != c.links.end(); ++link) {
            if (link->handle != h) continue;
            c.links.erase(link);
            relink_call(c);
            if (c.links.empty()) {
                for (const Named& n : named())
                    if (n.site == it->first) write_call(n.site, n.original);
                call_chains().erase(it);
            }
            return KILN_OK;
        }
    }
    return KILN_ERR_NOT_FOUND;
}
std::string call_labels(uint8_t* site) {
    std::string s;
    if (auto it = call_chains().find(site); it != call_chains().end())
        for (const Link& l : it->second.links) s += (s.empty() ? "" : ",") + l.label;
    return s;
}

KilnResult KILN_CALL gf_unsubscribe(KilnHandle h) { return drop(h) == KILN_OK ? KILN_OK : drop_call(h); }
KilnResult KILN_CALL gf_wrap(KilnOwner owner, uint32_t stable_id, const KilnHookOrder* order, void* fn, void** original,
                             KilnHandle* out) {
    const Listed& f = listed()[stable_id - 1];
    if (owner == kDeadOwner) return KILN_ERR_REVOKED;
    if (owner == kNoWrapOwner || f.id == "chat.chatLogAdd") return static_cast<KilnResult>(KILN_GF_ERR_MODE_DENIED);
    return install(f.address, order->priority, "wrap:" + std::string(order->label.ptr, order->label.len), fn, original, out);
}
KilnGateFunctionsApi g_gf{};
KilnHooksApi g_hooks{};
place::Placer g_placer;

// ---- main.cpp's wiring -----------------------------------------------------------------------
std::map<std::string, KilnOwner> g_owners;
KilnResult chain_place(const std::string& id, const place::Spot& spot, void* fn, void** original, place::Chained* out) {
    const auto it = g_owners.find(id);
    return g_placer.place(it == g_owners.end() ? 3 : it->second, id, spot, fn, original, out);
}
void chain_remove(const place::Chained& c) { g_placer.remove(c); }
bool chain_kilns(uintptr_t at, size_t n) { return g_placer.kilns(at, n); }

struct Note {
    std::string mod;
    uintptr_t at;
    std::string source;
};
std::vector<Note>& notes() {
    static auto& v = *new std::vector<Note>;
    return v;
}
void note(const std::string& mod, uintptr_t at, const uint8_t*, const uint8_t*, size_t, const char* source) {
    notes().push_back({mod, at, source});
}
bool noted(const std::string& mod, const std::string& source) {
    for (const Note& n : notes())
        if (n.mod == mod && n.source.find(source) != std::string::npos) return true;
    return false;
}

std::vector<record::Place> places(const std::string& mod) {
    std::vector<record::Place> out;
    for (const auto& p : record::snapshot().places)
        if (p.mod == mod) out.push_back(p);
    return out;
}
bool row(const std::string& mod, Route route, const void* at, const void* function, const std::string& why = "",
         bool call = false) {
    for (const auto& p : places(mod))
        if (p.route == route && p.call == call && p.at == reinterpret_cast<uintptr_t>(at) &&
            p.function == reinterpret_cast<uintptr_t>(function) && (why.empty() ? p.why.empty() : p.why.find(why) != std::string::npos))
            return true;
    return false;
}
std::string rows(const std::string& mod) {
    std::string s;
    for (const auto& p : places(mod))
        s += std::string(" [") + record::word(p.route) + (p.call ? " call " : " ") + std::to_string(p.at) + " " + p.why + "]";
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
// A Greeneye mod's detour, as the mods write them: a lease, then the original; adds 1000 and its tag to the trace.
std::string g_trace;
template <int K>
struct D {
    static inline void* token = nullptr;
    static inline Fn orig = nullptr;
    static inline int calls = 0, entered = 0;  // entered: also after its generation was replaced
    static uint64_t fn(uint64_t a, uint64_t b) {
        ++entered;
        const bool active = hot::Enter(token);
        struct Leave { ~Leave() { hot::Leave(); } } leave;
        if (!active) return orig(a, b);
        ++calls;
        g_trace += static_cast<char>('a' + K % 26);
        return orig(a, b) + 1000;
    }
    static bool hook(const GreeneyeHost* host, void* target, const void* code = nullptr, size_t code_size = 0, size_t n = 16) {
        token = host->token;
        orig = reinterpret_cast<Fn>(host->hook(static_cast<uint8_t*>(target), reinterpret_cast<void*>(&fn), n,
                                               static_cast<const uint8_t*>(code), code_size));
        return orig != nullptr;
    }
    static bool redirect(const GreeneyeHost* host, uint8_t* call) {
        token = host->token;
        orig = reinterpret_cast<Fn>(host->redirectCall(call, reinterpret_cast<void*>(&fn)));
        return orig != nullptr;
    }
};
std::string run(uint64_t (*f)(uint64_t, uint64_t), uint64_t expect) {
    g_trace.clear();
    const uint64_t got = f(2, 3);
    return got == expect ? g_trace : "wrong value " + std::to_string(got) + " (want " + std::to_string(expect) + ") " + g_trace;
}

// The mod's starts are functions of their own: each scenario's are lambdas without captures.
uint8_t* g_target;  // what the next start hooks or redirects
uint8_t g_code[48];
size_t g_size;  // the bytes of it the next start brings

// The first 16 bytes of the function at `at` as a mod brings them, with `more` run before them.
size_t bring(uint8_t* at, const std::vector<uint8_t>& more) {
    std::memcpy(g_code, more.data(), more.size());
    hot::OriginalCode(reinterpret_cast<uintptr_t>(at), g_code + more.size(), 16);
    return g_size = more.size() + 16;
}
std::vector<uint8_t> loads_mine() {  // mov rax, the address of something of the mod's
    std::vector<uint8_t> code{0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0};
    const void* mine = g_code;
    std::memcpy(code.data() + 2, &mine, 8);
    return code;
}

// ---------------------------------------------------------------------------------------------------------------------
void listed_functions() {
    std::puts("== listed and unlisted functions");
    g_target = callee(1);
    gh::Mod a("a");
    check(a.start([](const GreeneyeHost* h) { return D<0>::hook(h, g_target); }), "a mod hooks a listed function");
    check(labels(callee(1)) == "wrap:greeneye:a ui.playStateUi", "it is a wrapper, labelled with the function", labels(callee(1)));
    check(run(g_sites[1], want(1) + 1001) == "a", "the detour runs, then the function");
    check(row("a", Route::Wrap, callee(1), callee(1)), "recorded as the function", rows("a"));
    check(kgreeneye::logged("a: hooks and redirected calls: 1 function"), "the start says where its hooks went");

    g_target = callee(2);
    gh::Mod b("b");
    check(b.start([](const GreeneyeHost* h) { return D<1>::hook(h, g_target); }), "wrap says no");
    check(labels(callee(2)) == "greeneye:b chat.chatLogAdd", "the hook is a raw link instead", labels(callee(2)));
    check(row("b", Route::Link, callee(2), callee(2), "wrap"), "recorded with the reason", rows("b"));

    g_target = callee(3);
    gh::Mod c("c");
    check(c.start([](const GreeneyeHost* h) { return D<2>::hook(h, g_target); }), "a mod hooks a function Kiln does not list");
    check(labels(callee(3)) == "greeneye:c" && run(g_sites[3], want(3) + 1001) == "c", "a raw link", labels(callee(3)));
    check(row("c", Route::Link, callee(3), callee(3), "lists no"), "recorded with the reason", rows("c"));

    g_placer.use({&g_hooks, &g_gf, nullptr, &names::table()});  // a Kiln without wrap
    g_target = callee(4);
    gh::Mod d("d");
    check(d.start([](const GreeneyeHost* h) { return D<3>::hook(h, g_target); }), "a Kiln without wrap");
    check(labels(callee(4)) == "greeneye:d ui.drawHud" && row("d", Route::Link, callee(4), callee(4), "no wrap"),
          "a raw link with the reason", labels(callee(4)) + rows("d"));
    g_placer.use({&g_hooks, &g_gf, kgreeneye::wrap::find(&g_gf), &names::table()});
}

void other_modules() {
    std::puts("== functions of other DLLs");
    HMODULE dll = GetModuleHandleW(L"hooks_test_dll.dll"), closed = GetModuleHandleW(L"hooks_test_dll2.dll");
    static uint8_t* plain;
    static uint8_t* leaf;
    static uint8_t* inner;
    static uint8_t* two;
    static uint8_t* never;
    plain = reinterpret_cast<uint8_t*>(GetProcAddress(dll, "dll_plain"));
    leaf = reinterpret_cast<uint8_t*>(GetProcAddress(dll, "dll_leaf"));
    two = reinterpret_cast<uint8_t*>(GetProcAddress(dll, "dll_two"));
    never = reinterpret_cast<uint8_t*>(GetProcAddress(dll, "dll_never"));
    inner = static_cast<uint8_t*>(reinterpret_cast<void* (*)()>(GetProcAddress(dll, "dll_inner_address"))());
    auto f = [](uint8_t* p) { return reinterpret_cast<Fn>(p); };

    gh::Mod a("dll");
    check(a.start([](const GreeneyeHost* h) {
              return D<4>::hook(h, plain) && D<5>::hook(h, leaf) && D<6>::hook(h, inner);
          }),
          "a mod hooks three functions of a DLL");
    check(labels(plain) == "greeneye:dll" && labels(leaf) == "greeneye:dll" && labels(inner) == "greeneye:dll",
          "all links: with unwind data, an export without, and an unexported one", labels(plain) + "|" + labels(leaf));
    check(run(f(plain), 3 * 2 + 3 + 1 + 1000) == "e" && run(f(leaf), 3 * 2 + 3 + 2 + 1000) == "f" &&
              run(f(inner), 3 * 2 + 3 + 3 + 1000) == "g",
          "each detour runs once, then the DLL's function");
    bool rows_ok = false;
    for (const auto& p : places("dll"))
        rows_ok |= p.route == Route::Foreign && p.module == "hooks_test_dll.dll" && p.at == reinterpret_cast<uintptr_t>(leaf);
    check(rows_ok && places("dll").size() == 3, "recorded as the other DLL's functions", rows("dll"));

    gh::Mod b("inside");
    check(b.start([](const GreeneyeHost* h) { return D<7>::hook(h, never + 7, nullptr, 0, 12); }), "a place inside a DLL function");
    check(labels(never + 7).empty() && row("inside", Route::OwnJump, never + 7, nullptr, "inside a function"),
          "Greeneye's own jump, with the reason", rows("inside"));
    check(noted("inside", "greeneye: jump in hooks_test_dll.dll+0x"), "the Gate's note names the DLL");

    static uint8_t* shut;
    shut = reinterpret_cast<uint8_t*>(GetProcAddress(closed, "dll_plain"));
    gh::Mod c("shut");
    check(c.start([](const GreeneyeHost* h) { return D<8>::hook(h, shut); }), "a DLL Kiln does not open");
    check(row("shut", Route::OwnJump, shut, shut, "does not open") && run(f(shut), 3 * 2 + 3 + 1 + 1000) == "i",
          "today's own jump, with the reason", rows("shut"));

    // two mods on one export, the first with Greeneye's own jump (its prologue is not provably the game's): newest first
    const uint8_t own_prologue[] = {0x53, 0x56, 0x57, 0x48, 0x81, 0xEC, 0x80, 0, 0, 0, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0xF2};
    std::memcpy(g_code, own_prologue, sizeof own_prologue);  // the same, two movs encoded the other way round
    gh::Mod first("own"), second("after");
    check(first.start([](const GreeneyeHost* h) { return D<9>::hook(h, two, g_code, 16); }) &&
              second.start([](const GreeneyeHost* h) { return D<10>::hook(h, two); }),
          "two mods hook one export");
    check(row("own", Route::OwnJump, two, two, "brings its own first instructions") && row("after", Route::Foreign, two, two),
          "one own jump, one link over it", rows("own") + rows("after"));
    check(run(f(two), 3 * 2 + 3 + 4 + 2000) == "kj", "both run, the newer first", g_trace);

    // a second DLL of the same name, from another folder
    wchar_t here[MAX_PATH];
    GetModuleFileNameW(dll, here, MAX_PATH);
    const std::wstring from = here, folder = from.substr(0, from.rfind(L'\\')) + L"\\twin";
    CreateDirectoryW(folder.c_str(), nullptr);
    CopyFileW(from.c_str(), (folder + L"\\hooks_test_dll.dll").c_str(), FALSE);
    HMODULE twin = LoadLibraryW((folder + L"\\hooks_test_dll.dll").c_str());
    static uint8_t* same_name;
    same_name = twin && twin != dll ? reinterpret_cast<uint8_t*>(GetProcAddress(twin, "dll_plain")) : nullptr;
    check(same_name != nullptr, "a second DLL of the same name is loaded");
    if (!same_name) return;
    gh::Mod t("twin");
    check(t.start([](const GreeneyeHost* h) { return D<11>::hook(h, same_name); }), "a mod hooks the second one");
    check(row("twin", Route::Foreign, same_name, same_name) && labels(same_name) == "greeneye:twin" &&
              run(f(same_name), 3 * 2 + 3 + 1 + 1000) == "l",
          "a link in that one", rows("twin"));
}

// An own jump over a function Kiln already hooks runs before Kiln's whole chain. What comes later goes before it, not behind.
void own_jump_in_front() {
    std::puts("== an own jump in front of Kiln's chain");
    static uint8_t* t;
    t = callee(31);
    // The function's prologue, not provably the same and nothing Kiln could run for the mod: it reads an address in the
    // mod's own DLL (here the exe) first.
    auto other_way = [](uint8_t* at) { bring(at, loads_mine()); };
    other_way(t);
    gh::Mod one("front1"), two("front2"), three("front3");
    check(one.start([](const GreeneyeHost* h) { return D<1>::hook(h, t); }) &&
              two.start([](const GreeneyeHost* h) { return D<2>::hook(h, t, g_code, 26); }) &&
              three.start([](const GreeneyeHost* h) { return D<3>::hook(h, t); }),
          "a link, an own jump over it, and one more hook");
    check(run(g_sites[31], want(31) + 3001) == "dcb", "newest first", g_trace);
    check(row("front3", Route::OwnJump, t, t, "in front of Kiln's"), "the last one is an own jump too, with the reason", rows("front3"));

    static uint8_t* call;
    static uint8_t* whole;
    call = site_call(24), whole = callee(24);  // Kiln hooks it since the declined start
    other_way(whole);
    gh::Mod start("start"), redirect("redirect");
    check(start.start([](const GreeneyeHost* h) { return D<4>::hook(h, whole, g_code, 26); }) &&
              redirect.start([](const GreeneyeHost* h) { return D<5>::redirect(h, call); }),
          "an own jump at a function's start, then a redirect of its only call");
    check(run(g_sites[24], want(24) + 2001) == "fe", "the redirect runs first, as the call does", g_trace);
    check(row("redirect", Route::CallSite, call, whole, "in front of Kiln's", true), "it stays a call", rows("redirect"));
}

// A function without unwind data: nothing says that it starts there.
void leaf() {
    std::puts("== a leaf function Kiln does not list");
    gh::Mod m("leaf");
    check(m.start([](const GreeneyeHost* h) { return D<6>::hook(h, reinterpret_cast<void*>(&game_leaf), nullptr, 0, 12); }),
          "a mod hooks it");
    check(row("leaf", Route::OwnJump, reinterpret_cast<void*>(&game_leaf), nullptr, "without unwind data"),
          "Greeneye's own jump, with the reason", rows("leaf"));
    check(run(&game_leaf, 3 * 2 + 3 + 2 + 1000) == "g", "it runs", g_trace);
}

void three_on_one() {
    std::puts("== three mods on one function, mixed kinds");
    static uint8_t other[16];
    std::memcpy(other, callee(5), 16);
    other[11] = 0x8B, other[12] = 0xD9;  // mov rbx, rcx encoded the other way round: not provably the same
    g_target = callee(5);
    std::memcpy(g_code, other, 16);
    g_owners["t3"] = kNoWrapOwner;
    gh::Mod one("t1"), two("t2"), three("t3");
    check(one.start([](const GreeneyeHost* h) { return D<11>::hook(h, g_target, g_code, 16); }) &&
              two.start([](const GreeneyeHost* h) { return D<12>::hook(h, g_target); }) &&
              three.start([](const GreeneyeHost* h) { return D<13>::hook(h, g_target); }),
          "three mods hook one function");
    check(row("t1", Route::Link, g_target, g_target, "brings its own") && row("t2", Route::Wrap, g_target, g_target) &&
              row("t3", Route::Link, g_target, g_target, "wrap"),
          "a link with its own bytes, a wrapper and a raw link", rows("t1") + rows("t2") + rows("t3"));
    check(labels(g_target) == "greeneye:t3 ui.drawWorld,wrap:greeneye:t2 ui.drawWorld,greeneye:t1 ui.drawWorld",
          "all three in one chain", labels(g_target));
    check(run(g_sites[5], want(5) + 3001) == "nml", "newest first over all three", g_trace);
}

void redirected() {
    std::puts("== redirected calls");
    static uint8_t* call[32];
    uint8_t* target[32] = {};  // on the stack: a function's address kept in static memory counts as a pointer to it
    for (int k : {6, 7, 10, 11, 12, 13, 14, 15, 16}) call[k] = site_call(k), target[k] = callee(k);
    const uint8_t e8 = *call[6];
    uint32_t before;
    std::memcpy(&before, call[6] + 1, 4);

    gh::Mod whole("whole");
    check(whole.start([](const GreeneyeHost* h) { return D<6>::redirect(h, call[6]) && D<7>::redirect(h, call[7]); }),
          "a mod redirects the only calls of two listed functions");
    uint32_t after;
    std::memcpy(&after, call[6] + 1, 4);
    check(*call[6] == e8 && after == before && labels(target[6]) == "wrap:greeneye:whole vfx.fxUpdate",
          "the call stays as it is: the function is wrapped", labels(target[6]));
    check(labels(target[7]) == "greeneye:whole rules.glideStep", "without a hooking mode: a link", labels(target[7]));
    check(run(g_sites[6], want(6) + 1001) == "g", "the call runs the detour once");
    check(run(reinterpret_cast<Fn>(target[6]), want(6) + 1000) == "g", "so does any other way into the function");
    check(row("whole", Route::Wrap, call[6], target[6], "", true) && row("whole", Route::Link, call[7], target[7], "without before", true),
          "recorded as the function, asked for as a call", rows("whole"));

    gh::Mod stays("stays");
    check(stays.start([](const GreeneyeHost* h) {
              return D<9>::redirect(h, call[10]) && D<10>::redirect(h, call[11]) && D<11>::redirect(h, call[12]) &&
                     D<12>::redirect(h, call[13]);
          }),
          "calls that may not become a hook");
    check(labels(target[10]).empty() && labels(target[11]).empty() && labels(target[12]).empty() && labels(target[13]).empty(),
          "they stay calls");
    check(row("stays", Route::CallSite, call[10], target[10], "other callers", true), "a second caller", rows("stays"));
    check(row("stays", Route::CallSite, call[11], target[11], "pointer", true), "a pointer to the function", rows("stays"));
    check(row("stays", Route::CallSite, call[12], target[12], "not on the list", true), "not on the list", rows("stays"));
    check(row("stays", Route::CallSite, call[13], target[13], "lists no", true), "not listed", rows("stays"));
    check(run(g_sites[10], want(10) + 1001) == "j" && run(&site30, want(10) + 1) == "", "only the redirected call runs it");
    check(noted("stays", "greeneye: call of items.areaDeposit") && noted("stays", "greeneye: call of +0x"),
          "the Gate's note names the function called");

    // the only call redirected twice in one generation: both on the function, the second runs first
    gh::Mod twice("twice");
    check(twice.start([](const GreeneyeHost* h) { return D<13>::redirect(h, call[14]) && D<14>::redirect(h, call[14]); }),
          "a mod redirects one call twice");
    check(run(g_sites[14], want(14) + 2001) == "on", "the second runs first", g_trace);

    // a hook on the function and a redirect of its call, in both orders: the redirect runs first, as the call does
    gh::Mod hooked("hooked"), redirect_late("late");
    check(hooked.start([](const GreeneyeHost* h) { return D<15>::hook(h, callee(15)); }) &&
              redirect_late.start([](const GreeneyeHost* h) { return D<16>::redirect(h, call[15]); }),
          "a hook, then a redirect of the call");
    check(run(g_sites[15], want(15) + 2001) == "qp", "the redirect runs first", g_trace);
    gh::Mod early("early"), hooked_late("hooked-late");
    check(early.start([](const GreeneyeHost* h) { return D<17>::redirect(h, call[16]); }) &&
              hooked_late.start([](const GreeneyeHost* h) { return D<18>::hook(h, callee(16)); }),
          "a redirect, then a hook");
    check(run(g_sites[16], want(16) + 2001) == "rs", "the redirect runs first here too", g_trace);

    // a call through a stub keeps being one call, and is named after where the stub goes
    static uint8_t* via;
    via = call_in(&site_stub);
    gh::Mod stub("stub");
    check(stub.start([](const GreeneyeHost* h) { return D<19>::redirect(h, via); }), "a call that goes through a stub");
    check(row("stub", Route::CallSite, via, reinterpret_cast<void*>(&game_stub), "lists no", true),
          "recorded as a call of the stub", rows("stub"));
    check(noted("stub", "greeneye: call of players.buttonHeld"), "the Gate's note names the function behind the stub");
    check(run(&site_stub, want(20) + 1001) == "t", "the detour runs, then the function behind the stub", g_trace);
}

// A redirected call Kiln names: a wrapper on that one call (wrap_call).
void named_calls() {
    std::puts("== redirected calls Kiln names");
    static uint8_t* call[46];
    for (int n = 32; n <= 45; ++n) call[n] = site_call(n);
    static uint8_t* shared;
    shared = callee(32);
    auto wrapper = [](const char* mod, int n) { return std::string("greeneye:") + mod + " ui.caller" + std::to_string(n) + "#call"; };

    gh::Mod one("one"), two("two");
    check(one.start([](const GreeneyeHost* h) { return D<0>::redirect(h, call[32]); }), "a mod redirects a call Kiln names");
    check(call_labels(call[32]) == wrapper("one", 32) && labels(shared).empty(), "a wrapper on that call alone",
          call_labels(call[32]) + "|" + labels(shared));
    check(run(g_sites[32], want(32) + 1001) == "a" && run(reinterpret_cast<Fn>(shared), want(32)) == "",
          "the call runs the detour once; the function's other callers do not", g_trace);
    check(row("one", Route::Call, call[32], shared, "", true) && !noted("one", "greeneye: call of"),
          "recorded as the named call, and nothing of the adapter's is written", rows("one"));
    check(kgreeneye::logged("one: hooks and redirected calls: 1 named call"), "the start says so");
    check(two.start([](const GreeneyeHost* h) { return D<1>::redirect(h, call[32]); }), "a second mod redirects it too");
    check(run(g_sites[32], want(32) + 2001) == "ba", "the newer runs first", g_trace);

    // the audit's readers of the caller's registers stay in front of whoever comes later
    gh::Mod reader("quick-deposit"), newer("newer");
    check(reader.start([](const GreeneyeHost* h) { return D<2>::redirect(h, call[33]); }) &&
              newer.start([](const GreeneyeHost* h) { return D<3>::redirect(h, call[33]); }),
          "a register reader, then a newer mod on its call");
    check(run(g_sites[33], want(32) + 2001) == "cd" && row("newer", Route::Call, call[33], shared, "", true),
          "the reader runs first", g_trace + rows("newer"));

    gh::Mod other("elsewhere"), off("off"), refused("refused"), old("old");
    check(other.start([](const GreeneyeHost* h) { return D<4>::redirect(h, call[34]); }) &&
              off.start([](const GreeneyeHost* h) { return D<5>::redirect(h, call[35]); }) &&
              refused.start([](const GreeneyeHost* h) { return D<6>::redirect(h, call[36]); }),
          "calls Kiln's name does not get");
    g_gf.header.size = offsetof(KilnGateFunctionsApi, wrap_call);
    check(old.start([](const GreeneyeHost* h) { return D<7>::redirect(h, call[45]); }), "a Kiln without wrap_call");
    g_gf.header.size = sizeof g_gf;
    check(row("elsewhere", Route::CallSite, call[34], shared, "another function", true), "the name is for another callee",
          rows("elsewhere"));
    check(row("off", Route::CallSite, call[35], shared, "changed by a Kiln patch", true), "not available", rows("off"));
    check(row("refused", Route::CallSite, call[36], shared, "wrap_call refused", true), "refused", rows("refused"));
    check(row("old", Route::CallSite, call[45], shared, "no wrapper for a single call", true), "no member", rows("old"));
    check(run(g_sites[34], want(32) + 1001) == "e" && run(g_sites[35], want(32) + 1001) == "f" &&
              run(g_sites[36], want(32) + 1001) == "g" && run(g_sites[45], want(32) + 1001) == "h" &&
              noted("off", "greeneye: call of ui.named32"),
          "each runs as a call patch", g_trace);

    // a wrapper, then a mod Kiln refuses, then one more: the patches go on top
    g_owners["mix-b"] = kNoWrapOwner;
    gh::Mod a("mix-a"), b("mix-b"), c("mix-c");
    check(a.start([](const GreeneyeHost* h) { return D<8>::redirect(h, call[37]); }) &&
              b.start([](const GreeneyeHost* h) { return D<9>::redirect(h, call[37]); }) &&
              c.start([](const GreeneyeHost* h) { return D<10>::redirect(h, call[37]); }),
          "three mods on one call, mixed routes");
    check(run(g_sites[37], want(32) + 3001) == "kji", "newest first", g_trace);
    check(row("mix-a", Route::Call, call[37], shared, "", true) && row("mix-b", Route::CallSite, call[37], shared, "wrap_call", true) &&
              row("mix-c", Route::CallSite, call[37], shared, "an earlier redirect of this call is a call patch", true),
          "recorded with the reasons", rows("mix-b") + rows("mix-c"));

    // the function's only call: a later mod Kiln refuses must not get the whole function, its detour would run behind
    uint8_t* lone = callee(38);  // on the stack: kept in static memory it would count as a pointer to the function
    g_owners["late-b"] = kNoWrapOwner;
    gh::Mod first("late-a"), second("late-b");
    check(first.start([](const GreeneyeHost* h) { return D<11>::redirect(h, call[38]); }) &&
              second.start([](const GreeneyeHost* h) { return D<12>::redirect(h, call[38]); }),
          "an only call wrapped, then refused to a second mod");
    check(run(g_sites[38], want(38) + 2001) == "ml" && labels(lone).empty(), "the newer still runs first", g_trace + labels(lone));
    gh::Mod whole("by-whole");
    check(whole.start([](const GreeneyeHost* h) { return D<13>::redirect(h, call[39]); }), "a named call Kiln refuses, its function listed");
    check(row("by-whole", Route::Wrap, call[39], callee(39), "wrap_call refused", true) &&
              run(g_sites[39], want(39) + 1001) == "n",
          "a hook on the function, with why not the call", rows("by-whole"));

    gh::Mod twice("twice-named");
    check(twice.start([](const GreeneyeHost* h) { return D<14>::redirect(h, call[44]) && D<15>::redirect(h, call[44]); }),
          "one call redirected twice in a generation");
    check(run(g_sites[44], want(32) + 2001) == "po", "the second runs first", g_trace);

    gh::Mod r("named-reload");
    check(r.start([](const GreeneyeHost* h) { return D<16>::redirect(h, call[40]) && D<17>::redirect(h, call[42]); }),
          "generation 1 of two named calls");
    const std::string links = call_labels(call[40]);
    check(r.reload([](const GreeneyeHost* h) { return D<18>::redirect(h, call[40]) && D<19>::redirect(h, call[41]); }),
          "generation 2 keeps one, adds one and drops one");
    check(call_labels(call[40]) == links && run(g_sites[40], want(32) + 1001) == "s", "the kept call keeps its wrapper",
          call_labels(call[40]) + g_trace);
    check(run(g_sites[41], want(32) + 1001) == "t", "the added one runs", g_trace);
    const int before_drop = D<17>::entered;
    check(run(g_sites[42], want(32) + 1) == "" && D<17>::entered == before_drop,
          "the dropped one passes straight through, not through generation 1", g_trace);

    static uint8_t before[5];
    std::memcpy(before, call[43], 5);
    gh::Mod declined("named-declined");
    check(!declined.start([](const GreeneyeHost* h) {
              D<20>::redirect(h, call[43]);
              return false;
          }),
          "a declined start");
    check(!std::memcmp(before, call[43], 5) && call_labels(call[43]).empty() && places("named-declined").empty() &&
              run(g_sites[43], want(32) + 1) == "",
          "leaves the call as it was", call_labels(call[43]) + g_trace);

    // The names came with the adapter; in a later Kiln this one is another call of the same function.
    static const char moved[] = "ui.caller43#call";
    Named* name = find_named(KilnStr{moved, sizeof moved - 1});
    const Named was = *name;
    name->site = call[42];
    std::memcpy(name->original, find_named(KilnStr{"ui.caller42#call", 16})->original, 5);
    const std::string others = call_labels(call[42]);
    gh::Mod stale("stale-name");
    check(stale.start([](const GreeneyeHost* h) { return D<77>::redirect(h, call[43]); }), "a name that is another call by now");
    check(row("stale-name", Route::CallSite, call[43], shared, "is a call at another place", true) &&
              run(g_sites[43], want(32) + 1001) == "z",
          "the mod's own call runs it, as a call patch", rows("stale-name") + g_trace);
    check(call_labels(call[42]) == others && run(g_sites[42], want(32) + 1) == "", "the other call is as it was",
          call_labels(call[42]) + g_trace);
    *name = was;
}

// One mod keeps only its first answer. A Kiln mod wraps site 58 alone. Sites 59 and 61
// are also named calls, and site 60 is an ordinary call patch.
namespace sisters {
Fn below, original, other, patch, staged;
uint64_t kiln_mod(uint64_t a, uint64_t b) { return below(a, b) + 100; }
uint64_t detour(uint64_t a, uint64_t b) { return original(a, b) + 10; }
Fn redirect(const GreeneyeHost* h, int n) {
    return reinterpret_cast<Fn>(h->redirectCall(site_call(n), reinterpret_cast<void*>(&detour)));
}
DWORD WINAPI fresh_thread(void*) {
    if (original(2, 3) != want(32) + 100) return 1;
    return site58(2, 3) == want(32) + 111 ? 0 : 2;
}

void test() {
    std::puts("== same function, different call chains");
    KilnHookOrder order{};
    KilnHandle link = 0;
    order.label = {"other", 5};
    static constexpr char name[] = "ui.caller58#call";
    void* next = nullptr;
    check(gf_wrap_call(8, {name, sizeof name - 1}, &order, reinterpret_cast<void*>(&kiln_mod), &next, &link) == KILN_OK,
          "a Kiln wrapper on only the first call");
    below = reinterpret_cast<Fn>(next);
    gh::Mod m("sisters");
    check(m.start([](const GreeneyeHost* h) {
              original = redirect(h, 58);
              other = redirect(h, 59);
              patch = redirect(h, 60);
              return original && other && patch && site58(2, 3) == want(32) + 101 && site59(2, 3) == want(32) + 1;
          }), "sister redirects pass through during start");
    check(other == original, "two named calls of one function return the same original");
    check(patch == original, "a plain call patch shares the named call's original");
    check(site58(2, 3) == want(32) + 111, "the first site still goes through the Kiln wrapper");
    check(site59(2, 3) == want(32) + 11, "the second named site skips the first site's wrapper");
    check(site60(2, 3) == want(32) + 11, "so does the plain call patch");
    DWORD code = 3;
    if (HANDLE thread = CreateThread(nullptr, 0, &fresh_thread, nullptr, 0, nullptr)) {
        WaitForSingleObject(thread, 5000);
        GetExitCodeThread(thread, &code);
        CloseHandle(thread);
    }
    check(code == 0 && original(2, 3) == want(32), "a fresh thread defaults to the first chain and leaves this one alone");
    check(!m.reload([](const GreeneyeHost* h) {
              staged = redirect(h, 61);
              return false;
          }) && site61(2, 3) == want(32) + 1 && site58(2, 3) == want(32) + 111 && site59(2, 3) == want(32) + 11,
          "a declined sister leaves both live chains alone");
    check(m.reload([](const GreeneyeHost* h) {
              other = redirect(h, 59);
              patch = redirect(h, 60);
              staged = redirect(h, 61);
              return other && patch && staged;
          }) && other == original && patch == original && staged == original,
          "kept and newly staged sites return the same original on reload");
    check(site58(2, 3) == want(32) + 101 && site59(2, 3) == want(32) + 11 && site60(2, 3) == want(32) + 11 &&
              site61(2, 3) == want(32) + 11,
          "a dropped call goes to its own continuation and the three live sisters keep theirs");
    check(m.reload([](const GreeneyeHost* h) { return redirect(h, 58) == original && redirect(h, 59) == original; }) &&
              site58(2, 3) == want(32) + 111 && site60(2, 3) == want(32) + 1,
          "taking the first site again and dropping the plain patch keeps both continuations");
    check(drop_call(link) == KILN_OK && site58(2, 3) == want(32) + 11, "removing a Kiln wrapper takes effect immediately");
}
}  // namespace sisters

void reload() {
    std::puts("== a reload keeps, adds and drops places");
    static uint8_t* kept;
    static uint8_t* added;
    static uint8_t* dropped;
    kept = callee(18);
    added = callee(19);
    dropped = site_call(21);
    gh::Mod r("r");
    check(r.start([](const GreeneyeHost* h) { return D<20>::hook(h, kept) && D<21>::redirect(h, dropped); }), "generation 1");
    const std::string links = labels(kept);
    check(run(g_sites[18], want(18) + 1001) == "u" && run(g_sites[21], want(21) + 1001) == "v", "both run", g_trace);
    check(r.reload([](const GreeneyeHost* h) { return D<22>::hook(h, kept) && D<23>::hook(h, added); }), "generation 2");
    check(labels(kept) == links, "the kept place keeps its link", labels(kept));
    check(run(g_sites[18], want(18) + 1001) == "w" && run(g_sites[19], want(19) + 1001) == "x", "generation 2 runs", g_trace);
    const int before_drop = D<21>::entered;
    check(run(g_sites[21], want(21) + 1) == "" && D<21>::entered == before_drop,
          "the dropped call passes straight through, not through generation 1", g_trace);
    size_t second = 0, dropped_rows = 0;
    for (const auto& p : places("r")) {
        second += p.generation == 2;
        dropped_rows += p.generation == 2 && p.at == reinterpret_cast<uintptr_t>(dropped);
    }
    check(second == 2 && dropped_rows == 0, "generation 2 records its own two places", rows("r"));
}

void declined() {
    std::puts("== a declined start");
    static uint8_t* a;
    static uint8_t* b;
    static uint8_t* c;
    a = callee(22);       // listed: a wrapper
    b = callee(23);       // unlisted: a link
    c = site_call(24);    // the only call of a listed one: a wrapper
    static uint8_t* d;
    d = site_call(25);    // a call that stays one
    static uint8_t bytes[4][16];
    std::memcpy(bytes[0], a, 16), std::memcpy(bytes[1], b, 16), std::memcpy(bytes[2], c, 5), std::memcpy(bytes[3], d, 5);
    gh::Mod m("declined");
    check(!m.start([](const GreeneyeHost* h) {
              D<0>::hook(h, a);
              D<1>::hook(h, b);
              D<2>::redirect(h, c);
              D<3>::redirect(h, d);
              return false;
          }),
          "the start returns false");
    check(labels(a).empty() && labels(b).empty() && labels(callee(24)).empty(), "nothing of it is left in the chain",
          labels(a) + labels(b) + labels(callee(24)));
    check(!std::memcmp(bytes[2], c, 5) && !std::memcmp(bytes[3], d, 5), "no call was changed");
    check(run(g_sites[22], want(22) + 1) == "" && run(g_sites[24], want(24) + 1) == "" && run(g_sites[25], want(25) + 1) == "",
          "the game runs as it was");
    check(places("declined").empty(), "no record", rows("declined"));

    g_owners["dead"] = kDeadOwner;
    g_target = callee(8);
    gh::Mod dead("dead");
    check(!dead.start([](const GreeneyeHost* h) { return D<4>::hook(h, g_target); }), "a mod whose owner is revoked");
    check(row("dead", Route::Refused, g_target, g_target, "revoked"), "recorded as refused", rows("dead"));
    MEMORY_BASIC_INFORMATION entry{};
    VirtualQuery(g_refused_entry, &entry, sizeof entry);
    check(g_refused_entry && entry.State == MEM_COMMIT, "the entry Kiln was given stays: a thread may be in it");
}

void prologues() {
    std::puts("== the mod's own first instructions");
    static uint8_t* t;
    t = callee(9);
    gh::Mod live("live");
    check(live.start([](const GreeneyeHost* h) { return D<5>::hook(h, t, t, 16); }), "the target itself as the prologue");
    check(row("live", Route::Link, t, t, "lists no") && labels(t) == "greeneye:live", "a link", rows("live"));

    gh::Mod copy("copy");
    static uint8_t* u;
    u = callee(17);
    std::memcpy(g_code, u, 16);
    check(copy.start([](const GreeneyeHost* h) { return D<6>::hook(h, u, g_code, 16); }), "a copy of the game's bytes");
    check(row("copy", Route::Link, u, u, "lists no"), "a link", rows("copy"));
}

// Kiln runs a mod's own first instructions behind its chain (raw_detour_ex) when they can run from anywhere.
void brought() {
    std::puts("== first instructions of its own that Kiln runs");
    static uint8_t* t;
    const std::vector<uint8_t> more{0x48, 0x83, 0xC2, 0x64};  // add rdx, 100: the function sees b + 100

    t = callee(46), bring(t, more), g_ex_calls = 0;
    gh::Mod listed_one("brought");
    check(listed_one.start([](const GreeneyeHost* h) { return D<30>::hook(h, t, g_code, g_size); }),
          "a mod that changes what a listed function sees");
    check(labels(t) == "greeneye:brought ui.brought" && g_ex_calls == 1, "a link with its bytes, not a wrapper", labels(t));
    check(run(g_sites[46], want(46, 2, 103) + 1001) == "e", "its bytes run behind it", g_trace);
    check(row("brought", Route::Link, t, t, "which a wrapper does not take"), "recorded with the reason", rows("brought"));

    t = callee(47), bring(t, more);
    gh::Mod first("brings"), second("brings-too");
    check(first.start([](const GreeneyeHost* h) { return D<31>::hook(h, t, g_code, g_size); }), "an unlisted function");
    check(row("brings", Route::Link, t, t, "lists no") && run(g_sites[47], want(47, 2, 103) + 1001) == "f", "a link",
          rows("brings"));
    bring(t, {0x48, 0x83, 0xC2, 0x07});
    check(second.start([](const GreeneyeHost* h) { return D<32>::hook(h, t, g_code, g_size); }), "a second mod brings others");
    check(row("brings-too", Route::Link, t, t, "a hook of Kiln is on this function already") &&
              run(g_sites[47], want(47, 2, 103) + 2001) == "gf",
          "it joins the chain, newest first, and the first hook's bytes are the ones run", rows("brings-too") + g_trace);

    t = callee(48), bring(t, more), g_ex_calls = 0;
    g_ex_refuse = "the bytes at the target are not the game's";
    gh::Mod refused("refused-bytes");
    check(refused.start([](const GreeneyeHost* h) { return D<33>::hook(h, t, g_code, g_size); }), "bytes Kiln refuses");
    g_ex_refuse = nullptr;
    check(row("refused-bytes", Route::OwnJump, t, t, "kiln.hooks refused them: the bytes at the target are not the game's") &&
              g_ex_calls == 1,
          "Greeneye's own jump, with Kiln's reason", rows("refused-bytes"));
    check(run(g_sites[48], want(48, 2, 103) + 1001) == "h", "the mod's bytes run there too", g_trace);

    t = callee(49), bring(t, more), g_ex_calls = 0, g_ex_busy = 2;
    gh::Mod busy("busy");
    check(busy.start([](const GreeneyeHost* h) { return D<34>::hook(h, t, g_code, g_size); }), "a thread in the bytes, twice");
    check(row("busy", Route::Link, t, t, "lists no") && g_ex_calls == 3, "taken on the third try",
          rows("busy") + " " + std::to_string(g_ex_calls));

    t = callee(50), bring(t, more), g_ex_calls = 0, g_ex_busy = 100;
    gh::Mod stuck("stuck");
    check(stuck.start([](const GreeneyeHost* h) { return D<35>::hook(h, t, g_code, g_size); }), "a thread that stays");
    g_ex_busy = 0;
    check(row("stuck", Route::OwnJump, t, t, "refused them: a thread stands") && g_ex_calls == 5, "own jump after five tries",
          rows("stuck") + " " + std::to_string(g_ex_calls));

    t = callee(51), bring(t, loads_mine()), g_ex_calls = 0;
    gh::Mod mine("own-address");
    check(mine.start([](const GreeneyeHost* h) { return D<36>::hook(h, t, g_code, g_size); }), "an address of the mod's own");
    check(row("own-address", Route::OwnJump, t, t, "an address in its own DLL") && !g_ex_calls, "not handed to Kiln",
          rows("own-address"));

    t = callee(52), bring(t, {0x48, 0x8B, 0x05, 0x00, 0x01, 0x00, 0x00}), g_ex_calls = 0;  // mov rax, [rip+0x100]
    gh::Mod leaves("leaves");
    check(leaves.start([](const GreeneyeHost* h) { return D<37>::hook(h, t, g_code, g_size); }), "a read beside its bytes");
    check(row("leaves", Route::OwnJump, t, t, "reach out of their own bytes") && !g_ex_calls, "not handed to Kiln",
          rows("leaves"));

    t = callee(53), bring(t, more), g_ex_calls = 0;
    g_hooks.header.size = offsetof(KilnHooksApi, raw_detour_ex);
    gh::Mod old("old-kiln");
    check(old.start([](const GreeneyeHost* h) { return D<38>::hook(h, t, g_code, g_size); }), "a Kiln without raw_detour_ex");
    g_hooks.header.size = sizeof g_hooks;
    check(row("old-kiln", Route::OwnJump, t, t, "this Kiln does not take them") && !g_ex_calls, "today's own jump",
          rows("old-kiln"));

    t = callee(54), bring(t, more);
    g_owners["brought-dead"] = kDeadOwner;
    gh::Mod dead("brought-dead");
    check(!dead.start([](const GreeneyeHost* h) { return D<39>::hook(h, t, g_code, g_size); }), "a revoked owner");
    check(row("brought-dead", Route::Refused, t, t, "revoked"), "recorded as refused", rows("brought-dead"));
}

// greeneye\hooks.txt, Greeneye Loader 1.2.4's list of the places patched for the mods and what was there before.
void hook_list() {
    std::puts("== hooks.txt");
    static uint8_t* t;
    void* original = nullptr;
    KilnHandle handle = 0;
    auto kiln_mod_hooks = [&](uint8_t* at) {
        return install(reinterpret_cast<uintptr_t>(at), 0, "a Kiln mod", reinterpret_cast<void*>(&game_leaf), &original, &handle) ==
               KILN_OK;
    };
    // a Kiln mod has the function first, and the mod's hook joins the chain
    t = callee(55);
    gh::Mod joins("list-joins");
    check(kiln_mod_hooks(t) && joins.start([](const GreeneyeHost* h) { return D<40>::hook(h, t); }), "after a Kiln mod's hook");
    // another module's "jmp [rip+x]" is there first, into kernel32; no room in Kiln's chain: Greeneye's own jump behind it
    static void* elsewhere = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTickCount64"));
    static uint8_t* cell = nullptr;
    t = callee(56);
    cell = jumppatch::AllocNear(t, 8);
    std::memcpy(cell, &elsewhere, 8);
    uint8_t jump[6] = {0xFF, 0x25};
    const auto rel = static_cast<int32_t>(cell - (t + 6));
    std::memcpy(jump + 2, &rel, 4);
    DWORD old = 0;
    VirtualProtect(t, sizeof jump, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(t, jump, sizeof jump);
    VirtualProtect(t, sizeof jump, old, &old);
    gh::Mod behind("list-behind");
    g_pad_targets = 512;
    check(behind.start([](const GreeneyeHost* h) { return D<41>::hook(h, t); }), "after another module's jump");
    // Kiln's hook first, and an own jump in front of it
    g_pad_targets = 0;
    t = callee(57);
    bring(t, loads_mine());
    gh::Mod front("list-front");
    check(kiln_mod_hooks(t) && front.start([](const GreeneyeHost* h) { return D<42>::hook(h, t, g_code, g_size); }),
          "an own jump in front of a Kiln mod's hook");

    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    hot::g_gameDir = temp + (L"greeneye-adapter-hook-list-" + std::to_wstring(GetCurrentProcessId())) + L"\\";
    CreateDirectoryW(hot::g_gameDir.c_str(), nullptr);
    hot::WriteHookList();
    std::string list;
    if (FILE* f = _wfopen((hot::g_gameDir + L"greeneye\\hooks.txt").c_str(), L"r")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) != 0;) list.append(buf, n);
        std::fclose(f);
    }
    const auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    const auto line = [&](int k) {
        char at[32];
        std::snprintf(at, sizeof at, "exe+0x%06llx  ", static_cast<unsigned long long>(callee(k) - base));
        const size_t from = list.find(at);
        return from == std::string::npos ? std::string() : list.substr(from, list.find('\n', from) - from);
    };
    const auto rva = [&](uint8_t* at) {
        char text[40];
        std::snprintf(text, sizeof text, "exe+0x%06llx", static_cast<unsigned long long>(at - base));
        return std::string(text);
    };
    for (int n : {6, 7}) {
        const std::string whole = line(n);
        check(whole.find("hook") != std::string::npos && whole.find("call left intact at " + rva(site_call(n))) != std::string::npos,
              "hooks.txt names the patched function and the untouched call", whole);
    }
    check(list.find(rva(site_call(21)) + "  call  5 bytes  r  (pass-through)") != std::string::npos,
          "hooks.txt labels a dropped redirect that still passes through");
    check(list.starts_with("# Every place in the game's code patched for a Greeneye mod at game start (Greeneye Adapter)"),
          "the file says what it is", list.substr(0, 120));
    check(line(55).ends_with("hook 16 bytes  list-joins"), "a hook in Kiln's chain has no note about Kiln's hook", line(55));
    check(line(56).find("list-behind  << patched before us (goes into ") != std::string::npos, "another module's jump is named",
          line(56));
    check(line(57).ends_with("list-front  << patched before us (Kiln's hook: the mod's jump goes in front of it)"),
          "an own jump over Kiln's hook says so", line(57));
    check(list.find("Greeneye Adapter (the reload safe point)") != std::string::npos, "and the adapter's own hook is in it");
    check(list.find("hooks_test_dll.dll+0x") != std::string::npos, "a place in another DLL is named by it");
}

void ui_loop() {
    std::puts("== the adapter's own safe point");
    hot::InstallSafePoint();
    check(row("", Route::Link, reinterpret_cast<void*>(&game_ui_loop), reinterpret_cast<void*>(&game_ui_loop), "lists no"),
          "recorded with no mod's name", rows(""));
}

// A detour without a lease, so that reaching it shows.
int g_bare_calls = 0;
Fn g_bare_orig[2];
template <int K>
uint64_t bare(uint64_t a, uint64_t b) {
    ++g_bare_calls;
    return g_bare_orig[K](a, b);
}

DWORD WINAPI hook_from_elsewhere(void* host) {
    auto* h = static_cast<const GreeneyeHost*>(host);
    return h->hook(callee(29), reinterpret_cast<void*>(&bare<0>), 16, nullptr, 0) == nullptr ? 0 : 1;
}

// What a mod sees of its own start (from Kiln's Greeneye test mod): nothing takes effect before it returns.
void while_starting() {
    std::puts("== while a mod starts");
    static int reached;
    static bool lease, kept, elsewhere;
    gh::Mod m("starting");
    check(m.start([](const GreeneyeHost* h) {
              g_bare_orig[0] = reinterpret_cast<Fn>(h->hook(callee(27), reinterpret_cast<void*>(&bare<0>), 16, nullptr, 0));
              g_bare_orig[1] = reinterpret_cast<Fn>(h->redirectCall(site_call(28), reinterpret_cast<void*>(&bare<1>)));
              g_bare_calls = 0;
              g_sites[27](2, 3);
              g_sites[28](2, 3);
              reached = g_bare_calls;
              lease = h->enter(h->token);
              h->leave();
              void* block = h->keep("starting", 16);
              kept = block && h->keep("starting", 64) == block;
              DWORD code = 1;
              if (HANDLE thread = CreateThread(nullptr, 0, &hook_from_elsewhere, const_cast<GreeneyeHost*>(h), 0, nullptr)) {
                  WaitForSingleObject(thread, 5000);
                  GetExitCodeThread(thread, &code);
                  CloseHandle(thread);
              }
              elsewhere = code == 0;
              return g_bare_orig[0] && g_bare_orig[1];
          }),
          "a mod hooks and redirects");
    check(reached == 0, "neither detour is reached while the mod starts", std::to_string(reached));
    g_bare_calls = 0;
    check(g_sites[27](2, 3) == want(27) + 1 && g_sites[28](2, 3) == want(28) + 1 && g_bare_calls == 2,
          "both are once it has started", std::to_string(g_bare_calls));
    check(!lease, "no lease while starting");
    check(kept, "keep gives the same block again");
    check(elsewhere && labels(callee(29)).empty() && places("starting").size() == 2,
          "a hook from another thread is refused and leaves nothing", rows("starting"));

    gh::Mod shorter("short");
    check(!shorter.start([](const GreeneyeHost* h) {
              return h->hook(callee(29), reinterpret_cast<void*>(&bare<0>), 5, nullptr, 0) != nullptr;
          }),
          "a five byte hook");
    check(row("short", Route::Refused, callee(29), callee(29), "invalid hook"), "recorded as refused", rows("short"));
}

bool g_fault_expected = false;  // report_crash says nothing about it

// The one writer of jumps into code (jumppatch), as Kiln's Greeneye test mod checked it.
void writing() {
    std::puts("== writing into code");
    auto* pages = static_cast<uint8_t*>(VirtualAlloc(nullptr, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    DWORD old = 0;
    VirtualProtect(pages + 4096, 4096, PAGE_READONLY, &old);
    const uint8_t bytes[4] = {1, 2, 3, 4};
    const bool wrote = jumppatch::Write(pages + 4094, bytes, 4);
    MEMORY_BASIC_INFORMATION a{}, b{};
    VirtualQuery(pages, &a, sizeof a);
    VirtualQuery(pages + 4096, &b, sizeof b);
    check(wrote && !std::memcmp(pages + 4094, bytes, 4) && a.Protect == PAGE_READWRITE && b.Protect == PAGE_READONLY,
          "a write across two pages keeps each page's protection");
    g_fault_expected = true;
    check(!jumppatch::Write(pages + 4096, reinterpret_cast<void*>(1), 4), "a write that faults is contained");
    g_fault_expected = false;
    VirtualQuery(pages + 4096, &b, sizeof b);
    check(b.Protect == PAGE_READONLY, "and puts the protection back");
    check(!jumppatch::Write(reinterpret_cast<void*>(UINTPTR_MAX - 1), bytes, 4), "a range past the end of memory is refused");
    VirtualFree(pages, 0, MEM_RELEASE);
    check(!jumppatch::AllocNear(pages, SIZE_MAX), "an impossible allocation near a place is refused");
}

// A full registry: Greeneye's own jump, unless Kiln already hooks the function.
void reserve() {
    std::puts("== Kiln's own slots");
    static uint8_t* t;
    t = callee(26);
    g_pad_targets = 512 - 64 - static_cast<uint32_t>(chains().size());  // 64 free: fewer than Kiln's reserve
    gh::Mod full("full");
    check(full.start([](const GreeneyeHost* h) { return D<7>::hook(h, t); }), "a hook with the registry full");
    g_pad_targets = 0;
    check(row("full", Route::OwnJump, t, t, "kept for Kiln"), "Greeneye's own jump", rows("full"));
    check(noted("full", "greeneye: jump in ui.reserve") && run(g_sites[26], want(26) + 1001) == "h", "noted by name and working",
          g_trace);
}
}  // namespace

// Where a crash happened, for hooks.sh to name.
LONG WINAPI report_crash(EXCEPTION_POINTERS* e) {
    static bool once = false;
    if (once || g_fault_expected || e->ExceptionRecord->ExceptionCode == 0x40010006) return EXCEPTION_CONTINUE_SEARCH;
    once = true;
    std::printf("crash %08lx at %p rsp %p rax %p rcx %p\n", e->ExceptionRecord->ExceptionCode,
                e->ExceptionRecord->ExceptionAddress, reinterpret_cast<void*>(e->ContextRecord->Rsp),
                reinterpret_cast<void*>(e->ContextRecord->Rax), reinterpret_cast<void*>(e->ContextRecord->Rcx));
    void* frames[24];
    const USHORT n = CaptureStackBackTrace(0, 24, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) std::printf("frame %p\n", frames[i]);
    std::fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}

int main() {
    AddVectoredExceptionHandler(1, &report_crash);
    g_gf.header.size = sizeof g_gf;
    g_gf.count = &gf_count;
    g_gf.at = &gf_at;
    g_gf.unsubscribe = &gf_unsubscribe;
    g_gf.wrap = &gf_wrap;
    g_gf.wrap_call = &gf_wrap_call;
    g_gf.find_call = &gf_find_call;
    g_hooks.header = {sizeof(KilnHooksApi), KILN_HOOKS_VERSION};
    g_hooks.raw_detour = &t_raw_detour;
    g_hooks.raw_detour_ex = &t_raw_detour_ex;
    g_hooks.last_refusal = &t_last_refusal;
    g_hooks.revoke = &t_revoke;
    g_hooks.stats = &t_stats;
    g_hooks.code_state = &t_code_state;
    g_hooks.open_module = &t_open_module;
    if (!LoadLibraryW(L"hooks_test_dll.dll") || !LoadLibraryW(L"hooks_test_dll2.dll")) return std::puts("FAIL no DLLs"), 1;

    // Kiln's list: the functions come from their calls, so that the list itself names none of them by pointer in the exe.
    listed() = {{"ui.playStateUi", reinterpret_cast<uintptr_t>(callee(1)), kHookable},
                {"chat.chatLogAdd", reinterpret_cast<uintptr_t>(callee(2)), kHookable},
                {"ui.drawHud", reinterpret_cast<uintptr_t>(callee(4)), kHookable},
                {"ui.drawWorld", reinterpret_cast<uintptr_t>(callee(5)), kHookable},
                {"vfx.fxUpdate", reinterpret_cast<uintptr_t>(callee(6)), kHookable},
                {"rules.glideStep", reinterpret_cast<uintptr_t>(callee(7)), KILN_GF_MODE_OBSERVE},
                {"items.areaDeposit", reinterpret_cast<uintptr_t>(callee(10)), 0},
                {"creatureFlight.flyingStep", reinterpret_cast<uintptr_t>(callee(11)), 0},
                {"ui.modeless", reinterpret_cast<uintptr_t>(callee(12)), 0},
                {"players.outsideZoneTick", reinterpret_cast<uintptr_t>(callee(14)), kHookable},
                {"ui.mapMarkerMenu", reinterpret_cast<uintptr_t>(callee(15)), kHookable},
                {"world.shroudClear", reinterpret_cast<uintptr_t>(callee(16)), kHookable},
                {"players.buttonHeld", reinterpret_cast<uintptr_t>(callee(20)), kHookable},
                {"ui.wrapped", reinterpret_cast<uintptr_t>(callee(22)), kHookable},
                {"players.equipmentVisibility", reinterpret_cast<uintptr_t>(callee(24)), kHookable},
                {"ui.reserve", reinterpret_cast<uintptr_t>(callee(26)), 0},
                {"ui.starting", reinterpret_cast<uintptr_t>(callee(27)), kHookable},
                {"ui.named32", reinterpret_cast<uintptr_t>(callee(32)), kHookable},
                {"render.passRecord", reinterpret_cast<uintptr_t>(callee(38)), kHookable},
                {"players.travelRefusal", reinterpret_cast<uintptr_t>(callee(39)), kHookable},
                {"ui.brought", reinterpret_cast<uintptr_t>(callee(46)), kHookable}};
    names::table().read(&g_gf);
    // the calls Kiln names: "ui.caller<N>#call" at site N's, but for the audit's register reader
    for (int n : {32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 58, 59, 61}) {
        Named c{"ui.caller" + std::to_string(n) + "#call", "ui.named32", site_call(n), {}, "", KILN_OK};
        std::memcpy(c.original, c.site, 5);
        if (n == 33) c.name = "players.useInteraction#useEvent";
        if (n == 34) c.callee = "ui.playStateUi";  // the game's call goes elsewhere
        if (n == 35) c.reason = "the call was changed by a Kiln patch";
        if (n == 36 || n == 39) c.refuse = KILN_ERR_UNAVAILABLE;
        if (n == 38) c.callee = "render.passRecord";
        if (n == 39) c.callee = "players.travelRefusal";
        named().push_back(std::move(c));
    }
    static std::vector<names::KilnCall> calls;
    static std::vector<std::string> symbols;
    for (const Named& n : named()) symbols.push_back("sym/" + n.name);
    for (size_t i = 0; i < named().size(); ++i) calls.push_back({named()[i].name.c_str(), symbols[i].c_str()});
    names::table().read_calls(&t_symbol, calls.data(), calls.size());
    g_placer.use({&g_hooks, &g_gf, kgreeneye::wrap::find(&g_gf), &names::table()});

    hot::Init(kGreeneyeClient, L"", true, nullptr, 0);
    static const hot::ChainFns fns{&chain_place, &chain_remove, &chain_kilns};
    hot::SetChain(&fns);
    hot::SetNote(&note);
    hot::g_starting = false;  // every scenario's mods start before the reload watcher would

    listed_functions();
    other_modules();
    three_on_one();
    redirected();
    named_calls();
    sisters::test();
    reload();
    declined();
    own_jump_in_front();
    leaf();
    prologues();
    brought();
    ui_loop();
    while_starting();
    writing();
    hook_list();
    reserve();
    check(g_pointer != nullptr, "game11's pointer stays");
    std::printf("hooks_hot_test: %d passed, %d failed\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail ? 1 : 0;
}
