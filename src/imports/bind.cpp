// SPDX-License-Identifier: MIT
#include "bind.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <utility>
#include <vector>

#include "../input/pad.h"
#include "../record.h"
#ifdef _WIN32
#include "../input/keys.h"
#include "../input/state.h"
#include "../input/window.h"
#endif
#include "hook.h"
#include "pe_imports.h"
#include "targets.h"

namespace kgreeneye::imports {

namespace {

constexpr const char* kListens = "listens to the game window itself";

// Who a thunk belongs to. `id` is set before the first thunk that reads it is bound, and never changes.
struct Who {
    std::string id;
    std::atomic<unsigned> generation{0};
    std::atomic<uint32_t> noted{0};  // finds and reads noted in this generation
};

Watch g_watch;
std::array<Who, kWatched> g_who;
HMODULE g_self = nullptr;
BOOLEAN(NTAPI* g_shutting_down)() = nullptr;
uint8_t* (*g_find)(const char*, void*) = nullptr;  // the loader's host->find and host->read: set at the first mod, then only read
void (*g_read)(const void*, void*, size_t) = nullptr;

// At the game's exit the loader lock is held and other threads are gone, maybe with a lock of ours or Kiln's: only pass through.
bool watching() { return !g_shutting_down || !g_shutting_down(); }
#ifdef _WIN32
// Without kiln.ui (a server, an older Kiln) there is nothing to withhold: the mods talk to Windows itself.
bool filtering() { return input::available() && watching(); }
#endif

bool own_process(HANDLE process) { return process == GetCurrentProcess() || GetProcessId(process) == GetCurrentProcessId(); }

bool read_live(uintptr_t at, void* out, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), out, n, &got) && got == n;
}

void changed(const patches::Change& c) {
    const Who& who = g_who[static_cast<size_t>(c.mod)];
    if (g_watch.changed) g_watch.changed(who.id, who.generation.load(), c);
}

void unwatched(int mod) {
    const Who& who = g_who[static_cast<size_t>(mod)];
    record::noted(who.id, who.generation.load(), "opened a large part of the game's code for writing; not every change there is listed");
}

// --- what the bound functions do ----------------------------------------------------------------

// Threads the calling one has suspended and not let go. While there are any, nothing here may wait for a lock or ask for
// memory (patches.h, hold).
thread_local unsigned t_stopped = 0;

bool opening(int mod, uintptr_t at, size_t n, patches::Step what) {
    if (!t_stopped) return patches::opening(mod, at, n);
    patches::hold(mod, at, n, what);
    return false;
}

void touched(int mod, uintptr_t at, size_t n, bool keep) {
    if (t_stopped) patches::hold(mod, at, n, keep ? patches::Step::Touched : patches::Step::Closed);
    else patches::touched(mod, at, n, keep);
}

DWORD WINAPI Suspend(HANDLE thread) {
    const DWORD before = SuspendThread(thread);
    if (before != static_cast<DWORD>(-1)) ++t_stopped;
    return before;
}

DWORD WINAPI Resume(HANDLE thread) {
    const DWORD before = ResumeThread(thread);
    const DWORD error = GetLastError();
    if (before && before != static_cast<DWORD>(-1) && t_stopped && !--t_stopped) patches::release();
    SetLastError(error);
    return before;
}

BOOL protect(int mod, HANDLE process, LPVOID at, SIZE_T n, DWORD how, PDWORD old) {
    const bool watch = own_process(process) && watching();
    const auto a = reinterpret_cast<uintptr_t>(at);
    if (watch && patches::writable(how)) opening(mod, a, n, patches::Step::Opening);
    const BOOL ok = VirtualProtectEx(process, at, n, how, old);
    const DWORD error = GetLastError();
    if (watch && n) touched(mod, a, n, ok && patches::writable(how));
    SetLastError(error);
    return ok;
}

