// SPDX-License-Identifier: MIT
// gate: binder hooks (Greeneye's hook owner: hook sites, D7; the jumps it writes are told to plugin.cpp, which records them as greeneye:<id> raw entries)
// gate: raw-function dynamic Greeneye mod detour bridge wired into kiln.gate.functions overlap map
// Ported from Greeneye Loader 1.2.2 src/hot.cpp (MIT, Copyright (c) 2026 Greeneye0; licenses/GreeneyeLoader-LICENSE.txt),
// github.com/Greeneye0/greeneye-loader-enshrouded commit 4b13108, with 1.2.4's host loader name and hook list (commit
// 9427de3). Changes for Kiln: logging through Kiln (one log
// tag per mod), mod folders from Kiln profiles as well as greeneye/, an extra safe point on Kiln's client-world tick,
// and status queries for kiln/state/greeneye.json. Kiln additionally hardens loading, staging, leases and reads.
//
// The loader owns every hook of every mod (API 2 of common/greeneye.h), so a mod can be replaced
// while the game or the dedicated server runs. Ported from Find's development loader
// (FindMod/loader/main.cpp, HOTLOADING.md), extended to several mods.
//
// Hooks: a mod calls host->hook / host->redirectCall while it starts. The loader patches the
// target once, to jump to a small thunk (one jump through an aligned pointer), and points
// the thunk at the mod's detour. A reload starts the new generation of the mod against the same
// targets and then swaps every thunk of that mod at once (an aligned pointer store). Patched
// bytes stay as they are. Another mod's jump already at a target (our mods' "mov rax, imm64;
// jmp rax", Creative Mode's safetyhook "jmp rel32" / "jmp [rip+x]", or one of our own slots) is
// chained, never overwritten.
//
// New hook sites on a reload: a place no earlier generation hooked gets its slot, thunk,
// trampoline and patch bytes while the new generation starts, but nothing is written yet
// ("staged"). If the generation does not start, the staged slots are dropped. If it starts, the
// swap writes them: every other thread of the process is suspended, and if none stands inside a
// byte range about to change, the patches are written before the threads resume. Otherwise the
// threads resume and the swap waits for the next safe point (the old generation stays active);
// after kCommitTries safe points the reload fails. While threads are suspended the loader
// allocates nothing, logs nothing and takes no lock, since a suspended thread may hold one.
//
// Leases: every detour enters its mod's gate (shared, nestable per thread) and leaves when done.
// A swap takes that one mod's gate exclusively, only when no thread is inside that mod and the
// swapping thread holds none of its leases, so no code of the mod runs while its generation
// changes. A thread inside another mod (a render hook that runs most of the frame) never holds a
// reload up. Nobody ever waits for exclusive access, so a nested shared acquire cannot deadlock.
// A reload that waits longer than kWaitReport says in hotload.status what it waits for.
//
// Kiln's hooks (kiln/place.h): a hook at the start of a function does not write a jump of its own when Kiln takes it (SetChain,
// ChainHook). On a function Kiln lists it is a wrapper (kiln.gate.functions wrap), else a raw link in kiln.hooks' chain, also
// for a function of another DLL: the slot's thunk is the hook's entry (priority 1, newest first, as every hosted engine's mod
// links), and the thunk's destination is first the hook's own continuation, so it only passes through until Swap stores the
// detour. Kiln's links on the same function then see the game's caller(), not the mod's detour.
// A redirected call Kiln names is a wrapper on that one call (wrap_call, NamedCall): it still runs before everything at the
// function's start, and the few detours that read registers of the calling function go in front of every other wrapper there
// (place.h kRegisterReaders). Else one whose function is on kWhole and has no other caller is a hook on the function
// (WholeCall), with priority 2: its detour ran at the call, before anything at the function's start. Any other redirected call
// stays a call patch, and so does one on top of a call patch of ours (the newest runs first). A mod's prologue that does more
// than move the game's instructions (kiln/same_code.h) is handed to Kiln to run behind its chain (raw_detour_ex). A place
// inside a function, a prologue that cannot run from anywhere or that Kiln refuses, a function Kiln takes no hook on and one
// with an own jump in front of Kiln's (OwnJumpInFront) keep Greeneye's own jump. Every place a generation got when it became
// active is recorded (record.h) with its route and, when a better one was not taken, why.
//
// Reloads (only with greeneye\hotreload.enable): mods load from shadow copies in
// greeneye\<id>\.hot\, so a build can replace greeneye\<id>\<dll> while the game runs. A watcher
// thread picks up greeneye\<id>\reload, loads the new copy (outside the gate: LoadLibrary takes
// the loader lock) and leaves it pending. At the next safe point (game: the end of the UI frame,
// or a mod's host->poll; dedicated server: the watcher itself), the old generation prepares
// until ready, the new one starts, and the thunks swap; if the new one does not start, the old
// one resumes. greeneye\<id>\hotload.status says how it went. No generation is ever unloaded.
//
// Kiln (bugs-1206, owner go 12-06): a generation that reached Kiln through kiln_greeneye_bridge has a Kiln owner of its
// own (bridge.h). When the generation stops for good (its successor's swap committed, or its start was declined: the mod
// does not run) Swap/Decline queue it, and the next of the loader's own safe points retires it after every lock is
// released: the bridge refuses its token, its kiln.hooks hooks go, and its owner is revoked on Kiln's tick where Kiln runs
// mods (the server world's tick thread; on a client without a server world, the client world's step on the main thread, as
// Kiln.Host does: bridge.h release), and its ticks, UI, markers, ... go with it (kiln_api.h: owner_revoke on the tick
// thread or before the first tick). Those points: the start in
// on_ready (a failed first start: before the first tick, so the owner goes at once), the end of the UI frame and Kiln's
// client-world step (client), the reload watcher (dedicated server); never a mod's own host->poll, which may run inside a
// Kiln callback of the very generation it retires. The Gate sub-owner the hook sites' jumps are recorded under
// (plugin.cpp) is the mod's for the life of the process, as the jumps are.
#include <windows.h>
#include <intrin.h>
#include <share.h>
#include <tlhelp32.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <mutex>
#include <chrono>
#include <cctype>

#include "../compat/compat.h"
#include <utility>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <greeneye/jumppatch.h>

#include "bridge.h"
#include "greeneye_internal.h"
#include "../imports/hook.h"
#include "../input/pad.h"
#include "kiln/callgraph.h"
#include "kiln/module_start.h"
#include "kiln/names.h"
#include "kiln/same_code.h"
#include "original_code.h"
#include "record.h"
#include "rare_byte.h"
#include "start_notes.h"

extern "C" unsigned long _tls_index; // Windows loader's index of this module's static TLS

using kgreeneye::Log;
using kgreeneye::Narrow;
namespace place = kgreeneye::place;
namespace record = kgreeneye::record;

