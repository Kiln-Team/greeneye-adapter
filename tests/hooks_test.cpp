// SPDX-License-Identifier: MIT
// The parts of the hook placement that need no Windows: names of functions and stubs, a mod's own prologue, who calls a
// function, function starts of another DLL, and where a hook goes in a fake Kiln.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "game_functions/players.g.h"
#include "game_functions/render.g.h"
#include "game_functions/visuals.g.h"
#include "game_functions/world.g.h"
#include "kiln/callgraph.h"
#include "kiln/module_start.h"
#include "kiln/names.h"
#include "kiln/place.h"
#include "kiln/same_code.h"
#include "kiln/wrap.h"

using namespace kgreeneye;

static int g_failed = 0, g_checks = 0;
#define CHECK(x) \
    (++g_checks, (x) ? void() : (void)(++g_failed, std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x)))

using Code = std::vector<uint8_t>;
static Code operator+(Code a, const Code& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
static Code le(uint64_t v, int n = 8) {
    Code c;
    for (int i = 0; i < n; ++i) c.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return c;
}

// ---- Kiln's function list ----------------------------------------------------------------------

struct Fn {
    const char* id;
    uintptr_t address;
    uint32_t modes;
    uint32_t state = KILN_GF_STATE_RESOLVED;
};
static std::vector<Fn> g_functions;
static uint32_t KILN_CALL gf_count() { return static_cast<uint32_t>(g_functions.size()); }
static KilnResult KILN_CALL gf_at(uint32_t i, KilnGameFuncInfo* out) {
    const Fn& f = g_functions[i];
    std::snprintf(out->id, sizeof out->id, "%s", f.id);
    out->stable_id = i + 1;
    out->modes = f.modes;
    out->state = f.state;
    out->address = f.address;
    return KILN_OK;
}
static KilnGateFunctionsApi g_gf{};

constexpr uint32_t kHookable = KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_OVERRIDE;

// The "exe" the stub test reads: 64 bytes at 0x1000.
static Code g_exe(64, 0xCC);
static bool exe_read(uintptr_t at, void* out, size_t n) {
    if (at < 0x1000 || at + n > 0x1000 + g_exe.size()) return false;
    std::memcpy(out, g_exe.data() + (at - 0x1000), n);
    return true;
}

static void names_test() {
    g_functions = {{"players.buttonHeld", 0x2000, kHookable},
                   {"ui.folded", 0x3000, 0},
                   {"ui.hooked", 0x3000, KILN_GF_MODE_BEFORE},
                   {"world.unresolved", 0, 0}};
    names::Table t;
    t.read(&g_gf);
    CHECK(t.size() == 2);
    CHECK(t.own(0x2000) && t.own(0x2000)->id == "players.buttonHeld");
    CHECK(t.own(0x3000) && t.own(0x3000)->id == "ui.hooked");
    CHECK(t.address_of("players.buttonHeld") == 0x2000);
    CHECK(t.address_of("ui.folded") == 0x3000);  // the id that lost the address keeps it
    CHECK(t.address_of("world.unresolved") == 0);
    CHECK(t.address_of("nothing") == 0);

    // a stub: nothing but a jump to players.buttonHeld, padded to 16
    const uint8_t stub[] = {0xE9, 0, 0, 0, 0};
    std::memcpy(g_exe.data(), stub, 5);
    const int32_t to = 0x2000 - 0x1005;
    std::memcpy(g_exe.data() + 1, &to, 4);
    CHECK(t.at(0x1000) == nullptr);  // no reader: own names only
    t.set_code(&exe_read);
    CHECK(t.at(0x1000) && t.at(0x1000)->id == "players.buttonHeld");
    CHECK(t.own(0x1000) == nullptr);  // never a place to hook
    CHECK(t.at(0x2000) && t.at(0x2000)->id == "players.buttonHeld");

    // not stubs: more code behind the jump, a jump inside a function, a jump to a place without a name
    g_exe[6] = 0x90;
    CHECK(t.at(0x1000) == nullptr);
    g_exe[6] = 0xCC;
    std::memcpy(g_exe.data() + 17, stub, 5);  // 0x1011: not 16-aligned
    const int32_t to2 = 0x2000 - 0x1016;
    std::memcpy(g_exe.data() + 18, &to2, 4);
    CHECK(t.at(0x1011) == nullptr);
    const int32_t nowhere = 0x4000 - 0x1005;
    std::memcpy(g_exe.data() + 1, &nowhere, 4);
    CHECK(t.at(0x1000) == nullptr);
}

// ---- a mod's own first instructions -------------------------------------------------------------

static bool same(const Code& original, uintptr_t address, const Code& prologue) {
    return same_code(original.data(), address, original.size(), prologue.data(), prologue.size());
}
static Code jmp_abs(uint64_t to) { return Code{0xFF, 0x25, 0, 0, 0, 0} + le(to); }

static void same_code_test() {
    constexpr uintptr_t A = 0x140500000;
    // ItemInfoLookup: mov [rsp+8], ecx; sub rsp, 28h; test ecx, ecx; jz short (Find, Quick Deposit, Auto Loot)
    const Code head = {0x89, 0x4C, 0x24, 0x08, 0x48, 0x83, 0xEC, 0x28, 0x85, 0xC9};
    const Code item = head + Code{0x74, 0x17};
    const uint64_t back = A + 12, taken = A + 12 + 0x17;
    const Code find = head + Code{0x74, 0x0E} + jmp_abs(back) + jmp_abs(taken);
    const Code qd = head + Code{0x75, 0x0E} + jmp_abs(taken);
    CHECK(find.size() == 40 && qd.size() == 26);
    CHECK(same(item, A, find));
    CHECK(same(item, A, qd));
    CHECK(same(item, A, item));  // the function's own bytes
    CHECK(!same(item, A, head + Code{0x74, 0x0E} + jmp_abs(back) + jmp_abs(taken + 1)));
    CHECK(!same(item, A, head + Code{0x74, 0x0E} + jmp_abs(back + 1) + jmp_abs(taken)));
    CHECK(!same(item, A, head + Code{0x75, 0x0E} + jmp_abs(back) + jmp_abs(taken)));
    CHECK(!same(item, A, head + Code{0x74, 0x0E} + jmp_abs(taken)));            // jz not inverted
    CHECK(!same(item, A, head + Code{0x75, 0x0E} + jmp_abs(taken + 16)));
    CHECK(!same(item, A, Code{0x89, 0x4C, 0x24, 0x08, 0x85, 0xC9, 0x75, 0x0E} + jmp_abs(taken)));  // sub rsp missing
    CHECK(!same(item, A, Code(qd.begin(), qd.end() - 1)));
    CHECK(!same(item, A, qd + Code{0x90}));
    const Code early = Code{0x85, 0xC9, 0x74, 0x17, 0x48, 0x83, 0xEC, 0x28};  // the jump is not the last instruction
    CHECK(!same(early, A, Code{0x85, 0xC9, 0x75, 0x0E} + jmp_abs(A + 4 + 0x17) + Code{0x48, 0x83, 0xEC, 0x28}));

    // Find's colour converter: push rbx; sub rsp, 70h; movss xmm0, [rip+x] -> mov rax, imm64; movss xmm0, [rax]
    const Code save = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x70};
    const Code color = save + Code{0xF3, 0x0F, 0x10, 0x05, 0x34, 0x12, 0x00, 0x00};
    const uint64_t value = A + 14 + 0x1234;
    CHECK(same(color, A, save + Code{0x48, 0xB8} + le(value) + Code{0xF3, 0x0F, 0x10, 0x00}));
    CHECK(!same(color, A, save + Code{0x48, 0xB8} + le(value + 4) + Code{0xF3, 0x0F, 0x10, 0x00}));
    CHECK(!same(color, A, save + Code{0x48, 0xB8} + le(value) + Code{0xF3, 0x0F, 0x10, 0x08}));  // into xmm1
    CHECK(!same(color, A, save + Code{0x48, 0xB8} + le(value) + Code{0xF2, 0x0F, 0x10, 0x00}));  // movsd
    CHECK(!same(color, A, save + Code{0x48, 0xB9} + le(value) + Code{0xF3, 0x0F, 0x10, 0x01}));  // through rcx
    CHECK(!same(color, A, save + Code{0x48, 0xB8} + le(value)));                                 // the load is missing
    // the original keeps something in rax before the load: rax is not free
    const Code rax = Code{0x48, 0x8B, 0xC4, 0x48, 0x83, 0xEC, 0x70, 0xF3, 0x0F, 0x10, 0x05, 0x34, 0x12, 0x00, 0x00};
    CHECK(!same(rax, A, Code{0x48, 0x8B, 0xC4, 0x48, 0x83, 0xEC, 0x70, 0x48, 0xB8} + le(A + 15 + 0x1234) +
                            Code{0xF3, 0x0F, 0x10, 0x00}));

    // Auto Loot's text field state: mov [rsp+8], rbx; mov [rsp+10h], rsi; lea r9, [rip+x] -> mov r9, imm64
    const Code two = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};
    const Code field = two + Code{0x4C, 0x8D, 0x0D, 0x00, 0x20, 0x00, 0x00};
    const uint64_t table = A + 17 + 0x2000;
    CHECK(same(field, A, two + Code{0x49, 0xB9} + le(table)));
    CHECK(!same(field, A, two + Code{0x49, 0xB9} + le(table + 8)));
    CHECK(!same(field, A, two + Code{0x49, 0xB8} + le(table)));  // r8
    CHECK(!same(field, A, two + Code{0x48, 0xB9} + le(table)));  // rcx
    CHECK(!same(field, A, Code(two.begin(), two.begin() + 5) + Code{0x49, 0xB9} + le(table)));

    // Continue's StartWorld: ...; mov r9, [rip+x] -> mov r9, imm64; mov r9, [r9]
    const Code start = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x56, 0x48, 0x83, 0xEC, 0x20};
    const Code world = start + Code{0x4C, 0x8B, 0x0D, 0x00, 0x30, 0x00, 0x00};
    const uint64_t slot = A + 17 + 0x3000;
    CHECK(same(world, A, start + Code{0x49, 0xB9} + le(slot) + Code{0x4D, 0x8B, 0x09}));
    CHECK(!same(world, A, start + Code{0x49, 0xB9} + le(slot) + Code{0x4D, 0x8B, 0x01}));  // into r8
    CHECK(!same(world, A, start + Code{0x49, 0xB9} + le(slot)));                           // the load is missing
    CHECK(!same(world, A, start + Code{0x49, 0xB9} + le(slot + 8) + Code{0x4D, 0x8B, 0x09}));

    // position independent instructions that differ by one byte
    const Code plain = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0xCB};
    CHECK(same(plain, A, plain));
    CHECK(!same(plain, A, {0x40, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0xCB}));
    CHECK(!same(plain, A, Code(plain.begin(), plain.end() - 3)));
}