BOOL write(int mod, HANDLE process, LPVOID at, LPCVOID from, SIZE_T n, SIZE_T* written) {
    const bool watch = own_process(process) && watching();
    const auto a = reinterpret_cast<uintptr_t>(at);
    const bool open = watch && opening(mod, a, n, patches::Step::Writing);
    const BOOL ok = WriteProcessMemory(process, at, from, n, written);
    const DWORD error = GetLastError();
    if (watch && n && !t_stopped) touched(mod, a, n, open);  // else a part of the held step
    SetLastError(error);
    return ok;
}

BOOL flush(int mod, HANDLE process, LPCVOID at, SIZE_T n) {
    const BOOL ok = FlushInstructionCache(process, at, n);
    const DWORD error = GetLastError();
    if (own_process(process) && watching() && (!at || n))
        touched(mod, reinterpret_cast<uintptr_t>(at), at ? n : 0, true);
    SetLastError(error);
    return ok;
}

void listens(size_t mod) {
    const DWORD error = GetLastError();
    if (watching() && !t_stopped) record::noted(g_who[mod].id, g_who[mod].generation.load(), kListens);
    SetLastError(error);
}

// host->find and host->read, noted: patterns, and calls read out of the code. Nothing read from data is looked at.
bool room(size_t mod) { return !t_stopped && g_who[mod].noted.load(std::memory_order_relaxed) < kNotedReads; }

bool in_text(uintptr_t at, size_t n) {
    return at >= g_watch.text && g_watch.text_size >= n && at - g_watch.text <= g_watch.text_size - n;
}

void note_find(size_t mod, const char* pattern, const uint8_t* found) {
    if (!room(mod)) return;
    g_who[mod].noted.fetch_add(1, std::memory_order_relaxed);
    record::looked_up(g_who[mod].id, g_who[mod].generation.load(), pattern, reinterpret_cast<uintptr_t>(found));
}

void note_read(size_t mod, const void* p, const void* out, size_t n) {
    if (!room(mod)) return;
    uintptr_t at = reinterpret_cast<uintptr_t>(p);
    uint8_t call[5] = {};
    if (n >= 5 && in_text(at, 5)) {
        std::memcpy(call, out, 5);
    } else if (n == 4 && in_text(at - 1, 5)) {
        // The operand alone: the opcode before it is the exe's own.
        if (!g_watch.original || !g_watch.original(--at, call, 1)) return;
        std::memcpy(call + 1, out, 4);
    } else {
        return;
    }
    if (call[0] != 0xE8 && call[0] != 0xE9) return;
    g_who[mod].noted.fetch_add(1, std::memory_order_relaxed);
    record::read_code(g_who[mod].id, g_who[mod].generation.load(), at, call, 5);
}

// --- one set of functions per watched mod: a call may be a jump from the mod's code, so the return address says nothing ----

template <size_t I>
struct Thunks {
    static BOOL WINAPI Protect(LPVOID at, SIZE_T n, DWORD how, PDWORD old) {
        return protect(static_cast<int>(I), GetCurrentProcess(), at, n, how, old);
    }
    static BOOL WINAPI ProtectEx(HANDLE process, LPVOID at, SIZE_T n, DWORD how, PDWORD old) {
        return protect(static_cast<int>(I), process, at, n, how, old);
    }
    static BOOL WINAPI Write(HANDLE process, LPVOID at, LPCVOID from, SIZE_T n, SIZE_T* written) {
        return write(static_cast<int>(I), process, at, from, n, written);
    }
    static BOOL WINAPI Flush(HANDLE process, LPCVOID at, SIZE_T n) { return flush(static_cast<int>(I), process, at, n); }
    static HHOOK WINAPI WindowsHookA(int hook, HOOKPROC fn, HINSTANCE module, DWORD thread) {
#ifdef _WIN32
        const HHOOK h = (filtering() && !t_stopped)
                            ? input::window::set_windows_hook(hook, fn, module, thread, false, g_self)
                            : SetWindowsHookExA(hook, fn, module, thread);
#else
        const HHOOK h = SetWindowsHookExA(hook, fn, module, thread);
#endif
        if (h) listens(I);
        return h;
    }
    static HHOOK WINAPI WindowsHookW(int hook, HOOKPROC fn, HINSTANCE module, DWORD thread) {
#ifdef _WIN32
        const HHOOK h = (filtering() && !t_stopped)
                            ? input::window::set_windows_hook(hook, fn, module, thread, true, g_self)
                            : SetWindowsHookExW(hook, fn, module, thread);
#else
        const HHOOK h = SetWindowsHookExW(hook, fn, module, thread);
#endif
        if (h) listens(I);
        return h;
    }
    static LONG_PTR WINAPI WindowLongA(HWND window, int index, LONG_PTR value) {
        const LONG_PTR before = SetWindowLongPtrA(window, index, value);
        if (index == GWLP_WNDPROC) listens(I);
        return before;
    }
    static LONG_PTR WINAPI WindowLongW(HWND window, int index, LONG_PTR value) {
        const LONG_PTR before = SetWindowLongPtrW(window, index, value);
        if (index == GWLP_WNDPROC) listens(I);
        return before;
    }
    static uint8_t* Find(const char* pattern, void* module) {
        uint8_t* found = g_find(pattern, module);
        note_find(I, pattern, found);
        return found;
    }
    static void Read(const void* p, void* out, size_t n) {
        g_read(p, out, n);
        note_read(I, p, out, n);
    }
};