namespace hot {
namespace {

struct Mod;
NoteFn g_note = nullptr;  // SetNote (G5b)

struct Generation {
    Mod* mod = nullptr;
    unsigned number = 0;
    HMODULE module = nullptr;
    GreeneyeHost host{};
    const GreeneyeHot* api = nullptr;
    GreeneyeHot hotApi{};
    ULONGLONG begin = 0; // when it started
    StartNotes notes;    // its finds and reads while it started (start_notes.h)
    bool declined = false; // GreeneyeModStart returned false by itself: no fault, every hook taken
};

struct Mod {
    ModInfo info;
    std::vector<std::unique_ptr<Generation>> generations; // all retained, never unloaded
    std::atomic<Generation*> active{nullptr};
    Generation* pending = nullptr; // guarded by g_pendingLock
    bool preparing = false;
    bool started = false;          // the first generation ran (new hook sites are staged from now on)
    unsigned serial = 0;
    SRWLOCK gate = SRWLOCK_INIT;   // shared: a thread is inside this mod; exclusive: a swap
    ULONGLONG waitSince = 0;       // when the pending generation first had to wait
    const char* waitReason = nullptr;
    bool waitReported = false;
};

// One patched place, owned by one mod.
struct Slot {
    Mod* owner = nullptr;
    uint8_t* target = nullptr;
    size_t length = 0;
    uint8_t saved[32] = {}; // the bytes before this slot patched them
    bool call = false;      // a redirected "call rel32", not a function start
    uint8_t* thunk = nullptr;
    void* base = nullptr;   // what to call on: trampoline, previous jump target or callee
    Slot* firstCall = nullptr; // redirects of one callee share the first slot's original (CallThunk)
    size_t choice = 0;         // index of this slot's own continuation
    void* pending = nullptr;
    Generation* boundBy = nullptr; // the generation that last bound it (one mod may hook a place twice)
    // The patch: write[0, writeLength) goes to writeAt. None for a second hook of a staged place.
    bool passing = false;          // the last successful swap left this slot pointing past the mod
    bool staged = false;           // prepared by a reload generation, not written yet
    uint8_t* writeAt = nullptr;
    uint8_t write[32] = {};
    uint8_t beforeWrite[32] = {};
    size_t writeLength = 0;
    uint8_t* lead = nullptr;       // the thunk the patch jumps to
    uint8_t* leadsTo = nullptr;    // where the patch keeps lead (in write or stub; not for a call)
    uint8_t* trampoline = nullptr;
    uint8_t* stub = nullptr;       // "jmp [rip+0]; lead" near a chained "jmp rel32"
    bool chained = false;          // one of Kiln's hooks (ChainHook): thunk is its entry; nothing is patched (writeLength 0)
    bool behindKiln = false;       // what `saved` holds differs from the exe file only by hooks and patches of Kiln's
    place::Chained link;           // that hook
    // For the record and the Gate's note:
    std::string why;               // why this route and no better one
    uint8_t* reached = nullptr;    // the function reached here: the target, or what the call calls; null: not one
    std::string module, modulePath; // the other DLL the target is in: file name and full path
    std::string source;            // the words of the note on Greeneye's own patch here
    int padSlot = -1;              // src/input/pad.h: >= 0 when this XInput hook is wrapped for capture
    void* padNext = nullptr;       // the original wrapper handed to the mod (AdapterOriginal<padSlot>)
    void* padPending = nullptr;    // the mod's own detour waiting for Swap (null: reload dropped the hook)
};

int g_side = 0;
bool g_hotReload = false;
std::wstring g_gameDir;
SRWLOCK g_pollLock = SRWLOCK_INIT;  // one Poll at a time (the UI frame and a mod's host->poll)
SRWLOCK g_slotsLock = SRWLOCK_INIT; // g_slots changing (a reload) vs. host->read from any thread
// This thread's leases, innermost last (leases are scoped, so they end in order). A mod's gate is
// taken by its outermost lease on the thread only.
constexpr unsigned kMaxNest = 64;
thread_local Mod* t_leases[kMaxNest];
thread_local unsigned t_depth = 0, t_overflow = 0;
thread_local Mod* t_swapping = nullptr; // this thread already owns the exclusive gate for these callbacks
constexpr ULONGLONG kWaitReport = 10000; // ms before a waiting reload says why in hotload.status
CRITICAL_SECTION g_pendingLock;
CRITICAL_SECTION g_keepLock;
std::vector<std::unique_ptr<Slot>> g_slots;      // in creation order
std::vector<std::unique_ptr<Mod>> g_mods;
thread_local Generation* g_staging = nullptr;                // the generation starting right now
thread_local bool g_stagingFailed = false;
Generation* g_committing = nullptr;             // started; its new hook sites wait to be written
unsigned g_commitTries = 0;
std::string g_unopenedNote;                     // WriteStaged: threads it could not open, for Commit to log
constexpr unsigned kCommitTries = 100;          // safe points to wait for them, then the reload fails
std::map<std::string, void*> g_keep;
std::atomic<bool> g_initialized{false}, g_starting{true}, g_stopping{false};
HANDLE g_watcherStop = nullptr;
std::vector<std::unique_ptr<Slot>> g_retiredSlots; // mod threads may retain returned trampolines after failed starts
kgreeneye::bridge::Tokens g_tokens;             // every mod generation's GreeneyeHost.token (kiln_greeneye_bridge)
kgreeneye::bridge::Retiring g_retiring;         // generations whose own Kiln owner goes at the next safe point (RetireDue)
const ChainFns* g_chain = nullptr;              // SetChain: how a hook becomes a link in Kiln's chain, null: Greeneye's own jumps
RevokeFn g_revoke = nullptr;                    // SetRevoke: how plugin.cpp revokes a retired generation's owner
RetryFn g_retry = nullptr;                      // SetRetry: plugin.cpp's main-menu revokes (greeneye-run-idle)

// --- leases ---------------------------------------------------------------------------------

bool Holds(const Mod* mod)
{
    for (unsigned i = 0; i < t_depth; ++i)
        if (t_leases[i] == mod)
            return true;
    return false;
}

bool Enter(void* token)
{
    auto* g = static_cast<Generation*>(token);
    Mod* mod = g ? g->mod : nullptr;
    if (t_depth == kMaxNest) {
        ++t_overflow; // absurdly deep: the detour calls straight on, untouched by any swap
        return false;
    }
    // The swapping thread already owns this gate exclusively while starting the new generation.
    // Its lease is inactive, just as at the initial start, and must not recursively acquire the gate.
    if (g == g_staging || mod == t_swapping)
        mod = nullptr;
    if (mod && !Holds(mod))
        AcquireSRWLockShared(&mod->gate);
    t_leases[t_depth++] = mod;
    return mod && mod->active.load() == g;
}

void Leave()
{
    if (t_overflow) {
        --t_overflow;
        return;
    }
    if (!t_depth)
        return;
    Mod* mod = t_leases[--t_depth];
    if (mod && !Holds(mod))
        ReleaseSRWLockShared(&mod->gate);
}

// --- the code as it was before our hooks ----------------------------------------------------

bool Span(const void* p, size_t n)
{
    return p && n <= (std::numeric_limits<uintptr_t>::max)() - reinterpret_cast<uintptr_t>(p);
}

bool Copy(void* out, const void* p, size_t n)
{
    if (!n) return true;
    if (!Span(p, n) || !Span(out, n)) return false;
    __try {
        jumppatch::CopyBytes(out, p, n); // a real call: clang-cl's __try only sees faults inside calls
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The live bytes at p with every Greeneye slot's patch laid back; false when they cannot be read.
bool ReadLive(const void* p, void* out, size_t n)
{
    if (!n || !Span(p, n) || !Span(out, n)) return false;
    AcquireSRWLockShared(&g_slotsLock);
    const bool copied = Copy(out, p, n);
    if (copied) {
        // Restore the actual patch operands, including a RIP-indirect jump's pointer outside target's prologue.
        const auto at = reinterpret_cast<uintptr_t>(p);
        for (auto it = g_slots.rbegin(); it != g_slots.rend(); ++it) {
            const Slot& s = **it;
            if (s.staged || !s.writeLength) continue;
            const auto a = reinterpret_cast<uintptr_t>(s.writeAt);
            const uintptr_t lo = (std::max)(at, a), hi = (std::min)(at + n, a + s.writeLength);
            if (lo < hi)
                Copy(static_cast<uint8_t*>(out) + (lo - at), s.beforeWrite + (lo - a), hi - lo);
        }
    }
    ReleaseSRWLockShared(&g_slotsLock);
    return copied;
}

// The pointer a "jmp [rip+x]" jumps through, read under a fault guard.
bool ReadPointer(uintptr_t at, uintptr_t* target)
{
    return Copy(target, reinterpret_cast<const void*>(at), sizeof(*target));
}

// The loaded exe image: where it starts and its SizeOfImage ("outside the image" for the hook forms).
bool ImageSpan(uintptr_t& base, size_t& size)
{
    auto* image = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(image + reinterpret_cast<IMAGE_DOS_HEADER*>(image)->e_lfanew);
    base = reinterpret_cast<uintptr_t>(image);
    size = nt->OptionalHeader.SizeOfImage;
    return true;
}

bool TextSection(uint8_t*& start, size_t& size)
{
    auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".text", 5) == 0) {
            start = base + sec->VirtualAddress;
            size = sec->Misc.VirtualSize;
            return true;
        }
    }
    return false;
}

bool ReadOriginalCode(std::vector<uint8_t>& out, std::string& why)
{
    std::wstring path(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!n || n >= path.size()) return why = "cannot find the exe file", false;
    path.resize(n);
    struct FileView {
        HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr;
        const uint8_t* bytes = nullptr;
        ~FileView() {
            if (bytes) UnmapViewOfFile(bytes);
            if (mapping) CloseHandle(mapping);
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        }
    } view;
    view.file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (view.file == INVALID_HANDLE_VALUE) return why = "cannot open the exe file", false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(view.file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024ll * 1024 * 1024)
        return why = "invalid exe file size", false;
    view.mapping = CreateFileMappingW(view.file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (view.mapping) view.bytes = static_cast<const uint8_t*>(MapViewOfFile(view.mapping, FILE_MAP_READ, 0, 0, 0));
    if (!view.bytes) return why = "cannot map the exe file", false;
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    uint8_t* text = nullptr;
    size_t textSize = 0;
    if (!TextSection(text, textSize)) return why = "no loaded code section", false;
    const code::Identity id{reinterpret_cast<uintptr_t>(base), nt->FileHeader.TimeDateStamp,
        nt->OptionalHeader.SizeOfImage, static_cast<uint32_t>(text - base), textSize};
    return code::OriginalText(view.bytes, static_cast<size_t>(size.QuadPart), id, text, out, why, &ReadPointer);
}

// The notes of the generation starting on this thread (on first start or reload), else null.
StartNotes* CurrentNotes()
{
    return g_staging ? &g_staging->notes : nullptr;
}

// Kiln's verified view of the exe file's code (kiln.hooks read_original), set by the plugin before the mods start.
bool (*g_kilnCode)(uintptr_t at, void* out, size_t n) = nullptr;
size_t g_kilnCodeChunk = 0;

bool ReadKilnCode(std::vector<uint8_t>& out, std::string& why)
{
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    uint8_t* text = nullptr;
    size_t textSize = 0;
    if (!TextSection(text, textSize)) return why = "no loaded code section", false;
    const code::Identity id{reinterpret_cast<uintptr_t>(base), nt->FileHeader.TimeDateStamp,
        nt->OptionalHeader.SizeOfImage, static_cast<uint32_t>(text - base), textSize};
    return code::OriginalTextFrom(g_kilnCode, g_kilnCodeChunk, id, text, out, why, &ReadPointer);
}

#include "find_code.h"

// --- hooks ------------------------------------------------------------------------------------

// Kiln writes the continuation here before the entry is reachable. Swap replaces just this
// aligned pointer. The longer entry for redirected calls ends at the same cell.
constexpr size_t kDestination = 32;
constexpr size_t kOriginal = 48;
constexpr size_t kThunkBytes = kOriginal + 40;

void** Destination(const Slot& s) { return reinterpret_cast<void**>(s.thunk + kDestination); }
void* Original(const Slot& s) { return s.firstCall ? s.firstCall->thunk + kOriginal : s.base; }

// A mod may keep just one answer for all calls of the same function. Give it the same
// callable from the first redirect on. On entry remember which continuation to take in
// this thread. A nested call of a sister site can leave its choice behind: the callee is
// the same, but a wrapper on only one of the calls can then be missed or run instead.
// No call, stack use or register save in front of a detour that reads its caller's registers.
//
// Offsets are in bytes from the first continuation. Zero-initialized TLS therefore also
// works for a mod thread that calls the original without ever entering a detour. Indices
// are never reused, even after a declined start (its threads can keep the original).
constexpr size_t kChoices = 4096;
void* g_choices[kChoices]{};
thread_local uint32_t t_choice[kChoices]{};
size_t g_choiceCount = 0; // starts are serialized

bool GroupCall(Slot& s)
{
    if (!s.reached) return true;
    Slot* first = &s;
    for (const auto& other : g_slots) {
        if (other->owner != s.owner || !other->call || other->reached != s.reached) continue;
        // Redirecting the very same call again chains onto the earlier redirect. Sharing
        // its original would send the earlier detour back into itself.
        if (other->target == s.target) return true;
        if (other->firstCall) first = other->firstCall;
    }
    // A different original at the limit can silently disable part of a mod.
    if (g_choiceCount == kChoices) return false;
    s.firstCall = first;
    s.choice = g_choiceCount++;
    return true;
}

// The two snippets use only rax. Access static TLS exactly as clang-cl does on Windows x64:
// gs:[58h] is the TLS vector, indexed by the loader. Take the offset within our own block
// from the linked variable, so this works in the DLL as well as in the test executable.
void CallThunk(uint8_t* t, const Slot& s)
{
    // Wait until the thunk is needed. An earlier copy of the callee in the host image
    // counts as a stored pointer in WholeCall's search when the host is the executable.
    g_choices[s.choice] = s.reached; // safe even if a staged Kiln entry is reached during placement
    const size_t first = s.firstCall->choice;
    const auto* blocks = reinterpret_cast<const uintptr_t*>(__readgsqword(0x58));
    const uint32_t module = _tls_index * sizeof(void*);
    const auto offset = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&t_choice[first]) - blocks[_tls_index]);
    const auto choice = static_cast<uint32_t>((s.choice - first) * sizeof(void*));
    const uint8_t tls[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0,  // mov rax, gs:[58h]
                           0x48, 0x8B, 0x80};                           // mov rax, [rax+module]
    const uint8_t entry[] = {0xC7, 0x80, 0, 0, 0, 0, 0, 0, 0, 0,        // mov dword [rax+offset], choice
                             0xFF, 0x25, 0, 0, 0, 0};                   // jmp [rip] (destination)
    memcpy(t, tls, sizeof tls);
    memcpy(t + 12, &module, 4);
    memcpy(t + 16, entry, sizeof entry);
    memcpy(t + 18, &offset, 4);
    memcpy(t + 22, &choice, 4);
    if (s.firstCall != &s) return;

    uint8_t* original = t + kOriginal;
    const uint8_t tail[] = {0x8B, 0x80, 0, 0, 0, 0,                     // mov eax, [rax+offset]
                            0x48, 0x03, 0x05, 3, 0, 0, 0,              // add rax, [rip+3] (first cell)
                            0xFF, 0x20};                                // jmp [rax]
    void** cells = &g_choices[first];
    memcpy(original, t, 16);
    memcpy(original + 16, tail, sizeof tail);
    memcpy(original + 18, &offset, 4);
    memcpy(original + 32, &cells, sizeof cells);
}