static void length_test() {
    const struct {
        Code code;
        size_t length;
    } cases[] = {
        {{0x55}, 1},
        {{0x40, 0x53}, 2},
        {{0x41, 0x56}, 2},
        {{0x48, 0x83, 0xEC, 0x28}, 4},
        {{0x48, 0x81, 0xEC, 0x98, 0, 0, 0}, 7},
        {{0x89, 0x4C, 0x24, 0x08}, 4},
        {{0x48, 0x89, 0x5C, 0x24, 0x18}, 5},
        {{0x4C, 0x8B, 0xDC}, 3},
        {{0x49, 0x8D, 0xAB, 0x18, 0xFF, 0xFF, 0xFF}, 7},
        {{0x48, 0x8D, 0x81, 0, 0x4F, 0x03, 0}, 7},
        {{0x48, 0x8D, 0x6C, 0x24, 0xD9}, 5},
        {{0x85, 0xC9}, 2},
        {{0x74, 0x17}, 2},
        {{0x0F, 0x84, 1, 2, 3, 4}, 6},
        {{0xF3, 0x0F, 0x10, 0x05, 1, 2, 3, 4}, 8},
        {{0x0F, 0x29, 0x74, 0x24, 0x20}, 5},
        {{0x44, 0x0F, 0x29, 0x44, 0x24, 0x20}, 6},
        {{0x0F, 0xB6, 0xC2}, 3},
        {{0xF6, 0xC1, 0x01}, 3},
        {{0xF7, 0xC1, 1, 0, 0, 0}, 6},
        {{0xF7, 0xD9}, 2},
        {{0x48, 0xC7, 0xC0, 1, 0, 0, 0}, 7},
        {{0x66, 0xC7, 0x01, 0, 0}, 5},
        {{0x48, 0xB8, 1, 2, 3, 4, 5, 6, 7, 8}, 10},
        {{0xB8, 1, 2, 3, 4}, 5},
        {{0xE8, 0, 0, 0, 0}, 5},
        {{0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0}, 9},
        {{0x48, 0x8B, 0x05, 1, 2, 3, 4}, 7},
        {{0x48, 0x83, 0xEC}, 0},       // cut short
        {{0xC4, 0xE2, 0x79, 0x18}, 0},  // VEX: not one it knows
    };
    for (const auto& c : cases) CHECK(instruction_length(c.code.data(), c.code.size()) == c.length);
}