struct Table {
    void *protect, *protectEx, *write, *flush, *hookA, *hookW, *longA, *longW;
    decltype(&Thunks<0>::Find) find;
    decltype(&Thunks<0>::Read) read;
};

template <size_t I>
Table table() {
    using T = Thunks<I>;
    auto p = [](auto fn) { return reinterpret_cast<void*>(fn); };
    return {p(&T::Protect), p(&T::ProtectEx), p(&T::Write),       p(&T::Flush),       p(&T::WindowsHookA),
            p(&T::WindowsHookW), p(&T::WindowLongA), p(&T::WindowLongW), &T::Find, &T::Read};
}

template <size_t... I>
std::array<Table, sizeof...(I)> tables(std::index_sequence<I...>) {
    return {table<I>()...};
}
const std::array<Table, kWatched> g_tables = tables(std::make_index_sequence<kWatched>{});

#ifdef _WIN32
// Per-loaded-DLL thunks for SetWindowLongPtr/GetWindowLongPtr so two generations of the same mod stay distinct during
// and after a hot reload (old generation stays wrapped and still sees its own proc; new generation sees the old wrapper).
constexpr size_t kCallers = 256;
std::atomic<uint32_t> g_next_caller{0};
std::array<std::atomic<size_t>, kCallers> g_caller_mod{};

template <size_t C>
struct CallerThunks {
    static LONG_PTR WINAPI WindowLongA(HWND window, int index, LONG_PTR value) {
        const LONG_PTR before = (filtering() && !t_stopped)
                                    ? input::window::set_window_long_ptr(static_cast<uint32_t>(C + 1), window, index, value, false)
                                    : SetWindowLongPtrA(window, index, value);
        if (index == GWLP_WNDPROC) listens(g_caller_mod[C].load(std::memory_order_acquire));
        return before;
    }
    static LONG_PTR WINAPI WindowLongW(HWND window, int index, LONG_PTR value) {
        const LONG_PTR before = (filtering() && !t_stopped)
                                    ? input::window::set_window_long_ptr(static_cast<uint32_t>(C + 1), window, index, value, true)
                                    : SetWindowLongPtrW(window, index, value);
        if (index == GWLP_WNDPROC) listens(g_caller_mod[C].load(std::memory_order_acquire));
        return before;
    }
    static LONG_PTR WINAPI GetWindowLongA(HWND window, int index) {
        return (filtering() && !t_stopped)
                   ? input::window::get_window_long_ptr(static_cast<uint32_t>(C + 1), window, index, false)
                   : GetWindowLongPtrA(window, index);
    }
    static LONG_PTR WINAPI GetWindowLongW(HWND window, int index) {
        return (filtering() && !t_stopped)
                   ? input::window::get_window_long_ptr(static_cast<uint32_t>(C + 1), window, index, true)
                   : GetWindowLongPtrW(window, index);
    }
};