uint8_t* NewThunk(void* destination, const uint8_t* near_, const Slot* slot = nullptr)
{
    auto* t = near_ ? jumppatch::AllocNear(near_, kThunkBytes)
                    : static_cast<uint8_t*>(VirtualAlloc(nullptr, kThunkBytes, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!t) return nullptr;
    if (slot && slot->firstCall) {
        CallThunk(t, *slot);
    } else {
        t[0] = 0xFF;
        t[1] = 0x25;
        int32_t displacement = kDestination - 6;
        memcpy(t + 2, &displacement, 4);
    }
    memcpy(t + kDestination, &destination, sizeof destination);
    FlushInstructionCache(GetCurrentProcess(), t, kThunkBytes);
    return t;
}

// The mod's next slot at target not yet bound by generation g: a mod may hook the same place
// twice (Auto Loot's chat line for its window and for /loot), each in order, every generation.
Slot* OwnSlot(Generation* g, uint8_t* target)
{
    for (auto& s : g_slots)
        if (s->owner == g->mod && s->target == target && s->boundBy != g)
            return s.get();
    return nullptr;
}

// Frees what a slot allocated (a staged slot that is dropped, or one that failed to prepare).
void FreeSlot(Slot& s)
{
    if (s.padSlot >= 0 && kgreeneye::input::g_pad_hook.release)
        kgreeneye::input::g_pad_hook.release(s.padSlot);
    for (uint8_t* p : {s.thunk, s.trampoline, s.stub})
        if (p)
            VirtualFree(p, 0, MEM_RELEASE);
}

void* Refuse(Slot* s)
{
    if (s)
        FreeSlot(*s);
    g_stagingFailed = true;
    return nullptr;
}

std::unique_ptr<Slot> NewSlot(Generation* g, uint8_t* target, size_t n, void* detour)
{
    auto s = std::make_unique<Slot>();
    s->owner = g->mod;
    s->target = target;
    s->length = n;
    if (!Copy(s->saved, target, n)) return nullptr;
    s->behindKiln = g_chain && g_chain->kilns && g_chain->kilns(reinterpret_cast<uintptr_t>(target), n);
    s->pending = detour;
    s->boundBy = g;
    return s;
}

// Points s's patch (or, for a second hook of a staged place, the patch that holds it) at thunk.
void Retarget(Slot& s, uint8_t* thunk)
{
    s.lead = thunk;
    if (s.call) {
        int32_t d = static_cast<int32_t>(thunk - (s.target + 5));
        memcpy(s.write, &d, 4);
    } else {
        memcpy(s.leadsTo, &thunk, 8);
        if (s.stub)
            FlushInstructionCache(GetCurrentProcess(), s.stub, 16);
    }
}

// The staged slot that holds the patch at target, if any: a reload that hooks a new place twice
// chains the second hook onto the first inside the staged patch.
Slot* StagedAt(uint8_t* target, bool call)
{
    for (auto& s : g_slots)
        if (s->staged && s->target == target && s->call == call && s->writeLength)
            return s.get();
    return nullptr;
}

// Is `target` the first byte of a function of the exe (its exception table says so, the unwind info is not a chained part)?
bool FunctionStart(const uint8_t* target)
{
    uint8_t* text = nullptr;
    size_t size = 0;
    if (!TextSection(text, size) || target < text || target >= text + size) return false;
    DWORD64 image = 0;
    const RUNTIME_FUNCTION* rf = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(target), &image, nullptr);
    if (!rf || image != reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr)) || image + rf->BeginAddress != reinterpret_cast<DWORD64>(target))
        return false;
    uint8_t first = 0;
    return !(rf->UnwindData & 1) && Copy(&first, reinterpret_cast<const void*>(image + rf->UnwindData), 1) && !((first >> 3) & 4 /* UNW_FLAG_CHAININFO */);
}

// The game's code as it was before any hook, from the exe file (find's view): for names through stubs, a mod's prologue and
// the calls of kWhole. False outside the code.
bool OriginalCode(uintptr_t at, void* out, size_t n)
{
    PrepareCode();
    const auto text = reinterpret_cast<uintptr_t>(g_text);
    if (!g_text || at < text || n > g_canonical.size() || at - text > g_canonical.size() - n) return false;
    memcpy(out, g_canonical.data() + (at - text), n);
    return true;
}

bool InExe(uintptr_t a)
{
    uintptr_t base = 0;
    size_t size = 0;
    ImageSpan(base, size);
    return a >= base && a < base + size;
}

// The DLL that holds `at`: where it is loaded, its image's size, file name and full path.
bool ModuleOf(const uint8_t* at, uint8_t*& base, size_t& size, std::string& name, std::string* full = nullptr)
{
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(at), &m) || !m)
        return false;
    base = reinterpret_cast<uint8_t*>(m);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    if (!Copy(&dos, base, sizeof dos) || !Copy(&nt, base + dos.e_lfanew, sizeof nt)) return false;
    size = nt.OptionalHeader.SizeOfImage;
    wchar_t path[1024];
    const DWORD n = GetModuleFileNameW(m, path, 1024);
    if (!n || n >= 1024) return false;
    const wchar_t* slash = wcsrchr(path, L'\\');
    name = Narrow(slash ? slash + 1 : path);
    if (full) *full = Narrow(path);
    return true;
}

// An address in words for the Gate's notes: the function's Kiln id (+ offset inside it), else +0xRVA, or DLL+0xRVA.
std::string Where(const uint8_t* at)
{
    const auto a = reinterpret_cast<uintptr_t>(at);
    char number[32];
    if (InExe(a)) {
        if (const auto* f = kgreeneye::names::table().at(a)) return f->id;
        DWORD64 image = 0;
        if (const RUNTIME_FUNCTION* rf = RtlLookupFunctionEntry(a, &image, nullptr))
            if (const auto* f = kgreeneye::names::table().own(image + rf->BeginAddress)) {
                sprintf_s(number, "+0x%llX", static_cast<unsigned long long>(a - image - rf->BeginAddress));
                return f->id + number;
            }
        uintptr_t base = 0;
        size_t size = 0;
        ImageSpan(base, size);
        sprintf_s(number, "+0x%llX", static_cast<unsigned long long>(a - base));
        return number;
    }
    uint8_t* base = nullptr;
    size_t size = 0;
    std::string dll;
    if (at && ModuleOf(at, base, size, dll)) {
        sprintf_s(number, "+0x%llX", static_cast<unsigned long long>(at - base));
        return dll + number;
    }
    sprintf_s(number, "%p", static_cast<const void*>(at));
    return number;
}

__declspec(noinline) void ModuleStart(const uint8_t* base, size_t size, uint32_t rva, bool* out)
{
    *out = kgreeneye::module_function_start(base, size, rva);
}

bool SafeModuleStart(const uint8_t* base, size_t size, uint32_t rva)
{
    bool start = false;
    __try {
        ModuleStart(base, size, rva, &start);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        start = false;
    }
    return start;
}

// Does the mod's own prologue only move the function's first instructions (kiln/same_code.h)? In the game against the file's
// code, in another DLL against its live bytes with Greeneye's hooks laid back.
bool SamePrologue(const Slot& s, bool inExe, const uint8_t* code, size_t codeSize)
{
    uint8_t original[32] = {}, theirs[48] = {};
    if (codeSize > sizeof theirs || !Copy(theirs, code, codeSize)) return false;
    const auto at = reinterpret_cast<uintptr_t>(s.target);
    if (inExe) {
        PrepareCode();
        if (!g_codeFromFile || !OriginalCode(at, original, s.length)) return false;
    } else if (!ReadLive(s.target, original, s.length)) {
        return false;
    }
    return kgreeneye::same_code(original, at, s.length, theirs, codeSize);
}

// Did a hook at the start of `target` go over another hook's jump there, Kiln's say, as Greeneye's own jump? That one runs before
// everything Kiln has in its chain, so a later hook must not go into the chain: it would run after it.
bool OwnJumpInFront(const uint8_t* target)
{
    for (const auto& s : g_slots) {
        if (s->target != target || s->call || s->chained || !s->writeLength) continue;
        const jumppatch::Kind before = jumppatch::KindOf(s->saved);
        if (before == jumppatch::Rel32 || before == jumppatch::RipIndirect) return true;
    }
    return false;
}
constexpr const char* kInFront = "an earlier hook of this function is Greeneye's own jump in front of Kiln's hooks";

// Where Kiln may hook the start of s; else why s keeps Greeneye's own jump. Also sets s.reached (and s.module). `mod` is the
// DLL of the mod that asks.
const char* KilnSpot(Slot& s, HMODULE mod, const uint8_t* code, size_t codeSize, place::Spot& spot)
{
    spot = {reinterpret_cast<uintptr_t>(s.target)};
    const bool inExe = InExe(spot.target);
    if (inExe) {
        // a leaf has no unwind data, so a function Kiln lists counts as one too
        if (!FunctionStart(s.target) && !kgreeneye::names::table().own(spot.target)) {
            DWORD64 image = 0;
            return RtlLookupFunctionEntry(spot.target, &image, nullptr) ? "an address inside a function"
                                                                        : "code without unwind data that Kiln does not list";
        }
    } else {
        uint8_t* base = nullptr;
        size_t size = 0;
        if (!ModuleOf(s.target, base, size, s.module, &s.modulePath)) return "an address in no DLL";
        if (!SafeModuleStart(base, size, static_cast<uint32_t>(s.target - base))) return "an address inside a function of another DLL";
        spot.module = s.module.c_str();
        spot.module_base = reinterpret_cast<uintptr_t>(base);
        spot.module_path = s.modulePath.c_str();
    }
    s.reached = s.target;
    if (code && !SamePrologue(s, inExe, code, codeSize)) {
        // More than a copy of the game's instructions: Kiln runs the mod's bytes itself when they can run from anywhere.
        std::vector<uint8_t> theirs(codeSize);
        uint8_t* base = nullptr;
        size_t size = 0;
        std::string name;
        if (!inExe || !Copy(theirs.data(), code, codeSize) || !ModuleOf(reinterpret_cast<uint8_t*>(mod), base, size, name))
            return "brings its own first instructions";
        const auto lo = reinterpret_cast<uintptr_t>(base);
        if (const char* why = kgreeneye::prologue_reason(theirs.data(), theirs.size(), lo, lo + size)) return why;
        spot.prologue = std::move(theirs);
        spot.replaced = s.length;
    }
    if (StagedAt(s.target, false)) return "an earlier hook of the same start at this place is Greeneye's own jump";
    if (OwnJumpInFront(s.target)) return kInFront;
    return nullptr;
}

// Makes s one of Kiln's hooks on spot: its thunk is the entry and gets the continuation (written by Kiln before the hook is
// reachable) as its destination. False: s.why says why Kiln took none, and
// with *refused the hook is refused (the mod's Kiln owner was revoked).
bool ChainHook(Slot& s, const place::Spot& spot, bool* refused)
{
    // the destination is replaced by the continuation before the hook can be reached
    s.thunk = NewThunk(reinterpret_cast<void*>(spot.target), nullptr, &s);
    if (!s.thunk) return *refused = true, s.why = "no memory for a thunk", false;
    const KilnResult rc = g_chain->place(s.owner->info.id, spot, s.thunk, Destination(s), &s.link);
    s.why = s.link.why;
    if (rc != KILN_OK) {
        s.thunk = nullptr; // never freed: a hook that failed late may have been reachable, with a thread in it
        *refused = rc == KILN_ERR_REVOKED;
        return false;
    }
    s.chained = true;
    // kiln-game-value: not a game value: the destination cell of Greeneye's own thunk (see the top of this file)
    s.base = *Destination(s);
    return true;
}

// Who names each function a redirected call may become a hook on: one pass over the game's code (the file's) and data, at
// the first question.
std::once_flag g_callsOnce;
std::vector<uintptr_t> g_wholeAt;
std::vector<kgreeneye::callgraph::Refs> g_wholeRefs;

__declspec(noinline) void CountCalls(const std::vector<kgreeneye::callgraph::Bytes>& code,
                                     const std::vector<kgreeneye::callgraph::Bytes>& data)
{
    g_wholeRefs = kgreeneye::callgraph::references(code, data, g_wholeAt);
}