// ---- who names a function -----------------------------------------------------------------------

static void callgraph_test() {
    using callgraph::Bytes;
    constexpr uintptr_t text = 0x140001000, data = 0x140100000, target = 0x140001800, other = 0x140001900;
    auto call = [](uintptr_t at, uintptr_t to, uint8_t op = 0xE8) {
        Code c{op};
        return c + le(static_cast<uint32_t>(to - (at + 5)), 4);
    };
    auto run = [&](const Code& code, const Code& rodata, uintptr_t t = target) {
        const Bytes cs[] = {{text, code.data(), code.size()}};
        const Bytes ds[] = {{data, rodata.data(), rodata.size()}};
        const uintptr_t ts[] = {t, other};
        return callgraph::references(cs, ds, ts)[0];
    };
    const Code pad(16, 0x90), none(16, 0);
    const Code one = call(text, target) + pad;
    auto r = run(one, none);
    CHECK(r.calls == 1 && r.call == text && r.jumps == 0 && r.pointers == 0);
    CHECK(callgraph::only_call(r, text) == nullptr);
    CHECK(callgraph::only_call(r, text + 5) != nullptr);  // the call asked about is not the one found

    const Code two = one + call(text + one.size(), target) + pad;
    CHECK(callgraph::only_call(run(two, none), text) != nullptr);
    const Code tail = one + call(text + one.size(), target, 0xE9) + pad;
    CHECK(callgraph::only_call(run(tail, none), text) != nullptr);
    const Code jcc = one + Code{0x0F, 0x84} + le(static_cast<uint32_t>(target - (text + one.size() + 6)), 4) + pad;
    CHECK(callgraph::only_call(run(jcc, none), text) != nullptr);
    const Code lea = one + Code{0x48, 0x8D, 0x0D} + le(static_cast<uint32_t>(target - (text + one.size() + 7)), 4) + pad;
    CHECK(callgraph::only_call(run(lea, none), text) != nullptr);
    const Code lea_r = one + Code{0x4C, 0x8D, 0x05} + le(static_cast<uint32_t>(target - (text + one.size() + 7)), 4) + pad;
    CHECK(callgraph::only_call(run(lea_r, none), text) != nullptr);
    const Code vtable = Code{1, 2, 3} + le(target) + pad;  // unaligned
    r = run(one, vtable);
    CHECK(r.pointers == 1 && callgraph::only_call(r, text) != nullptr);
    const Code imm = one + Code{0x48, 0xB8} + le(target) + pad;
    CHECK(callgraph::only_call(run(imm, none), text) != nullptr);
    CHECK(callgraph::only_call(run(pad, none), text) != nullptr);  // nothing calls it
    CHECK(run(call(text, other) + pad, none).calls == 0);          // the other target's call is not this one's
    CHECK(run(Code{0xE8, 0x00}, none).calls == 0);                 // cut off at the end

    // short jumps, from before and from behind the function
    auto near_target = [&](size_t at, uint8_t op, uint8_t distance) {
        Code c(0x900, 0x90);
        const Code first = call(text, target);
        std::memcpy(c.data(), first.data(), first.size());
        c[at] = op, c[at + 1] = distance;
        return callgraph::only_call(run(c, none), text);
    };
    CHECK(near_target(0x7E0, 0xEB, 0x1E) != nullptr);
    CHECK(near_target(0x7E0, 0xEB, 0x1D) == nullptr);  // one byte short of it
    CHECK(near_target(0x810, 0x74, 0xEE) != nullptr);
    CHECK(near_target(0x800 - 129, 0x7F, 0x7F) != nullptr);  // as far as they reach
    CHECK(near_target(0x800 + 126, 0xEB, 0x80) != nullptr);
    CHECK(near_target(0x810, 0x90, 0xEE) == nullptr);
    CHECK(run(Code(0x800, 0x90) + Code{0xEB}, none).jumps == 0);  // cut off at the end
}

// ---- function starts of another DLL -------------------------------------------------------------

static void put(Code& image, size_t at, uint64_t v, int n = 4) {
    const Code b = le(v, n);
    std::memcpy(image.data() + at, b.data(), n);
}