struct CallerTable {
    void *longA, *longW, *getLongA, *getLongW;
};

template <size_t C>
CallerTable caller_table() {
    using T = CallerThunks<C>;
    auto p = [](auto fn) { return reinterpret_cast<void*>(fn); };
    return {p(&T::WindowLongA), p(&T::WindowLongW), p(&T::GetWindowLongA), p(&T::GetWindowLongW)};
}

template <size_t... C>
std::array<CallerTable, sizeof...(C)> caller_tables(std::index_sequence<C...>) {
    return {caller_table<C>()...};
}
const std::array<CallerTable, kCallers> g_caller_tables = caller_tables(std::make_index_sequence<kCallers>{});

BOOL WINAPI UnhookHook(HHOOK hook) {
    return (filtering() && !t_stopped) ? input::window::unhook_windows_hook(hook) : UnhookWindowsHookEx(hook);
}
SHORT WINAPI AsyncKeyState(int vk) { return filtering() ? input::keys::async_key_state(vk) : GetAsyncKeyState(vk); }
SHORT WINAPI KeyState(int vk) { return filtering() ? input::keys::key_state(vk) : GetKeyState(vk); }
BOOL WINAPI KeyboardState(PBYTE out) { return filtering() ? input::keys::keyboard_state(out) : GetKeyboardState(out); }
#else
struct CallerTable {};
#endif

// The bridge lookup needs no context.
HMODULE WINAPI ModuleHandleA(LPCSTR name) { return names_bridge(name) ? g_self : GetModuleHandleA(name); }
HMODULE WINAPI ModuleHandleW(LPCWSTR name) { return names_bridge(name) ? g_self : GetModuleHandleW(name); }
// Ex with the bridge's name: the same flags, asked by an address inside the adapter.
BOOL WINAPI ModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out) {
    if (!(flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) && names_bridge(name))
        return GetModuleHandleExA(flags | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCSTR>(&ModuleHandleA), out);
    return GetModuleHandleExA(flags, name, out);
}
BOOL WINAPI ModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out) {
    if (!(flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) && names_bridge(name))
        return GetModuleHandleExW(flags | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&ModuleHandleA), out);
    return GetModuleHandleExW(flags, name, out);
}
FARPROC WINAPI ProcAddress(HMODULE module, LPCSTR name) {
    FARPROC real = GetProcAddress(module, name);
    if (real && reinterpret_cast<uintptr_t>(name) > 0xFFFF && std::strcmp(name, "joyGetPosEx") == 0 &&
        input::g_wrap_joy_get_pos_ex)
        return reinterpret_cast<FARPROC>(input::g_wrap_joy_get_pos_ex(reinterpret_cast<void*>(real)));
    return real;
}

// The adapter's function for an import named `name`; null: left alone. `t`: null for a mod that is not watched.
void* ours(const std::string& name, const Table* t, const CallerTable* c) {
    auto p = [](auto fn) { return reinterpret_cast<void*>(fn); };
    if (name == "GetModuleHandleA") return p(&ModuleHandleA);
    if (name == "GetModuleHandleW") return p(&ModuleHandleW);
    if (name == "GetModuleHandleExA") return p(&ModuleHandleExA);
    if (name == "GetModuleHandleExW") return p(&ModuleHandleExW);
    if (!t) return nullptr;
    if (name == "GetProcAddress" && input::g_wrap_joy_get_pos_ex) return p(&ProcAddress);
    if (name == "VirtualProtect") return t->protect;
    if (name == "VirtualProtectEx") return t->protectEx;
    if (name == "WriteProcessMemory") return t->write;
    if (name == "FlushInstructionCache") return t->flush;
    if (name == "SuspendThread") return p(&Suspend);
    if (name == "ResumeThread") return p(&Resume);
    if (name == "SetWindowsHookExA") return t->hookA;
    if (name == "SetWindowsHookExW") return t->hookW;
#ifdef _WIN32
    if (name == "UnhookWindowsHookEx") return p(&UnhookHook);
    if (name == "GetAsyncKeyState") return p(&AsyncKeyState);
    if (name == "GetKeyState") return p(&KeyState);
    if (name == "GetKeyboardState") return p(&KeyboardState);
    if (name == "SetWindowLongPtrA") return c ? c->longA : t->longA;
    if (name == "SetWindowLongPtrW") return c ? c->longW : t->longW;
    if (name == "GetWindowLongPtrA") return c ? c->getLongA : nullptr;
    if (name == "GetWindowLongPtrW") return c ? c->getLongW : nullptr;
#else
    (void)c;
    if (name == "SetWindowLongPtrA") return t->longA;
    if (name == "SetWindowLongPtrW") return t->longW;
#endif
    return nullptr;
}