void SearchCalls(const std::vector<kgreeneye::callgraph::Bytes>& code, const std::vector<kgreeneye::callgraph::Bytes>& data)
{
    __try {
        CountCalls(code, data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_wholeRefs.clear();
    }
}

const kgreeneye::callgraph::Refs* CallsOf(uintptr_t callee)
{
    std::call_once(g_callsOnce, [] {
        for (const std::string_view id : place::kWhole)
            if (const uintptr_t at = kgreeneye::names::table().address_of(id); at && InExe(at)) g_wholeAt.push_back(at);
        auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        std::vector<kgreeneye::callgraph::Bytes> code{{reinterpret_cast<uintptr_t>(g_text), g_canonical.data(), g_canonical.size()}};
        std::vector<kgreeneye::callgraph::Bytes> data;
        auto* section = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
            uint8_t* start = base + section->VirtualAddress;
            const DWORD flags = section->Characteristics;
            if (start == g_text || !(flags & IMAGE_SCN_MEM_READ) || (flags & IMAGE_SCN_MEM_DISCARDABLE)) continue;
            (flags & IMAGE_SCN_MEM_EXECUTE ? code : data)
                .push_back({reinterpret_cast<uintptr_t>(start), start, section->Misc.VirtualSize});
        }
        SearchCalls(code, data);
    });
    for (size_t i = 0; i < g_wholeRefs.size(); ++i)
        if (g_wholeAt[i] == callee) return &g_wholeRefs[i];
    return nullptr;
}

// A redirect of the call at `target` is a patch of ours, written or staged: a later one goes on top of it, so that the
// newest still runs first. Kiln would refuse the changed call, or have a staged patch written over its own.
bool CallPatched(const uint8_t* target)
{
    for (const auto& s : g_slots)
        if (s->call && s->target == target && s->writeLength) return true;
    return false;
}
constexpr const char* kPatched = "an earlier redirect of this call is a call patch";

// A redirected call Kiln names: a wrapper on that one call (kiln.gate.functions wrap_call). Nothing of ours is written and the
// function's other callers are left alone. False: it goes the other ways (s.why is set when Kiln has a name for it and did
// not take it).
bool NamedCall(Slot& s, bool* refused)
{
    const auto site = reinterpret_cast<uintptr_t>(s.target);
    if (!g_chain || !s.reached || !kgreeneye::names::table().call_at(site)) return false;
    if (CallPatched(s.target)) return s.why = kPatched, false;
    place::Spot spot{reinterpret_cast<uintptr_t>(s.reached)};
    spot.site = site;
    return ChainHook(s, spot, refused);
}

// A redirected call whose function may be hooked instead (kiln/place.h kWhole), this call being the only way to it: the mod
// gets the continuation as its original. False: it stays a call (s.why).
bool WholeCall(Slot& s, bool* refused)
{
    if (!g_chain) return s.why = "Kiln's hooks are not available", false;
    const auto callee = reinterpret_cast<uintptr_t>(s.reached);
    if (const char* why = place::whole_reason(kgreeneye::names::table(), callee)) return s.why = why, false;
    if (CallPatched(s.target)) return s.why = kPatched, false;
    if (OwnJumpInFront(s.reached)) return s.why = kInFront, false;
    uint8_t live[5], original[5];
    PrepareCode();
    if (!g_codeFromFile || !OriginalCode(reinterpret_cast<uintptr_t>(s.target), original, 5))
        return s.why = "the game's code cannot be read from its file", false;
    if (!Copy(live, s.target, 5) || memcmp(live, original, 5)) return s.why = "another module changed this call", false;
    const auto* refs = CallsOf(callee);
    if (!refs) return s.why = "the game's code could not be searched for other callers", false;
    if (const char* why = kgreeneye::callgraph::only_call(*refs, reinterpret_cast<uintptr_t>(s.target))) return s.why = why, false;
    place::Spot spot{callee};
    spot.call = true;
    // The record of what was there before belongs to the function, not its untouched
    // caller. Keep the call bytes if Kiln declines and the site needs its own patch.
    uint8_t before[16]{};
    const bool read = Copy(before, s.reached, sizeof before);
    const bool managed = g_chain->kilns && g_chain->kilns(callee, sizeof before);
    if (!ChainHook(s, spot, refused)) return false;
    s.behindKiln = managed;
    s.length = read ? sizeof before : 0;
    memcpy(s.saved, before, sizeof before);
    return true;
}

// The function the game's call at `call` calls, from the file's code, else from the live bytes.
uint8_t* CalleeOf(const uint8_t* call)
{
    uint8_t bytes[5];
    if ((!OriginalCode(reinterpret_cast<uintptr_t>(call), bytes, 5) || bytes[0] != 0xE8) && !ReadLive(call, bytes, 5))
        return nullptr;
    int32_t d;
    memcpy(&d, bytes + 1, 4);
    return const_cast<uint8_t*>(call) + 5 + d;
}

// --- the record of what became of each place -------------------------------------------------

record::Route RouteOf(const Slot& s)
{
    return s.chained ? s.link.route : s.call ? record::Route::CallSite : record::Route::OwnJump;
}

// The row of a place generation g got, when g becomes active.
void Record(const Generation* g, const Slot& s)
{
    record::Place p;
    p.mod = s.owner->info.id;
    p.generation = g->number;
    p.route = RouteOf(s);
    p.call = s.call;
    p.at = reinterpret_cast<uintptr_t>(s.target);
    p.function = reinterpret_cast<uintptr_t>(s.reached);
    if (p.route == record::Route::Foreign) p.module = s.module;
    p.why = s.why;
    record::placed(p);
}

// How many of generation g's places went which way, for the log; empty: it has none.
std::string Summary(const Generation* g)
{
    size_t count[static_cast<size_t>(record::Route::Refused) + 1] = {};
    const char* own = nullptr;
    for (const auto& s : g_slots) {
        if (s->boundBy != g) continue;
        ++count[static_cast<size_t>(RouteOf(*s))];
        if (!own && RouteOf(*s) == record::Route::OwnJump && !s->why.empty()) own = s->why.c_str();
    }
    std::string line;
    for (size_t r = 0; r < std::size(count); ++r)
        if (count[r])
            line += (line.empty() ? "" : ", ") + std::to_string(count[r]) + " " + record::word(static_cast<record::Route>(r));
    if (own) line += std::string(" (own jump: ") + own + ")";
    return line;
}

// Stages s's patch for publication after the generation finishes starting (WriteStaged).
void* Place(std::unique_ptr<Slot> s)
{
    // Never publish a hook until the mod has stored the returned trampoline and finished starting.
    s->staged = true;
    if (s->writeLength && !Copy(s->beforeWrite, s->writeAt, s->writeLength))
        return Refuse(s.get());
    if (s->firstCall) InterlockedExchangePointer(&g_choices[s->choice], s->base);
    void* base = Original(*s);
    if (s->padSlot >= 0 && kgreeneye::input::g_pad_hook.bind_next) {
        kgreeneye::input::g_pad_hook.bind_next(s->padSlot, s->base);
        base = s->padNext;
    }
    AcquireSRWLockExclusive(&g_slotsLock);
    g_slots.push_back(std::move(s));
    ReleaseSRWLockExclusive(&g_slotsLock);
    return base;
}

void* TryHook(uint8_t* target, void* detour, size_t n, const uint8_t* code, size_t codeSize, std::string& why)
{
    Generation* g = g_staging;
    why = "an invalid hook";
    if (!g || !target || !detour || n < 12 || n > 32 || codeSize > 48 || (!code && codeSize))
        return Refuse(nullptr);
    if (code == target && codeSize == n)
        code = nullptr, codeSize = 0; // the function's own bytes, as the mods often pass them: no prologue of its own
    if (Slot* s = OwnSlot(g, target)) { // a reload: same place, new detour
        if (s->padSlot >= 0 && kgreeneye::input::g_pad_hook.detour_of) {
            s->padPending = detour;
            s->pending = kgreeneye::input::g_pad_hook.detour_of(s->padSlot);
            s->boundBy = g;
            return s->padNext;
        }
        s->pending = detour;
        s->boundBy = g;
        return s->base;
    }
    why = "the hook could not be made";
    auto s = NewSlot(g, target, n, detour);
    if (!s) return Refuse(nullptr);
    if (g_side == kGreeneyeClient && kgreeneye::input::g_pad_hook.claim) {
        void* wrappedDetour = nullptr;
        void* wrappedNext = nullptr;
        const int pad = kgreeneye::input::g_pad_hook.claim(target, &wrappedDetour, &wrappedNext);
        if (pad >= 0) {
            s->padSlot = pad;
            s->padNext = wrappedNext;
            s->padPending = detour;
            s->pending = wrappedDetour;
        }
    }
    bool refused = false;
    place::Spot spot;
    const char* not_kiln = g_chain ? KilnSpot(*s, g->module, code, codeSize, spot) : "Kiln's hooks are not available";
    if (not_kiln) s->why = not_kiln;
    if (!not_kiln && ChainHook(*s, spot, &refused)) {
        // Kiln's hook: nothing is patched, the thunk is passing through until Swap
    } else if (refused) {
        why = s->why;
        return Refuse(s.get());
    } else if (Slot* first = StagedAt(target, false)) {
        // This generation hooks a new place twice: in front of its first hook, as if written.
        s->base = first->lead;
        s->thunk = NewThunk(s->base, nullptr);
        if (!s->thunk)
            return Refuse(s.get());
        Retarget(*first, s->thunk);
    } else if (jumppatch::Kind kind = jumppatch::KindOf(target); kind != jumppatch::None) {
        // Another mod's (or another of our slots') jump: point it at our thunk, call on through it.
        s->base = jumppatch::Destination(target);
        s->thunk = s->base ? NewThunk(s->base, nullptr) : nullptr;
        if (!s->thunk)
            return Refuse(s.get());
        if (kind == jumppatch::MovRax) {
            s->writeAt = target + 2;
            s->writeLength = 8;
            s->leadsTo = s->write;
        } else if (kind == jumppatch::Rel32) {
            s->stub = jumppatch::AllocNear(target, 16); // jmp [rip+0]; thunk
            if (!s->stub)
                return Refuse(s.get());
            s->stub[0] = 0xFF;
            s->stub[1] = 0x25;
            memset(s->stub + 2, 0, 4);
            int32_t d = static_cast<int32_t>(s->stub - (target + 5));
            s->writeAt = target + 1;
            memcpy(s->write, &d, 4);
            s->writeLength = 4;
            s->leadsTo = s->stub + 6;
        } else { // jmp [rip+x]: the pointer it jumps through
            int32_t d;
            memcpy(&d, target + 2, 4);
            s->writeAt = target + 6 + d;
            s->writeLength = 8;
            s->leadsTo = s->write;
        }
        Retarget(*s, s->thunk);
    } else {
        // Trampoline: the overwritten instructions (or their replacement), then back.
        auto* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!t)
            return Refuse(s.get());
        s->trampoline = t;
        if (!Copy(t, code ? code : target, code ? codeSize : n))
            return Refuse(s.get());
        size_t len = code ? codeSize : n;
        void* back = target + n;
        t[len] = 0xFF;
        t[len + 1] = 0x25;
        memset(t + len + 2, 0, 4);
        memcpy(t + len + 6, &back, 8);
        FlushInstructionCache(GetCurrentProcess(), t, 64);
        s->base = t;
        s->thunk = NewThunk(s->base, nullptr);
        if (!s->thunk)
            return Refuse(s.get());
        s->write[0] = 0x48; // mov rax, thunk; jmp rax; nops
        s->write[1] = 0xB8;
        s->write[10] = 0xFF;
        s->write[11] = 0xE0;
        memset(s->write + 12, 0x90, n - 12);
        s->writeAt = target;
        s->writeLength = n;
        s->leadsTo = s->write + 2;
        Retarget(*s, s->thunk);
    }
    if (!s->chained) s->source = "greeneye: jump in " + Where(target);
    return Place(std::move(s));
}