static void module_start_test() {
    Code image(0x3000, 0);
    image[0] = 'M';
    image[1] = 'Z';
    put(image, 0x3C, 0x80);
    put(image, 0x80, 0x00004550);
    put(image, 0x84, 0x8664, 2);
    put(image, 0x84 + 16, 240, 2);  // SizeOfOptionalHeader
    const size_t opt = 0x80 + 24;
    put(image, opt, 0x20B, 2);
    put(image, opt + 108, 16);                               // NumberOfRvaAndSizes
    put(image, opt + 112, 0x2000), put(image, opt + 116, 0x200);  // exports
    put(image, opt + 112 + 3 * 8, 0x1000), put(image, opt + 112 + 3 * 8 + 4, 3 * 12);  // exceptions
    const uint32_t entries[][3] = {{0x100, 0x150, 0x1800}, {0x200, 0x250, 0x1810}, {0x300, 0x320, 0x1801}};
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) put(image, 0x1000 + i * 12 + k * 4, entries[i][k]);
    image[0x1800] = 0x01;  // unwind info, version 1
    image[0x1810] = 0x21;  // ... chained
    put(image, 0x2000 + 20, 2);       // NumberOfFunctions
    put(image, 0x2000 + 28, 0x2100);  // AddressOfFunctions
    put(image, 0x2100, 0x400);        // an exported leaf, not in the exception table
    put(image, 0x2104, 0x2050);       // a forwarder: the address is a name inside the export directory
    auto start = [&](uint32_t rva) { return module_function_start(image.data(), image.size(), rva); };
    CHECK(start(0x100));
    CHECK(!start(0x120));
    CHECK(!start(0x200));  // chained: a part of another function
    CHECK(!start(0x300));  // an entry that points at another entry
    CHECK(start(0x400));
    CHECK(!start(0x2050));
    CHECK(!start(0x500));
    CHECK(!start(0x3000));
    put(image, 0x3C, 0x2FF0);  // headers that do not fit
    CHECK(!start(0x100));
    put(image, 0x3C, 0x80);
    put(image, opt + 112 + 3 * 8, 0x2FFC);  // a table that does not fit
    CHECK(!start(0x100));
    CHECK(start(0x400));  // the export still counts
    CHECK(!module_function_start(image.data(), 32, 0x10));
}

// ---- where a hook goes --------------------------------------------------------------------------

struct Laid {
    KilnOwner owner;
    uintptr_t target;
    std::string label;
    int32_t priority;
    uint32_t flags;
    bool wrapper;
    uint32_t stable_id;
};
static std::vector<Laid> g_laid;
static std::vector<KilnHandle> g_revoked, g_unsubscribed;
static KilnResult g_wrap_rc = KILN_OK, g_raw_rc = KILN_OK, g_open_rc = KILN_OK;
static std::map<std::string, uintptr_t> g_loaded;  // DLLs by name and by path
static uint32_t g_targets = 0;

static KilnResult KILN_CALL raw_detour(KilnOwner o, uintptr_t target, const KilnHookOrder* order, void*, void** original,
                                       KilnHandle* out) {
    if (g_raw_rc != KILN_OK) return g_raw_rc;
    g_laid.push_back({o, target, std::string(order->label.ptr, order->label.len), order->priority, order->flags, false, 0});
    *original = reinterpret_cast<void*>(0x1234);
    *out = 100 + g_laid.size();
    return KILN_OK;
}
static KilnResult KILN_CALL wrap_fn(KilnOwner o, uint32_t stable_id, const KilnHookOrder* order, void*, void** original,
                                    KilnHandle* out) {
    if (g_wrap_rc != KILN_OK) return g_wrap_rc;
    g_laid.push_back({o, 0, std::string(order->label.ptr, order->label.len), order->priority, order->flags, true, stable_id});
    *original = reinterpret_cast<void*>(0x5678);
    *out = 200 + g_laid.size();
    return KILN_OK;
}
static KilnResult KILN_CALL revoke(KilnHandle h) { return g_revoked.push_back(h), KILN_OK; }
static KilnResult KILN_CALL unsubscribe(KilnHandle h) { return g_unsubscribed.push_back(h), KILN_OK; }
static KilnResult KILN_CALL stats(KilnHooksStats* st) {
    st->targets = g_targets;
    st->targets_cap = 512;
    return KILN_OK;
}
static KilnResult KILN_CALL open_module(KilnOwner, KilnStr name, KilnHooksModule* out) {
    if (g_open_rc != KILN_OK) return g_open_rc;
    const auto it = g_loaded.find(std::string(name.ptr, name.len));
    if (it == g_loaded.end()) return KILN_ERR_NOT_FOUND;
    out->base = it->second;
    return KILN_OK;
}

static void wrap_test() {
    KilnGateFunctionsApi gf{};
    gf.header.size = sizeof gf;
    CHECK(wrap::find(&gf) == nullptr);
    gf.wrap = &wrap_fn;
    CHECK(wrap::find(&gf) == &wrap_fn);
    gf.header.size = offsetof(KilnGateFunctionsApi, wrap);  // an older Kiln's table
    CHECK(wrap::find(&gf) == nullptr);
    CHECK(wrap::find(nullptr) == nullptr);
}

// ---- Kiln's named calls --------------------------------------------------------------------------