// --- binding ------------------------------------------------------------------------------------

bool parse(const uint8_t* image, size_t size, std::vector<Import>* out, std::string* why) {
    __try {
        return read_imports(image, size, *out, *why);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

size_t size_of(const uint8_t* image) {
    __try {
        return image_size(image, 0x1000);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool set(void** slot, void* value) {
    MEMORY_BASIC_INFORMATION at{};
    const bool code = VirtualQuery(slot, &at, sizeof(at)) && (at.Protect & 0xF0);  // the PAGE_EXECUTE_ values
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(*slot), code ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &old)) return false;
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(*slot), old, &old);
    return true;
}

void bind_mod(const Loaded& mod, const Table* t, const CallerTable* c) {
    auto* image = static_cast<uint8_t*>(mod.module);
    const size_t size = size_of(image);
    std::vector<Import> imports;
    std::string why = "not a 64-bit PE image";
    if (!size || !parse(image, size, &imports, &why)) {
        record::noted(mod.id, mod.generation, "its import table could not be read: its own code changes are not listed");
        if (g_watch.log) g_watch.log(mod.id + ": its import table could not be read (" + why + "); its own code changes are not listed");
        return;
    }
    size_t failed = 0;
    for (const Import& imp : imports) {
        if (!watched_dll(imp.dll)) continue;
        if (void* fn = ours(imp.name, t, c))
            if (!set(reinterpret_cast<void**>(image + imp.slot), fn)) ++failed;
    }
    if (failed && g_watch.log) g_watch.log(mod.id + ": " + std::to_string(failed) + " of its imports could not be changed");
}

void loaded(const Loaded& mod) {
    try {
        const Table* t = nullptr;
        const CallerTable* c = nullptr;
        if (mod.index < kWatched) {
            Who& who = g_who[mod.index];
            if (who.id.empty()) who.id = mod.id;
            if (who.id == mod.id) {
                who.generation.store(mod.generation);
                who.noted.store(0);
                t = &g_tables[mod.index];
                if (!g_find) g_find = *mod.find, g_read = *mod.read;
                *mod.find = t->find;
                *mod.read = t->read;
#ifdef _WIN32
                const uint32_t slot = g_next_caller.fetch_add(1, std::memory_order_relaxed);
                if (slot < kCallers) {
                    g_caller_mod[slot].store(mod.index, std::memory_order_release);
                    c = &g_caller_tables[slot];
                }
#endif
            }
        }
        if (!t) record::noted(mod.id, mod.generation, "not watched: too many mods");
        bind_mod(mod, t, c);
    } catch (...) {
        // Without memory the mod starts with its imports as they are.
    }
}

}  // namespace

void install(const Watch& watch) {
    g_watch = watch;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ModuleHandleA), &g_self);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        g_shutting_down = reinterpret_cast<BOOLEAN(NTAPI*)()>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlDllShutdownInProgress")));
    patches::Env env;
    env.text = watch.text;
    env.text_size = watch.text_size;
    env.read = &read_live;
    env.original = watch.original;
    env.kilns = watch.kilns;
    env.changed = &changed;
    env.unwatched = &unwatched;
    patches::setup(env);
    on_loaded = &loaded;
}

void settle(size_t index) {
    if (index < kWatched) patches::settle(static_cast<int>(index));
}

}  // namespace kgreeneye::imports