void* TryRedirect(uint8_t* call, void* detour, std::string& why)
{
    Generation* g = g_staging;
    uint8_t opcode = 0;
    why = "not a call";
    if (!g || !call || !detour || !Copy(&opcode, call, 1) || opcode != 0xE8)
        return Refuse(nullptr);
    if (Slot* s = OwnSlot(g, call)) {
        s->pending = detour;
        s->boundBy = g;
        return Original(*s);
    }
    why = "the call could not be redirected";
    auto s = NewSlot(g, call, 5, detour);
    if (!s) return Refuse(nullptr);
    s->call = true;
    s->reached = CalleeOf(call);
    if (!GroupCall(*s)) {
        why = "the adapter reached its redirect limit";
        return Refuse(s.get());
    }
    Slot* first = StagedAt(call, true); // this generation redirects a new call twice
    bool refused = false;
    if (!first) {
        // By Kiln's name for this one call, else a hook on the whole function, else a patch of the call.
        if (NamedCall(*s, &refused)) return Place(std::move(s));
        const std::string named = s->why; // why not by name, when Kiln has one
        if (!refused && WholeCall(*s, &refused)) {
            if (!named.empty()) s->why = s->why.empty() ? named : named + "; " + s->why;
            return Place(std::move(s));
        }
        if (!refused && !named.empty()) s->why = named;
    }
    if (refused) {
        why = s->why;
        return Refuse(s.get());
    }
    if (first) s->why = first->why;
    s->source = "greeneye: call of " + Where(s->reached);
    s->base = first ? first->lead : jumppatch::CallTarget(call);
    s->thunk = NewThunk(s->base, call, s.get()); // the call's rel32 must reach it
    if (!s->thunk)
        return Refuse(s.get());
    if (first) {
        Retarget(*first, s->thunk);
    } else {
        s->writeAt = call + 1;
        s->writeLength = 4;
        Retarget(*s, s->thunk);
    }
    return Place(std::move(s));
}

// The row of a refused hook or redirected call: the mod's start does not finish, and this says why.
void Refused(const void* at, bool call, const std::string& why)
{
    const Generation* g = g_staging;
    if (!g) return;
    record::Place p;
    p.mod = g->mod->info.id;
    p.generation = g->number;
    p.call = call;
    p.at = reinterpret_cast<uintptr_t>(at);
    p.function = reinterpret_cast<uintptr_t>(call ? CalleeOf(static_cast<const uint8_t*>(at)) : at);
    p.why = why;
    record::placed(p);
}

void* Hook(uint8_t* target, void* detour, size_t n, const uint8_t* code, size_t codeSize)
{
    std::string why;
    void* next = TryHook(target, detour, n, code, codeSize, why);
    if (!next) Refused(target, false, why);
    return next;
}

void* RedirectCall(uint8_t* call, void* detour)
{
    std::string why;
    void* next = TryRedirect(call, detour, why);
    if (!next) Refused(call, true, why);
    return next;
}