static std::map<std::string, uintptr_t> g_symbols;
static KilnResult KILN_CALL symbol(KilnStr name, uintptr_t* out) {
    const auto it = g_symbols.find(std::string(name.ptr, name.len));
    if (it == g_symbols.end()) return KILN_ERR_NOT_FOUND;
    *out = it->second;
    return KILN_OK;
}
// The calls Kiln lists: in which function (g_functions' index), the name, the symbol of the place.
struct Listed {
    uint32_t in;
    const char *name, *symbol;
};
static std::vector<Listed> g_calls;
static KilnResult KILN_CALL call_at(uint32_t stable_id, uint32_t index, KilnGameCallPointInfo* out) {
    if (out->size < sizeof *out) return KILN_ERR_INVALID_ARGUMENT;
    for (const Listed& c : g_calls)
        if (c.in + 1 == stable_id && !index--) {
            std::snprintf(out->name, sizeof out->name, "%s", c.name);
            std::snprintf(out->symbol, sizeof out->symbol, "%s", c.symbol);
            return KILN_OK;
        }
    return KILN_ERR_NOT_FOUND;
}
struct Point {
    const char* callee;
    const char* reason = "";  // not empty: not available
};
static std::map<std::string, Point> g_points;
static KilnResult g_wrap_call_rc = KILN_OK;
static std::map<std::string, uintptr_t> g_wrapped_at;  // where wrap_call writes for a name; one not in it: where it was asked for
static std::vector<uintptr_t> g_written;
static bool g_states = true;  // code_state answers
static KilnResult KILN_CALL code_state(uintptr_t at, size_t, uint32_t* state, uint64_t* generation) {
    if (!g_states) return KILN_ERR_UNAVAILABLE;
    *state = KILN_CODE_ORIGINAL;
    for (const uintptr_t w : g_written)
        if (w == at) *state = KILN_CODE_MANAGED;
    return *generation = 1, KILN_OK;
}
static KilnResult KILN_CALL find_call(KilnStr name, KilnGameCallPointInfo* out) {
    const auto it = g_points.find(std::string(name.ptr, name.len));
    if (it == g_points.end()) return KILN_ERR_NOT_FOUND;
    out->available = !*it->second.reason;
    std::snprintf(out->callee, sizeof out->callee, "%s", it->second.callee);
    std::snprintf(out->reason, sizeof out->reason, "%s", it->second.reason);
    return KILN_OK;
}
static KilnResult KILN_CALL wrap_call(KilnOwner o, KilnStr name, const KilnHookOrder* order, void*, void** original, KilnHandle* out) {
    if (g_wrap_call_rc != KILN_OK) return g_wrap_call_rc;
    if (const auto it = g_wrapped_at.find(std::string(name.ptr, name.len)); it != g_wrapped_at.end()) g_written.push_back(it->second);
    g_laid.push_back({o, 0, std::string(order->label.ptr, order->label.len), order->priority, order->flags, true, 0});
    *original = reinterpret_cast<void*>(0x9ABC);
    *out = 300 + g_laid.size();
    return KILN_OK;
}

static void call_names_test() {
    g_functions = {{"ui.a", 0x2000, kHookable}, {"ui.none", 0x2100, kHookable}, {"ui.b", 0, 0}};
    g_calls = {{0, "ui.a#one", "s/One"}, {0, "ui.a#gone", "s/Gone"}, {0, "ui.a#two", "s/Two"}, {2, "ui.b#three", "s/Three"},
               {2, "ui.b#old", ""}};  // the last as from a Kiln before 1.0: no symbol
    g_symbols = {{"s/One", 0x4000}, {"s/Two", 0x4010}, {"s/Three", 0x4020}, {"", 0x4030}};
    KilnGateFunctionsApi gf = g_gf;
    names::Table t;
    t.read_calls(&gf, &symbol);
    CHECK(t.calls() == 0);  // a Kiln without call_at
    gf.call_at = &call_at;
    t.read_calls(&gf, nullptr);
    CHECK(t.calls() == 0);
    t.read_calls(nullptr, &symbol);
    CHECK(t.calls() == 0 && !t.call_at(0x4000));
    t.read_calls(&gf, &symbol);
    CHECK(t.calls() == 3);  // one Kiln can't resolve is left out, and the rest of its function is not
    CHECK(t.call_at(0x4000) && !std::strcmp(t.call_at(0x4000), "ui.a#one"));
    CHECK(t.call_at(0x4010) && !std::strcmp(t.call_at(0x4010), "ui.a#two"));
    CHECK(t.call_at(0x4020) && !std::strcmp(t.call_at(0x4020), "ui.b#three"));  // also in a function without an address
    CHECK(!t.call_at(0x4030));
    gf.header.size = offsetof(KilnGateFunctionsApi, call_at);  // an older Kiln's table
    t.read_calls(&gf, &symbol);
    CHECK(t.calls() == 0);
    // no typo: each is a call Kiln names
    namespace kf = kiln::gate::functions;
    const char* const readers[] = {
        kf::players::controlLocomotion::call_glidingCheck::kName, kf::world::actorRotation::call_gliderItem::kName,
        kf::visuals::animationPose::call_poseSubmit::kName,       kf::players::useInteraction::call_useEvent::kName,
        kf::render::viewCulling::call_cameraPixelScale::kName};
    CHECK(std::size(readers) == std::size(place::kRegisterReaders));
    for (size_t i = 0; i < std::size(readers); ++i) CHECK(place::kRegisterReaders[i].call == std::string_view(readers[i]));
}