void* Keep(const char* key, size_t size)
{
    EnterCriticalSection(&g_keepLock);
    void*& p = g_keep[key];
    if (!p)
        p = VirtualAlloc(nullptr, size ? size : 1, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    void* result = p;
    LeaveCriticalSection(&g_keepLock);
    return result;
}

// host->log has no context argument, so every mod gets its own function: HostLogAt<N> logs under the tag of the mod
// with index N (kMaxLogSlots of them; mods past that share HostLogShared, which logs under the loader's tag).
constexpr size_t kMaxLogSlots = 128;
template <size_t N>
void HostLogAt(const char* line)
{
    kgreeneye::ModLog(N, line ? line : "");
}
void HostLogShared(const char* line)
{
    Log("  %s", line ? line : "");
}
template <size_t... I>
constexpr auto MakeLogTable(std::index_sequence<I...>)
{
    return std::array<void (*)(const char*), sizeof...(I)>{&HostLogAt<I>...};
}
constexpr auto kHostLogs = MakeLogTable(std::make_index_sequence<kMaxLogSlots>{});

void (*HostLogFor(size_t index))(const char*)
{
    return index < kMaxLogSlots ? kHostLogs[index] : &HostLogShared;
}

void Poll();

// --- generations ------------------------------------------------------------------------------

void Status(Mod& mod, const std::string& text)
{
    Log("%s: %s", mod.info.name.c_str(), text.c_str());
    if (!g_hotReload)
        return;
    if (FILE* f = _wfopen((mod.info.dir + L"hotload.status").c_str(), L"w")) {
        fprintf(f, "%s\n", text.c_str());
        fclose(f);
    }
}

// Loaded generations' DLL address ranges (never unloaded). Written under g_pendingLock, read lock-free by ModOfAddress.
struct ModRange {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
    const char* id = nullptr;
};
constexpr size_t kMaxModRanges = 4096;
ModRange g_modRanges[kMaxModRanges]{};
std::atomic<size_t> g_modRangeCount{0};

void RecordModRange(HMODULE module, const char* id)
{
    const auto base = reinterpret_cast<uintptr_t>(module);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    if (!base || !id || !*id || !Copy(&dos, reinterpret_cast<const void*>(base), sizeof dos) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof dos) ||
        !Copy(&nt, reinterpret_cast<const void*>(base + static_cast<uint32_t>(dos.e_lfanew)), sizeof nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || !nt.OptionalHeader.SizeOfImage ||
        nt.OptionalHeader.SizeOfImage > (std::numeric_limits<uintptr_t>::max)() - base)
        return;
    const size_t n = g_modRangeCount.load(std::memory_order_relaxed);
    if (n >= kMaxModRanges) return;
    g_modRanges[n] = {base, base + nt.OptionalHeader.SizeOfImage, id};
    g_modRangeCount.store(n + 1, std::memory_order_release);
}

// Loads a new generation of mod (a shadow copy when hot reload is on). Outside the gate.
Generation* Load(Mod& mod, std::string& why)
{
    unsigned number = ++mod.serial;
    std::filesystem::path root(mod.info.dir);
    if (root.filename().empty()) root = root.parent_path();
    kcompat::CheckedDll source;
    if (!source.open(root, mod.info.dll, "GreeneyeModStart")) {
        why = "unsafe DLL: " + source.error;
        return nullptr;
    }
    std::wstring path = mod.info.dll;
    kcompat::CheckedPath shadowDirectory;
    if (g_hotReload) {
        std::wstring shadowDir = mod.info.dir + L".hot\\";
        CreateDirectoryW(shadowDir.c_str(), nullptr);
        if (!shadowDirectory.open(root, std::filesystem::path(shadowDir).parent_path(), false)) {
            why = "unsafe shadow directory: " + shadowDirectory.error;
            return nullptr;
        }
        SetFileAttributesW(shadowDir.c_str(), FILE_ATTRIBUTE_HIDDEN);
        const wchar_t* file = wcsrchr(mod.info.dll.c_str(), L'\\');
        std::wstring stem = file ? file + 1 : mod.info.dll;
        if (stem.size() > 4)
            stem.resize(stem.size() - 4);
        path = shadowDir + stem + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(number) + L".dll";
        // No number comes twice in one process, so a file of this name is an earlier run's: under Wine a server that starts
        // again often gets the same process id. It goes; deleting, not writing over it, never follows a link.
        const auto copy = [&] { return CopyFileW(mod.info.dll.c_str(), path.c_str(), TRUE) != FALSE; };
        if (!copy() && !(GetLastError() == ERROR_FILE_EXISTS && DeleteFileW(path.c_str()) && copy())) {
            why = "could not copy " + Narrow(mod.info.dll) + " (error " + std::to_string(GetLastError()) + ")";
            return nullptr;
        }
    }
    kcompat::CheckedDll image;
    if (!image.open(root, path, "GreeneyeModStart")) {
        why = "unsafe DLL: " + image.error;
        return nullptr;
    }
    DWORD loadFault = 0;
    HMODULE module = image.load(&loadFault);
    if (!module) {
        why = "could not load " + Narrow(path) + (loadFault ? " (DllMain fault " + std::to_string(loadFault) + ")" : " (error " + std::to_string(GetLastError()) + ")");
        return nullptr;
    }
    auto g = std::make_unique<Generation>();
    g->mod = &mod;
    g->number = number;
    g->module = module;
    GreeneyeHost& h = g->host;
    h.size = sizeof(GreeneyeHost);
    h.apiVersion = kGreeneyeApiVersion;
    h.side = g_side;
    h.modDir = mod.info.dir.c_str();
    h.gameDir = g_gameDir.c_str();
    h.log = HostLogFor(mod.info.index);
    h.generation = number;
    h.hotReload = g_hotReload;
    h.token = g.get();
    h.enter = &Enter;
    h.leave = &Leave;
    h.find = &Find;
    h.read = &Read;
    h.hook = &Hook;
    h.redirectCall = &RedirectCall;
    h.poll = &Poll;
    h.keep = &Keep;
    static const std::string name = std::string("Greeneye Adapter ") + kgreeneye::kPluginVersion + " (Kiln)";
    h.loader = name.c_str();
    Generation* raw = g.get();
    EnterCriticalSection(&g_pendingLock);
    RecordModRange(module, mod.info.id.c_str());
    mod.generations.push_back(std::move(g)); // retained even if it never starts
    LeaveCriticalSection(&g_pendingLock);
    g_tokens.add(raw, mod.info.id); // kiln_greeneye_bridge knows the token from now on (its own lock, taken alone)
    if (kgreeneye::imports::on_loaded) // what the adapter watches of this DLL (src/imports/), before it starts
        kgreeneye::imports::on_loaded({module, mod.info.id, mod.info.index, number, &raw->host.find, &raw->host.read});
    return raw;
}

bool SafeStart(GreeneyeModStartFn start, const GreeneyeHost* host, DWORD* fault)
{
    __try {
        return start(host);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = GetExceptionCode();
        return false;
    }
}

// Reads the mod's GreeneyeHot table; out of line so a bad pointer faults inside a call SafeHot's __try covers
// (clang-cl, without /EHa, does not map a fault in an inlined load to the handler).
__declspec(noinline) void TakeHot(const GreeneyeHot* api, GreeneyeHot* out)
{
    if (api && api->size >= sizeof(GreeneyeHot)) *out = *api;
}

bool SafeHot(GreeneyeModHotFn fn, GreeneyeHot* out, DWORD* fault)
{
    __try {
        TakeHot(fn(), out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = GetExceptionCode();
        return false;
    }
}

DWORD SafeCall(void (*fn)())
{
    __try {
        fn();
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

bool SafeBool(bool (*fn)(), bool fallback, DWORD* fault)
{
    __try {
        return fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = GetExceptionCode();
        return fallback;
    }
}

// Drops the hook sites mod's new generation staged: none of it was ever written.
void DropStaged(Mod& mod)
{
    std::vector<kgreeneye::place::Chained> links; // the links in Kiln's chain these slots made: out of it now (never while g_slotsLock is held)
    AcquireSRWLockExclusive(&g_slotsLock);
    std::erase_if(g_slots, [&](std::unique_ptr<Slot>& s) {
        if (s->owner != &mod || !s->staged)
            return false;
        if (s->chained)
            links.push_back(s->link);
        g_retiredSlots.push_back(std::move(s)); // the thunk and the continuation stay: a mod thread may hold the trampoline
        return true;
    });
    ReleaseSRWLockExclusive(&g_slotsLock);
    for (const auto& link : links)
        g_chain->remove(link);
}

enum class Patch { Written, Busy, Failed };

// ntdll's NtQueryInformationThread, looked up before any thread is suspended (a lookup may take the loader lock).
using QueryThreadFn = LONG(NTAPI*)(HANDLE thread, ULONG infoClass, void* info, ULONG size, ULONG* returned);

QueryThreadFn QueryThread()
{
    static const auto fn = reinterpret_cast<QueryThreadFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    return fn;
}

// True only for a thread without a TEB: one that has never run (Kiln's core does the same in hooks_chain.cpp). Windows
// makes a thread and its TEB in one call, so there it is never true. Wine lists a new thread as soon as the wineserver
// has made it, before its creator starts it; GetThreadContext on it then waits for the started thread, forever if the
// creator is one of the suspended threads. A thread that has not started runs no code, and Wine stops it before its
// first instruction while it is suspended. A failed query counts as started (GetThreadContext as before).
bool NotStarted(QueryThreadFn query, HANDLE h)
{
    struct { // THREAD_BASIC_INFORMATION
        LONG exitStatus;
        void* teb;
        void* clientId[2];
        uintptr_t affinity;
        LONG priority, basePriority;
    } info{};
    return query && query(h, 0 /* ThreadBasicInformation */, &info, sizeof info, nullptr) >= 0 && !info.teb;
}

// Writes the hook sites mod's new generation staged, with every other thread of the process
// suspended and none of them inside a range about to change. Busy: one was, try again later.
// From the first SuspendThread to the last ResumeThread: no allocation, no Log, no lock.
Patch WriteStaged(Mod& mod, size_t& count, std::string& why)
{
    struct Range {
        uintptr_t lo, hi;
    };
    struct Thread {
        HANDLE handle;
        bool suspended;
    };
    struct SlotLock {
        SlotLock() { AcquireSRWLockExclusive(&g_slotsLock); }
        ~SlotLock() { ReleaseSRWLockExclusive(&g_slotsLock); }
    } slotLock;
    std::vector<Slot*> slots;
    std::vector<Slot*> links; // links in Kiln's chain: nothing to write and no thread to keep out
    std::vector<Range> ranges;
    for (auto& s : g_slots) {
        if (s->owner != &mod || !s->staged)
            continue;
        if (s->chained) {
            links.push_back(s.get());
            continue;
        }
        uint8_t current[32] = {};
        uint8_t operand[32] = {};
        if (!Copy(current, s->target, s->length) || memcmp(current, s->saved, s->length) ||
            (s->writeLength && (!Copy(operand, s->writeAt, s->writeLength) ||
                                memcmp(operand, s->beforeWrite, s->writeLength)))) {
            char line[96];
            sprintf_s(line, "the code at %p changed before its new hook was written", s->target);
            why = line;
            return Patch::Failed;
        }
        slots.push_back(s.get());
        auto at = reinterpret_cast<uintptr_t>(s->target);
        ranges.push_back({at, at + s->length});
    }
    count = slots.size() + links.size();
    if (slots.empty()) {
        for (Slot* s : links)
            s->staged = false;
        return Patch::Written;
    }

    std::vector<Thread> threads;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        why = "could not list the threads (error " + std::to_string(GetLastError()) + ")";
        return Patch::Busy;
    }
    // What kept the write back, for `why` (inbox 43: one generic sentence hid which condition it was). Filled before and
    // while the threads are stopped with plain stores only; the sentence is built after they run again.
    struct Blocker {
        DWORD thread = 0, error = 0;
        uintptr_t rip = 0, hook = 0;
        unsigned count = 0;
    } unopened, unstopped, unread, inside;
    const DWORD process = GetCurrentProcessId(), self = GetCurrentThreadId();
    THREADENTRY32 entry{sizeof(entry)};
    bool listed = true;
    DWORD listError = 0;
    BOOL more = Thread32First(snapshot, &entry);
    if (!more) listed = false, listError = GetLastError();
    for (; more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION,
                              FALSE, entry.th32ThreadID);
        if (h) {
            threads.push_back({h, false});
            continue;
        }
        // A thread that ended since the snapshot answers ERROR_INVALID_PARAMETER. One that cannot be opened at all
        // (security software's threads with a restrictive DACL: nothing in the process can stop them) does not hold
        // the write back, as in Greeneye Loader itself; it is named in the log (g_unopenedNote).
        const DWORD error = GetLastError();
        if (error == ERROR_INVALID_PARAMETER) continue;
        if (!unopened.count++) unopened.thread = entry.th32ThreadID, unopened.error = error;
    }
    if (listed && GetLastError() != ERROR_NO_MORE_FILES) listed = false, listError = GetLastError();
    CloseHandle(snapshot);

    bool clear = listed, written = true;
    const QueryThreadFn query = QueryThread(); // before the threads stop
    for (auto& t : threads)
        t.suspended = SuspendThread(t.handle) != static_cast<DWORD>(-1);
    for (auto& t : threads) {
        if (!t.suspended) {
            // Only a thread that has ended may refuse; anything else could be running.
            DWORD code = 0;
            if (!GetExitCodeThread(t.handle, &code) || code == STILL_ACTIVE) {
                clear = false;
                if (!unstopped.count++) unstopped.thread = GetThreadId(t.handle), unstopped.error = GetLastError();
            }
            continue;
        }
        if (NotStarted(query, t.handle))
            continue; // not inside any code; it stays stopped until the resume below
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL; // also waits until the thread has stopped
        if (!GetThreadContext(t.handle, &context)) {
            clear = false;
            if (!unread.count++) unread.thread = GetThreadId(t.handle), unread.error = GetLastError();
            continue;
        }
        for (const Range& r : ranges)
            if (context.Rip >= r.lo && context.Rip < r.hi) {
                clear = false;
                if (!inside.count++) inside.thread = GetThreadId(t.handle), inside.rip = context.Rip, inside.hook = r.lo;
            }
    }
    bool unchanged = true;
    if (clear) {
        // A foreign loader may have patched the site between the first validation and suspension.
        // Recheck after all observed threads stop; only fixed stack buffers are used here.
        for (Slot* s : slots) {
            uint8_t current[32] = {}, operand[32] = {};
            if (!Copy(current, s->target, s->length) || memcmp(current, s->saved, s->length) ||
                (s->writeLength && (!Copy(operand, s->writeAt, s->writeLength) ||
                                    memcmp(operand, s->beforeWrite, s->writeLength))))
                unchanged = false;
        }
        if (unchanged)
            for (Slot* s : slots)
                if (s->writeLength && !jumppatch::Write(s->writeAt, s->write, s->writeLength))
                    written = false;
    }
    for (auto& t : threads) {
        if (t.suspended)
            ResumeThread(t.handle);
        CloseHandle(t.handle);
    }
    // G5b: the jumps written, each the mod's raw entry in kiln.gate (plugin.cpp), now that the threads run again
    if (clear && unchanged && written && g_note)
        for (Slot* s : slots)
            if (s->writeLength && s->owner)
                g_note(s->owner->info.id, reinterpret_cast<uintptr_t>(s->writeAt), s->beforeWrite, s->write, s->writeLength,
                       s->source.c_str());

    if (!clear) {
        char line[200];
        if (inside.count)
            sprintf_s(line, "thread %lu was at %p, inside the new hook at %p (%u such)", inside.thread,
                      reinterpret_cast<void*>(inside.rip), reinterpret_cast<void*>(inside.hook), inside.count);
        else if (unstopped.count)
            sprintf_s(line, "thread %lu could not be stopped (error %lu; %u such)", unstopped.thread, unstopped.error,
                      unstopped.count);
        else if (unread.count)
            sprintf_s(line, "thread %lu was stopped but its position could not be read (error %lu; %u such)", unread.thread,
                      unread.error, unread.count);
        else
            sprintf_s(line, "the process's threads could not be listed (error %lu)", listError);
        why = std::string("a thread was where a new hook goes, or could not be checked: ") + line;
        return Patch::Busy;
    }
    if (unopened.count) {
        char line[200];
        sprintf_s(line, "%u thread(s) of the process could not be opened to stop them (thread %lu, error %lu); the hooks "
                        "were written with those running, as Greeneye Loader does", unopened.count, unopened.thread, unopened.error);
        g_unopenedNote = line;
    }
    if (!unchanged) {
        why = "the code changed while stopping threads for its new hooks";
        return Patch::Failed;
    }
    for (Slot* s : slots)
        s->staged = false; // written (or, if a write failed, passing through: never dropped)
    for (Slot* s : links)
        s->staged = false;
    if (!written) {
        why = "could not write a new hook";
        return Patch::Failed;
    }
    return Patch::Written;
}

// Points every thunk of g's mod at what g bound (or past it), making g the active generation. The generation it replaced
// is never active again: its own Kiln owner goes at the next safe point (RetireDue).
void Swap(Generation* g)
{
    Generation* previous = g->mod->active.exchange(g);
    for (auto& s : g_slots)
        if (s->owner == g->mod) {
            if (s->padSlot >= 0 && kgreeneye::input::g_pad_hook.activate)
                kgreeneye::input::g_pad_hook.activate(s->padSlot, s->padPending);
            // kiln-game-value: not a game value: the destination cell of Greeneye's own thunk (see the top of this file)
            InterlockedExchangePointer(Destination(*s), s->pending);
            s->passing = s->boundBy != g;
        }
    if (previous && previous != g)
        g_retiring.push(previous, true);
}

// g did not become active: its staged hook sites go, and the old generation carries on. g never runs again (a failed
// first start: the mod does not run): its own Kiln owner goes at the next safe point (RetireDue).
void Decline(Generation* g, const std::string& why, bool reload, std::string& outcome)
{
    Mod& mod = *g->mod;
    g_retiring.push(g);
    DropStaged(mod);
    Generation* active = mod.active.load();
    if (active && active->api && active->api->resume)
        if (DWORD fault = SafeCall(active->api->resume))
            Log("%s: GreeneyeModHot resume faulted (0x%08lX); its generation remains resident", mod.info.name.c_str(), fault);
    outcome = why;
    if (reload)
        outcome = "error: generation " + std::to_string(g->number) + " " + why + "; generation " +
                  std::to_string(active ? active->number : 0) + " stays active";
}

// Ends the start of g: writes its new hook sites, if any, and swaps. While a thread stands where
// one goes, g waits in g_committing for the next safe point (outcome empty after the first try).
void Commit(Generation* g, std::string& outcome)
{
    size_t count = 0;
    std::string why;
    Patch patch = WriteStaged(*g->mod, count, why);
    // An initial start also stages its patches, but has no active generation or future safe point to fall back to.
    // Retry immediately while other threads leave the affected instructions; never leave a non-hot mod pending.
    if (patch == Patch::Busy && !g->mod->active.load()) {
        for (unsigned attempt = 1; attempt < kCommitTries && patch == Patch::Busy; ++attempt) {
            SwitchToThread();
            patch = WriteStaged(*g->mod, count, why);
        }
    }
    if (patch == Patch::Busy && g->mod->active.load() && ++g_commitTries < kCommitTries) {
        if (!g_committing) {
            outcome = "pending: generation " + std::to_string(g->number) + " started; its " + std::to_string(count) +
                      " new hooks wait for a safe moment (" + why + ")";
            g_committing = g;
        }
        return;
    }
    g_committing = nullptr;
    g_commitTries = 0;
    // a first start has no generation to fall back to: it did not start (inbox 43 read "generation 0 stays active")
    const bool reload = g->mod->active.load() != nullptr;
    if (patch == Patch::Busy)
        why = std::string(reload ? "could not write its new hooks: " : "could not write its hooks: ") + why + " (" +
              std::to_string(kCommitTries) + (reload ? " safe points)" : " tries)");
    if (patch != Patch::Written) {
        Decline(g, why, reload, outcome);
        return;
    }
    if (!g_unopenedNote.empty()) {
        Log("%s: %s", g->mod->info.name.c_str(), g_unopenedNote.c_str());
        g_unopenedNote.clear();
    }
    Swap(g);
    for (const auto& slot : g_slots)
        if (slot->boundBy == g)
            Record(g, *slot);
    if (const std::string line = Summary(g); !line.empty())
        Log("%s: hooks and redirected calls: %s", g->mod->info.name.c_str(), line.c_str());
    outcome = "active generation " + std::to_string(g->number) + " (" + std::to_string(GetTickCount64() - g->begin) + " ms" + g->notes.Finds();
    if (count)
        outcome += ", " + std::to_string(count) + " new hooks";
    outcome += ")";
}

// Starts generation g of its mod and, if it starts, makes it the active one (see Commit). For a
// reload the caller holds the gate exclusively.
void Activate(Generation* g, std::string& outcome)
{
    Mod& mod = *g->mod;
    auto start = reinterpret_cast<GreeneyeModStartFn>(GetProcAddress(g->module, "GreeneyeModStart"));
    if (!start) {
        outcome = "no GreeneyeModStart in " + Narrow(mod.info.dll);
        return;
    }
    for (auto& s : g_slots)
        if (s->owner == &mod) {
            s->pending = s->base; // a hook the new generation does not take passes through
            s->padPending = nullptr;
        }
    g_staging = g;
    g_stagingFailed = false;
    DWORD fault = 0;
    g->begin = GetTickCount64();
    bool ok = SafeStart(start, &g->host, &fault);
    g_staging = nullptr;
    bool reload = mod.started;
    mod.started = true; // new hook sites are staged from now on
    if (fault || !ok || g_stagingFailed) {
        std::string why;
        if (fault)
            why = "crashed while starting (0x" + std::to_string(fault) + ")";
        else if (g_stagingFailed)
            why = "a hook could not be installed";
        else {
            // a signature it asked find for and did not get: made for another build of the game. Said in the reason
            // (greeneye.json), which the launcher's notice and the report read (kiln-manage start_failures.rs); the
            // patterns themselves are in the StartNotes line of kiln.log.
            why = "did not start";
            if (g->notes.missed)
                why += ": " + std::to_string(g->notes.missed) + " of its " + std::to_string(g->notes.finds) +
                       (g->notes.finds == 1 ? " signature was" : " signatures were") + " not found in the game's code";
            g->declined = true;
        }
        Decline(g, why, reload, outcome);
        return;
    }
    auto hotFn = reinterpret_cast<GreeneyeModHotFn>(GetProcAddress(g->module, "GreeneyeModHot"));
    if (hotFn && !SafeHot(hotFn, &g->hotApi, &fault)) {
        Decline(g, "GreeneyeModHot faulted", reload, outcome);
        return;
    }
    g->api = hotFn && g->hotApi.size >= sizeof(GreeneyeHot) ? &g->hotApi : nullptr;
    Commit(g, outcome);
}

// A pending generation that cannot swap yet: after kWaitReport, hotload.status says why, once.
void Wait(Mod& mod, Generation* g, const char* reason)
{
    ULONGLONG now = GetTickCount64();
    if (!mod.waitSince || mod.waitReason != reason) {
        mod.waitSince = now;
        mod.waitReason = reason;
        mod.waitReported = false;
    }
    if (!mod.waitReported && now - mod.waitSince >= kWaitReport) {
        mod.waitReported = true;
        Status(mod, "pending: generation " + std::to_string(g->number) + " waits: " + reason);
    }
}

// A safe point: swaps any pending generation whose old one is ready. Never waits. Each mod is
// swapped under its own gate (see Leases), so one busy mod holds up only its own reload.
void Poll()
{
    if (g_starting || g_stopping || g_staging) return;
    if (!TryAcquireSRWLockExclusive(&g_pollLock))
        return;
    if (Generation* g = g_committing) {
        Mod& mod = *g->mod;
        if (!Holds(&mod) && TryAcquireSRWLockExclusive(&mod.gate)) {
            t_swapping = &mod;
            std::string outcome;
            Commit(g, outcome);
            t_swapping = nullptr;
            ReleaseSRWLockExclusive(&mod.gate);
            if (!outcome.empty())
                Status(mod, outcome);
        }
    }
    for (auto& m : g_mods) {
        if (g_committing)
            break; // one generation with new hook sites at a time
        Mod& mod = *m;
        EnterCriticalSection(&g_pendingLock);
        Generation* g = mod.pending;
        LeaveCriticalSection(&g_pendingLock);
        if (!g)
            continue;
        if (Holds(&mod) || !TryAcquireSRWLockExclusive(&mod.gate)) {
            Wait(mod, g, "a thread stays inside the mod's hooks");
            continue;
        }
        t_swapping = &mod;
        Generation* active = mod.active.load();
        const GreeneyeHot* api = active ? active->api : nullptr;
        DWORD hotFault = 0;
        if (!mod.preparing)
            mod.preparing = !api || !api->prepare || SafeBool(api->prepare, false, &hotFault);
        const bool ready = mod.preparing && (!api || !api->ready || SafeBool(api->ready, false, &hotFault));
        if (hotFault) {
            // A failed quiescence callback is never permission to replace the generation.
            EnterCriticalSection(&g_pendingLock);
            mod.pending = nullptr;
            LeaveCriticalSection(&g_pendingLock);
            mod.preparing = false;
            mod.waitSince = 0;
            std::string outcome;
            Decline(g, "GreeneyeModHot prepare/ready faulted", true, outcome);
            t_swapping = nullptr;
            ReleaseSRWLockExclusive(&mod.gate);
            Status(mod, outcome);
            continue;
        }
        if (!ready) {
            t_swapping = nullptr;
            ReleaseSRWLockExclusive(&mod.gate);
            Wait(mod, g, "the mod is not ready to be swapped (its prepare/ready said no)");
            continue; // e.g. Find's dialog is open: ask again at the next safe point
        }
        EnterCriticalSection(&g_pendingLock);
        mod.pending = nullptr;
        LeaveCriticalSection(&g_pendingLock);
        mod.preparing = false;
        mod.waitSince = 0;
        std::string outcome;
        Activate(g, outcome);
        t_swapping = nullptr;
        ReleaseSRWLockExclusive(&mod.gate);
        if (!outcome.empty())
            Status(mod, outcome);
    }
    ReleaseSRWLockExclusive(&g_pollLock);
}

// --- retired generations' Kiln owners (bugs-1206) ------------------------------------------------

// Retires the generations Swap and Decline queued: kiln_greeneye_bridge refuses their tokens from now on, and the owner
// each had is revoked (plugin.cpp, bridge.h release: its kiln.hooks hooks now, the owner on Kiln's tick thread; all of it
// now while on_ready still runs, before the first tick). Only at the loader's own safe points (see the top) with none of
// the hook owner's locks held: kiln.hooks' revoke and the owner's take locks of Kiln's, and a revoke waits for the owner's
// Kiln callbacks already running, one of which may be waiting for its mod's gate. A generation that never asked the bridge
// has nothing to revoke. A superseded one (Swap) names the mod's active generation as its successor: plugin.cpp gives that
// one its owner first, so the mod's values in kiln.gate pass to it (gate_core live_owner_of) even if it never asks.
void RetireDue()
{
    // Calling the original from a mod detour can reenter a UI/world safe point with the detour's lease still held.
    // Start/prepare/resume can reenter one too, while this thread owns the swap gate. Poll returning does not release
    // any of those caller-owned locks. Keep the queue for the next genuinely lock-free point, and ignore late calls
    // after Stop (an already-admitted UI or world tick can still reach us during exit).
    if (g_stopping || t_depth || t_overflow || g_staging || t_swapping) return;
    // on_ready (StartMod, before StartWatcher): the main thread before the game's entry point, so before the first tick
    const bool direct = g_starting.load();
    g_retiring.drain(g_tokens, [direct](const void* token, KilnOwner owner, bool superseded) {
        const auto* g = static_cast<const Generation*>(token);
        const Generation* successor = superseded ? g->mod->active.load() : nullptr;
        const char* how = g_revoke ? g_revoke(owner, successor != g ? successor : nullptr, direct) : nullptr;
        Log("%s: generation %u stopped; %s", g->mod->info.name.c_str(), g->number,
            how ? how : "its Kiln owner stays (no revoker)");
    });
    if (g_retry) g_retry(); // the revokes a live world held back: now, if the player is in the main menu
}

// --- reload requests ---------------------------------------------------------------------------

DWORD WINAPI Watcher(void*)
{
    for (;;) {
        if (WaitForSingleObject(g_watcherStop, 250) != WAIT_TIMEOUT) return 0;
        for (auto& m : g_mods) {
            Mod& mod = *m;
            std::wstring request = mod.info.dir + L"reload";
            if (GetFileAttributesW(request.c_str()) == INVALID_FILE_ATTRIBUTES || !DeleteFileW(request.c_str()))
                continue;
            EnterCriticalSection(&g_pendingLock);
            bool busy = mod.pending != nullptr;
            LeaveCriticalSection(&g_pendingLock);
            if (busy) {
                Status(mod, "busy: a reload is already pending");
                continue;
            }
            std::string why;
            Generation* g = Load(mod, why); // outside the gate
            if (!g) {
                AcquireSRWLockShared(&g_pollLock);
                const Generation* activeGeneration = mod.active.load();
                const unsigned active = activeGeneration ? activeGeneration->number : 0;
                ReleaseSRWLockShared(&g_pollLock);
                Status(mod, "error: " + why + "; generation " + std::to_string(active) + " stays active");
                continue;
            }
            EnterCriticalSection(&g_pendingLock);
            mod.pending = g;
            LeaveCriticalSection(&g_pendingLock);
            Status(mod, "pending: generation " + std::to_string(g->number) + " waits for a safe point");
        }
        // The dedicated server has no UI frame; its mods keep no state tied to a thread. Retirement hands the owner's
        // revoke to Kiln's tick (bridge.h release), so this thread never revokes an owner itself.
        if (g_side == kGreeneyeServer) {
            Poll();
            RetireDue();
        }
    }
}

} // namespace

void Init(int side, const std::wstring& gameDir, bool hotReload, bool (*kilnCode)(uintptr_t, void*, size_t), size_t chunk)
{
    g_kilnCode = kilnCode;
    g_kilnCodeChunk = chunk;
    g_starting = true;
    g_stopping = false;
    g_side = side;
    g_gameDir = gameDir;
    g_hotReload = hotReload;
    InitializeCriticalSection(&g_pendingLock);
    InitializeCriticalSection(&g_keepLock);
    kgreeneye::names::table().set_code(&OriginalCode); // names of stubs, from the game's own code
    g_initialized = true;
}

std::string StartMod(const ModInfo& info, bool* started)
{
    if (started)
        *started = false;
    auto m = std::make_unique<Mod>();
    m->info = info;
    Mod& mod = *m;
    g_mods.push_back(std::move(m));
    std::string why;
    Generation* g = Load(mod, why);
    if (!g)
        return why;
    std::string outcome;
    Activate(g, outcome);
    bool ok = mod.active.load() == g;
    if (const std::string note = g->notes.Line(ok, CodeSource(), g->declined); !note.empty())
        Log("%s: %s", info.name.c_str(), note.c_str());
    RetireDue(); // a declined first start: what it registered with Kiln goes now (g_starting: on_ready, before the first tick)
    if (g_side == kGreeneyeClient && info.id == "quick-deposit") {
        auto state = [&](const char* id) {
            const uintptr_t at = kgreeneye::names::table().address_of(id);
            if (!at) return "not listed";
            for (const auto& s : g_slots)
                if (s->owner == &mod && !s->call && !s->staged && reinterpret_cast<uintptr_t>(s->target) == at)
                    return "hooked";
            return "not hooked";
        };
        const char* loop = state("ui.commandLoop");
        const char* dispatch = state("ui.dispatchCommand");
        Log("Quick Deposit startup: active=%s; UiCommandLoop=%s; UiDispatch=%s; code=%s; %s",
            ok ? "yes" : "no", loop, dispatch, CodeSource().c_str(), outcome.c_str());
    }
    if (started)
        *started = ok;
    if (g_hotReload)
        Status(mod, ok ? outcome : "error: " + outcome);
    return ok ? "started (" + outcome + ")" : outcome;
}

// --- greeneye\hooks.txt: every place patched for a Greeneye mod, who owns it, and what was there ------------------------
// Greeneye Loader 1.2.4's WriteHookList. A place where Kiln or a Kiln mod was first is no patch before a mod whose hook is
// one of Kiln's: the two are in one chain.
namespace {

std::string ModuleName(const void* p)
{
    uint8_t* base = nullptr;
    size_t size = 0;
    std::string name;
    return p && ModuleOf(static_cast<const uint8_t*>(p), base, size, name) ? name : "";
}

// Hooking libraries jump first to a small stub in allocated memory, which jumps on into the module. Follows such jumps
// (a few hops, readable memory only) to name that module.
std::string ModuleBehind(const void* p)
{
    for (int hop = 0; hop < 4 && p; ++hop) {
        std::string name = ModuleName(p);
        if (!name.empty())
            return name;
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            !(mbi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_READONLY | PAGE_READWRITE)) ||
            static_cast<const uint8_t*>(p) + 16 > static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize)
            return "";
        auto code = static_cast<const uint8_t*>(p);
        if (jumppatch::KindOf(code) == jumppatch::None)
            return "";
        p = jumppatch::Destination(code);
    }
    return "";
}

bool OnFunction(const Slot& s)
{
    return s.call && s.chained && s.link.route != record::Route::Call;
}

const uint8_t* HookAt(const Slot& s) { return OnFunction(s) ? s.reached : s.target; }

// Where the call or jump that was at HookAt(s) led, or null. A hook of Greeneye's own kept it (s.base): a "jmp [rip+x]"
// found there now jumps through a pointer that leads to our thunk. A link in Kiln's chain has Kiln's way on in s.base
// instead, so the saved bytes say it (a relative jump counts from the target, not from the copy).
const void* LedTo(const Slot& s)
{
    if (!s.chained)
        return s.base;
    int32_t d = 0;
    void* p = nullptr;
    switch (jumppatch::KindOf(s.saved)) {
    case jumppatch::MovRax:
        memcpy(&p, s.saved + 2, 8);
        return p;
    case jumppatch::Rel32:
        memcpy(&d, s.saved + 1, 4);
        return HookAt(s) + 5 + d;
    case jumppatch::RipIndirect:
        memcpy(&d, s.saved + 2, 4);
        return Copy(&p, HookAt(s) + 6 + d, sizeof(p)) ? p : nullptr;
    default:
        return nullptr;
    }
}

// What the line of s says about the bytes that were there when its hook was made; counted in `foreign`.
std::string Before(const Slot& s, std::map<std::string, unsigned>& foreign)
{
    const auto at = reinterpret_cast<uintptr_t>(HookAt(s));
    if (!InExe(at))
        return "";  // another DLL's code: there is no file view of it to compare with
    uint8_t own[32] = {};
    if (!s.length || !OriginalCode(at, own, s.length))
        return "  (could not compare with the exe on disk)";
    if (!memcmp(s.saved, own, s.length) || (s.behindKiln && s.chained))
        return "";
    const std::string mod = s.owner ? s.owner->info.name : "?";
    if (s.behindKiln)
        return ++foreign[mod + " behind Kiln"], "  << patched before us (Kiln's hook: the mod's jump goes in front of it)";
    const bool jump = (s.call && !OnFunction(s)) || jumppatch::KindOf(s.saved) != jumppatch::None;
    const std::string who = jump ? ModuleBehind(LedTo(s)) : "";
    ++foreign[mod + (who.empty() ? "" : " behind " + who)];
    if (!jump)
        return "  << changed before us (the bytes differ from the exe on disk)";
    return "  << patched before us" +
           (who.empty() ? std::string(" (goes to memory no module owns: another mod's hook)") : " (goes into " + who + ")");
}

}  // namespace