static void place_call_test() {
    g_functions = {{"ui.callee", 0x2000, kHookable}, {"ui.other", 0x2100, kHookable}, {"ui.folded", 0x2000, 0}};
    g_exe.assign(64, 0xCC);
    g_exe[0] = 0xE9;  // a stub at 0x1000 that jumps to ui.callee
    const int32_t to = 0x2000 - 0x1005;
    std::memcpy(&g_exe[1], &to, 4);
    names::Table t;
    t.read(&g_gf);
    t.set_code(&exe_read);
    g_calls = {{1, "ui.caller#plain", "s/0"}, {1, "ui.caller#folded", "s/1"},  {1, "ui.caller#other", "s/2"},
               {1, "ui.caller#off", "s/3"},   {1, "ui.caller#unknown", "s/4"}, {2, "players.useInteraction#useEvent", "s/5"}};
    g_symbols = {{"s/0", 0x5000}, {"s/1", 0x5010}, {"s/2", 0x5020}, {"s/3", 0x5030}, {"s/4", 0x5040}, {"s/5", 0x5050}};
    g_points = {{"ui.caller#plain", {"ui.callee"}},
                {"ui.caller#folded", {"ui.folded"}},
                {"ui.caller#other", {"ui.other"}},
                {"ui.caller#off", {"ui.callee", "another mod or a Kiln patch changed the call"}},
                {"players.useInteraction#useEvent", {"ui.callee"}}};
    KilnHooksApi hooks{};
    hooks.header.size = sizeof hooks;
    hooks.raw_detour = &raw_detour;
    hooks.revoke = &revoke;
    hooks.code_state = &code_state;
    g_wrapped_at = {{"ui.caller#plain", 0x5000}, {"ui.caller#folded", 0x5010}, {"players.useInteraction#useEvent", 0x5050}};
    KilnGateFunctionsApi gf = g_gf;
    gf.unsubscribe = &unsubscribe;
    gf.wrap = &wrap_fn;
    gf.wrap_call = &wrap_call;
    gf.find_call = &find_call;
    gf.call_at = &call_at;
    t.read_calls(&gf, &symbol);
    CHECK(t.calls() == 6);
    place::Placer placer;
    placer.use({&hooks, &gf, wrap::find(&gf), &t});
    auto at = [&](uintptr_t site, place::Chained* c, const char* mod = "find", uintptr_t callee = 0x2000) {
        place::Spot spot{callee};
        spot.site = site;
        void* original = nullptr;
        return placer.place(7, mod, spot, reinterpret_cast<void*>(0x9999), &original, c);
    };
    auto says = [](const place::Chained& c, const char* part) { return c.why.find(part) != std::string::npos; };
    place::Chained c;

    g_laid.clear();
    CHECK(at(0x5000, &c) == KILN_OK && c.route == record::Route::Call && c.why.empty());
    CHECK(g_laid.size() == 1 && g_laid[0].owner == 7 && g_laid[0].label == "greeneye:find ui.caller#plain" &&
          g_laid[0].priority == 1 && g_laid[0].flags == KILN_HOOK_NEWEST_FIRST);
    const place::Chained wrapped = c;
    CHECK(at(0x5000, &c, "find", 0x1000) == KILN_OK && c.route == record::Route::Call);  // the mod's call goes through a stub
    CHECK(at(0x5010, &c) == KILN_OK && c.route == record::Route::Call);                  // a callee folded with another one

    g_laid.clear();
    CHECK(at(0x5020, &c) != KILN_OK && c.route == record::Route::Refused && says(c, "another function"));
    CHECK(at(0x5000, &c, "find", 0x2100) != KILN_OK && says(c, "another function"));
    CHECK(at(0x5000, &c, "find", 0x2999) != KILN_OK && says(c, "another function"));  // a callee Kiln does not list
    CHECK(at(0x5030, &c) != KILN_OK && says(c, "another mod or a Kiln patch changed the call"));
    CHECK(at(0x5040, &c) != KILN_OK && says(c, "does not know"));
    CHECK(at(0x6000, &c) == KILN_ERR_NOT_FOUND && says(c, "names no call"));
    CHECK(g_laid.empty());

    // a detour that reads the caller's registers goes first; another mod's on the same call does not
    CHECK(at(0x5050, &c, "quick-deposit") == KILN_OK && g_laid.back().priority == INT32_MAX);
    CHECK(at(0x5050, &c, "find") == KILN_OK && g_laid.back().priority == 1);
    CHECK(at(0x5000, &c, "quick-deposit") == KILN_OK && g_laid.back().priority == 1);

    g_laid.clear();
    g_wrap_call_rc = KILN_ERR_UNAVAILABLE;
    CHECK(at(0x5000, &c) == KILN_ERR_UNAVAILABLE && c.route == record::Route::Refused && says(c, "wrap_call refused"));
    g_wrap_call_rc = KILN_ERR_REVOKED;
    CHECK(at(0x5000, &c) == KILN_ERR_REVOKED && says(c, "revoked"));
    g_wrap_call_rc = KILN_OK;
    gf.header.size = offsetof(KilnGateFunctionsApi, wrap_call);  // an older Kiln
    CHECK(at(0x5000, &c) != KILN_OK && says(c, "no wrapper for a single call"));
    gf.header.size = sizeof gf;
    CHECK(g_laid.empty());  // never a hook on the callee instead

    g_unsubscribed.clear();
    g_revoked.clear();
    placer.remove(wrapped);
    CHECK(g_unsubscribed.size() == 1 && g_unsubscribed[0] == wrapped.handle && g_revoked.empty());
    CHECK(!std::strcmp(record::word(record::Route::Call), "named call"));

    // The list of names is older than Kiln: the name is another call of the same function by now. The game's own bytes are
    // still at the mod's call then, so the wrapper goes away again and the caller takes another way.
    g_laid.clear();
    g_written.clear();
    g_unsubscribed.clear();
    g_wrapped_at["ui.caller#plain"] = 0x5110;
    CHECK(at(0x5000, &c) != KILN_OK && c.route == record::Route::Refused && says(c, "is a call at another place"));
    CHECK(g_laid.size() == 1 && g_unsubscribed.size() == 1 && g_unsubscribed[0] == 301 && g_revoked.empty());
    g_unsubscribed.clear();
    g_states = false;  // a Kiln that cannot say is believed
    CHECK(at(0x5000, &c) == KILN_OK && c.route == record::Route::Call && g_unsubscribed.empty());
    g_states = true;
}