void WriteHookList()
{
    if (!g_initialized)
        return;
    // Slots remain resident. Snapshot their committed state under the same lock as
    // Describe, then release it before any file I/O or module lookup.
    std::vector<std::pair<const Slot*, bool>> installed;
    {
        struct ReadLock {
            ReadLock() { AcquireSRWLockShared(&g_pollLock); }
            ~ReadLock() { ReleaseSRWLockShared(&g_pollLock); }
        } lock;
        for (const auto& s : g_slots)
            if (!s->staged) installed.emplace_back(s.get(), s->passing);
    }
    const std::wstring dir = g_gameDir + L"greeneye";
    CreateDirectoryW(dir.c_str(), nullptr);  // there already for folder mods and the launcher's copies
    FILE* out = _wfsopen((dir + L"\\hooks.txt").c_str(), L"w", _SH_DENYWR);
    if (!out) {
        Log("hooks.txt: could not write it in greeneye\\");
        return;
    }
    fputs("# Every place in the game's code patched for a Greeneye mod (Greeneye Adapter), and the mod that owns it.\n"
          "# \"before us\": the bytes there were not the game's own when the hook was made, so another mod, a tool or Kiln\n"
          "# patched that place first (the hook goes behind the jump it finds). A hook that is one of Kiln's joins Kiln's\n"
          "# chain there, which is no patch before it. A pass-through still leads to the next hook or the game after a reload.\n",
          out);
    PrepareCode();
    const auto base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    std::vector<const uint8_t*> seen;
    unsigned places = 0;
    std::map<std::string, unsigned> foreign; // "Quick Deposit behind creative.dll" -> places
    for (const auto& [sp, passing] : installed) {
        const Slot& s = *sp;
        const auto* at = HookAt(s);
        const bool first = std::find(seen.begin(), seen.end(), at) == seen.end();
        const std::string owner = s.owner ? s.owner->info.name : "?";
        uint8_t* dll = nullptr;
        size_t size = 0;
        std::string name = "exe";
        if (!InExe(reinterpret_cast<uintptr_t>(at)) && !ModuleOf(at, dll, size, name))
            name = "exe", dll = nullptr;
        fprintf(out, "%s+0x%06llx", name.c_str(), static_cast<unsigned long long>(at - (dll ? dll : base)));
        if (OnFunction(s))
            fprintf(out, "  hook  %s  (call left intact at exe+0x%06llx)", owner.c_str(),
                    static_cast<unsigned long long>(s.target - base));
        else
            fprintf(out, "  %-4s %2zu bytes  %s", s.call ? "call" : "hook", s.length, owner.c_str());
        if (passing) fputs("  (pass-through)", out);
        if (!first) {
            fputs("  (also hooked by a mod listed above)\n", out);
            continue;
        }
        seen.push_back(at);
        ++places;
        fprintf(out, "%s\n", Before(s, foreign).c_str());
    }
    fclose(out);
    std::string summary;
    unsigned before = 0;
    for (const auto& [who, count] : foreign) {
        summary += (summary.empty() ? "" : ", ") + who + (count > 1 ? " (" + std::to_string(count) + ")" : "");
        before += count;
    }
    if (summary.empty())
        Log("hooks.txt: %u places patched, none patched by anything else first", places);
    else
        Log("hooks.txt: %u places patched; %u of them were patched by something else first: %s", places, before, summary.c_str());
}

void StartWatcher()
{
    g_starting = false;
    if (!g_hotReload)
        return;
    g_watcherStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE t = g_watcherStop ? CreateThread(nullptr, 0, Watcher, nullptr, 0, nullptr) : nullptr;
    if (!t) {
        Log("hot reload: could not start the reload watcher (error %lu)", GetLastError());
        return;
    }
    CloseHandle(t);
    Log("hot reload: watching <mod folder>\\reload");
}

void PollFromKiln()
{
    if (!g_hotReload || g_starting || g_stopping) return;
    try {
        Poll();
        RetireDue();
    } catch (...) {
        // Never unwind into Kiln's UI or world tick. /EHa brings hardware faults here too, and what they left locked
        // stays locked: say so, once, instead of a reload that silently never comes.
        static std::atomic<bool> said{false};
        if (!said.exchange(true)) Log("hot reload: a reload failed inside the adapter; restart the game to load new builds");
    }
}

void SetNote(NoteFn fn) { g_note = fn; }

void SetRevoke(RevokeFn fn) { g_revoke = fn; }

void SetRetry(RetryFn fn) { g_retry = fn; }

void SetChain(const ChainFns* fns) { g_chain = fns && fns->place && fns->remove ? fns : nullptr; }

void Stop()
{
    g_stopping = true;
    if (g_watcherStop) SetEvent(g_watcherStop);
}

std::vector<ModState> Describe()
{
    std::vector<ModState> out;
    if (!g_initialized) return out;
    AcquireSRWLockShared(&g_pollLock);
    EnterCriticalSection(&g_pendingLock);
    AcquireSRWLockShared(&g_slotsLock);
    for (auto& m : g_mods) {
        ModState st;
        st.id = m->info.id;
        const Generation* active = m->active.load();
        st.generation = active ? active->number : 0;
        st.generations = static_cast<unsigned>(m->generations.size());
        st.hotApi = active && active->api;
        for (auto& s : g_slots) {
            st.hooks += s->owner == m.get();
            st.chained += s->owner == m.get() && s->chained;
        }
        out.push_back(std::move(st));
    }
    ReleaseSRWLockShared(&g_slotsLock);
    LeaveCriticalSection(&g_pendingLock);
    ReleaseSRWLockShared(&g_pollLock);
    return out;
}

uint8_t* FindForTest(const char* pattern)
{
    return Find(pattern, nullptr);
}

void ReadForTest(const void* p, void* out, size_t n)
{
    Read(p, out, n);
}

bool ModOfToken(const void* token, std::string* mod_id) { return g_tokens.find(token, mod_id); }

KilnResult OwnerOfToken(const void* token, KilnOwner* out, KilnOwner (*make)(const std::string& mod_id))
{
    return g_tokens.owner(token, out, make);
}

const char* ModOfAddress(uintptr_t at) noexcept
{
    if (!at) return nullptr;
    const size_t n = g_modRangeCount.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; ++i)
        if (at >= g_modRanges[i].lo && at < g_modRanges[i].hi)
            return g_modRanges[i].id;
    return nullptr;
}

bool JumpBeforeKiln(uintptr_t target) noexcept
{
    AcquireSRWLockShared(&g_slotsLock);
    const bool found = OwnJumpInFront(reinterpret_cast<const uint8_t*>(target));
    ReleaseSRWLockShared(&g_slotsLock);
    return found;
}

} // namespace hot