static void place_test() {
    g_functions = {{"ui.playStateUi", 0x2000, kHookable},
                   {"items.areaDeposit", 0x2100, 0},
                   {"ui.mapMarkerMenu", 0x2200, KILN_GF_MODE_OBSERVE},
                   {"rules.glideStep", 0x2300, kHookable, KILN_GF_STATE_UNAVAILABLE}};
    names::Table t;
    t.read(&g_gf);
    KilnHooksApi hooks{};
    hooks.header.size = sizeof hooks;
    hooks.raw_detour = &raw_detour;
    hooks.revoke = &revoke;
    hooks.stats = &stats;
    hooks.open_module = &open_module;
    KilnGateFunctionsApi gf{};
    static_cast<KilnGateFunctionsApi&>(gf) = g_gf;
    gf.header.size = sizeof gf;
    gf.unsubscribe = &unsubscribe;
    gf.wrap = &wrap_fn;
    place::Placer placer;
    placer.use({&hooks, &gf, wrap::find(&gf), &t});
    auto hook = [&](uintptr_t target, place::Chained* c, const char* mod = "find", const char* module = nullptr,
                    uintptr_t base = 0, const char* path = nullptr, bool call = false) {
        void* original = nullptr;
        return placer.place(7, mod, {target, module, base, path, call}, reinterpret_cast<void*>(0x9999), &original, c);
    };
    auto whole = [&](uintptr_t target, place::Chained* c) { return hook(target, c, "find", nullptr, 0, nullptr, true); };
    place::Chained c;

    g_laid.clear();
    CHECK(hook(0x2000, &c) == KILN_OK && c.route == record::Route::Wrap && c.why.empty());
    CHECK(g_laid.size() == 1 && g_laid[0].wrapper && g_laid[0].stable_id == 1 && g_laid[0].owner == 7);
    CHECK(g_laid.size() == 1 && g_laid[0].label == "greeneye:find ui.playStateUi" && g_laid[0].priority == 1 &&
          g_laid[0].flags == KILN_HOOK_NEWEST_FIRST);
    const place::Chained wrapped = c;

    g_wrap_rc = KILN_GF_ERR_MODE_DENIED;
    g_laid.clear();
    CHECK(hook(0x2000, &c) == KILN_OK && c.route == record::Route::Link && c.why.find("wrap") != std::string::npos);
    CHECK(g_laid.size() == 1 && !g_laid[0].wrapper && g_laid[0].label == "greeneye:find ui.playStateUi");
    const place::Chained linked = c;
    // a hook that stands for the function's only call runs before every hook at the function's start, as the call does
    CHECK(whole(0x2000, &c) == KILN_OK && c.route == record::Route::Link && g_laid.back().priority == 2 &&
          g_laid.back().flags == KILN_HOOK_NEWEST_FIRST);
    g_wrap_rc = KILN_OK;
    CHECK(whole(0x2000, &c) == KILN_OK && c.route == record::Route::Wrap && g_laid.back().priority == 2);
    g_wrap_rc = KILN_ERR_REVOKED;
    g_laid.clear();
    CHECK(hook(0x2000, &c) == KILN_ERR_REVOKED && c.route == record::Route::Refused && g_laid.empty());
    g_wrap_rc = KILN_OK;

    CHECK(hook(0x2100, &c) == KILN_OK && c.route == record::Route::Link && !c.why.empty());  // no before/after/override
    CHECK(hook(0x2200, &c) == KILN_OK && c.route == record::Route::Link && !c.why.empty());
    CHECK(hook(0x2300, &c) == KILN_OK && c.route == record::Route::Link && !c.why.empty());  // not offered on this build
    CHECK(hook(0x2999, &c, "") == KILN_OK && c.route == record::Route::Link && c.why.find("lists no") != std::string::npos);
    CHECK(!g_laid.empty() && g_laid.back().label == "greeneye:loader");
    g_raw_rc = KILN_ERR_UNAVAILABLE;
    CHECK(hook(0x2999, &c) == KILN_ERR_UNAVAILABLE && c.route == record::Route::Refused && !c.why.empty());
    g_raw_rc = KILN_OK;

    g_targets = 512 - place::kChainReserve;  // the slots left are Kiln's own
    CHECK(hook(0x2999, &c) != KILN_OK && !c.why.empty());
    CHECK(hook(0x2000, &c) != KILN_OK);  // a wrap takes a slot too
    g_targets = 0;

    g_laid.clear();
    const char* const system = "C:\\Windows\\System32\\xinput1_4.dll";
    const char* const proxy = "C:\\Games\\xinput1_4.dll";
    CHECK(hook(0x7001000, &c, "find", "xinput1_4.dll", 0x7000000, system) != KILN_OK && !c.why.empty());  // not loaded yet
    g_loaded = {{"xinput1_4.dll", 0x7000000}, {system, 0x7000000}, {proxy, 0x8000000}};
    CHECK(hook(0x7001000, &c, "find", "xinput1_4.dll", 0x7000000, system) == KILN_OK && c.route == record::Route::Foreign);
    CHECK(hook(0x7002000, &c, "air-time", "xinput1_4.dll", 0x7000000, system) == KILN_OK);
    CHECK(g_laid.size() == 2 && !g_laid[0].wrapper && g_laid[0].label == "greeneye:find" && g_laid[0].priority == 1);
    const place::Chained foreign = c;
    CHECK(hook(0x8001000, &c, "find", "xinput1_4.dll", 0x8000000, proxy) == KILN_OK);  // another DLL of that name
    CHECK(hook(0x7001000, &c, "find", "xinput1_4.dll", 0x7000000, "\\\\?\\elsewhere") == KILN_OK);  // a path Kiln does not find
    CHECK(hook(0x8001000, &c, "find", "xinput1_4.dll", 0x8000000, "\\\\?\\elsewhere") != KILN_OK && !c.why.empty());  // its name is another DLL's
    g_open_rc = KILN_ERR_UNAVAILABLE;
    CHECK(hook(0x7001000, &c, "find", "xinput1_4.dll", 0x7000000, system) != KILN_OK && !c.why.empty());
    g_open_rc = KILN_OK;
    CHECK(hook(0x7001000, &c, "find", "xinput1_4.dll", 0x7000000, system) == KILN_OK);  // no refusal is remembered
    hooks.header.size = offsetof(KilnHooksApi, open_module);  // an older Kiln
    CHECK(hook(0x7001000, &c, "find", "xinput1_4.dll", 0x7000000, system) != KILN_OK && !c.why.empty());
    hooks.header.size = sizeof hooks;

    g_revoked.clear();
    g_unsubscribed.clear();
    placer.remove(wrapped);
    placer.remove(linked);
    placer.remove(foreign);
    CHECK(g_unsubscribed.size() == 1 && g_unsubscribed[0] == wrapped.handle);
    CHECK(g_revoked.size() == 2 && g_revoked[0] == linked.handle && g_revoked[1] == foreign.handle);

    // without a wrap in Kiln every listed function takes a link
    placer.use({&hooks, &gf, nullptr, &t});
    CHECK(hook(0x2000, &c) == KILN_OK && c.route == record::Route::Link && c.why.find("no wrap") != std::string::npos);

    CHECK(place::whole_reason(t, 0x2100) == nullptr);  // listed and read
    CHECK(place::whole_reason(t, 0x2200) == nullptr);
    CHECK(place::whole_reason(t, 0x2000) != nullptr);  // listed, not on the list
    CHECK(place::whole_reason(t, 0x2999) != nullptr);  // not listed
}

void prologue_reason_test() {
    const uintptr_t lo = 0x7ff600000000, hi = lo + 0x100000;  // the mod's DLL
    auto why = [&](const Code& code) {
        const char* w = prologue_reason(code.data(), code.size(), lo, hi);
        return std::string(w ? w : "");
    };
    auto says = [&](const Code& code, const char* what) { return why(code).find(what) != std::string::npos; };
    const Code jump{0xFF, 0x25, 0, 0, 0, 0};  // jmp [rip+0], the address behind it
    CHECK(why({0x53, 0x48, 0x8B, 0xD9, 0x48, 0x89, 0xD6}).empty());
    CHECK(why(Code{0x53} + jump + le(0x140001234)).empty());
    CHECK(says(Code{0x48, 0xB8} + le(lo + 16), "its own DLL"));
    CHECK(says(jump + le(hi - 1), "its own DLL"));
    CHECK(why({0x75, 1, 0x90, 0x90}).empty());                                   // a short jump inside the bytes
    CHECK(says(Code{0x75, 14} + jump + le(0x140001234), "reach out"));           // to just past them
    CHECK(says({0xEB, 0xF0}, "reach out"));                                      // and before them
    CHECK(says({0x48, 0x8B, 0x05, 0x00, 0x01, 0, 0}, "reach out"));              // a read beside them
    CHECK(says({0xE8, 0x00, 0x10, 0, 0}, "reach out"));                          // a relative call
    CHECK(says({0x0F, 0x84, 0x00, 0x10, 0, 0}, "reach out"));                    // a near conditional jump
    CHECK(says({0x53, 0x0F, 0x05}, "not all of them known"));
    CHECK(says(Code(129, 0x90), "too many"));                                    // longer than Kiln takes

    // What is an instruction is what runs, not what stands in a row: bytes of data can look like the start of an instruction
    // that hides the next one.
    const Code away{0xE8, 0x00, 0x10, 0, 0};  // a call that leaves the bytes
    CHECK(says(Code{0xEB, 2, 0x48, 0xB8} + away + Code{0x90, 0x90, 0x90}, "reach out"));  // behind two bytes of data
    CHECK(says(Code{0xEB, 1, 0xB8} + away + Code{0xC0}, "reach out"));                    // a jump into an instruction
    CHECK(says(Code{0x75, 1, 0xB8} + away + Code{0xC0}, "reach out"));                    // that both ways lead to
    CHECK(why(Code{0xEB, 1, 0x06, 0x90}).empty());                                        // data nobody runs, whatever it is
    const Code call{0xFF, 0x15, 2, 0, 0, 0, 0xEB, 8};  // call [rip+2]; jmp over the address
    CHECK(why(call + le(0x140001234) + Code{0x90}).empty());
    CHECK(says(call + le(0x140001234) + away, "reach out"));
    CHECK(says(Code{0xFF, 0x15, 0, 0, 0, 0} + le(0x140001234), "not all of them known"));  // comes back into the address
    CHECK(says(Code{0xEB, 0} + jump + Code{1, 2, 3, 4}, "reach out"));                     // an address cut short
    // a read or a write beside a jump's address: how many bytes it takes is not known, and Kiln's copy may not be writable
    CHECK(says(Code{0xF3, 0x0F, 0x10, 0x05, 2, 0, 0, 0, 0xEB, 4, 0, 0, 0x80, 0x3F, 0x90}, "reads or writes among"));
    CHECK(says(Code{0x89, 0x05, 2, 0, 0, 0, 0xEB, 4, 0, 0, 0, 0, 0x90}, "reads or writes among"));
    CHECK(why({0x90, 0x75, 0xFD}).empty());  // a jump back inside the bytes ends the search too
}

int main() {
    g_gf.header.size = sizeof g_gf;
    g_gf.count = &gf_count;
    g_gf.at = &gf_at;
    names_test();
    same_code_test();
    length_test();
    callgraph_test();
    module_start_test();
    wrap_test();
    place_test();
    call_names_test();
    place_call_test();
    prologue_reason_test();
    std::printf("hooks_test: %d of %d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed ? 1 : 0;
}
