// SPDX-License-Identifier: MIT
// src/imports/bind.cpp on a fake Windows (fake_win/): which entries of a mod's import table change, that each still does
// what Windows does, and what the adapter notes of it.
#include <windows.h>

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "../src/imports/bind.h"
#include "../src/imports/hook.h"
#include "../src/record.h"
#include "record_pe.h"

using namespace kgreeneye;

static int failed = 0, checks = 0;
static void check(bool ok, const char* what) {
    ++checks;
    if (!ok) std::printf("FAIL %s\n", what);
    failed += !ok;
}

static uint8_t g_text[0x1000], g_exe[0x1000];  // the game's code, live and in the exe file

static thread_local size_t t_news = 0;  // how often this thread asked for memory
void* operator new(size_t n) {
    ++t_news;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

struct Told {
    std::string id;
    unsigned generation;
    patches::Change change;
};
static std::mutex g_told_mu;
static std::vector<Told> g_told;
static std::vector<std::string> g_log;

static uint8_t* loader_find(const char* pattern, void*) { return pattern && pattern[0] == '4' ? g_text + 0x100 : nullptr; }
static void loader_read(const void* at, void* out, size_t n) { std::memcpy(out, at, n); }

using Protect = BOOL (*)(LPVOID, SIZE_T, DWORD, PDWORD);
using ProtectEx = BOOL (*)(HANDLE, LPVOID, SIZE_T, DWORD, PDWORD);
using Write = BOOL (*)(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*);
using Flush = BOOL (*)(HANDLE, LPCVOID, SIZE_T);
using Thread = DWORD (*)(HANDLE);
using HandleA = HMODULE (*)(LPCSTR);
using HandleW = HMODULE (*)(LPCWSTR);
using HandleExA = BOOL (*)(DWORD, LPCSTR, HMODULE*);
using HandleExW = BOOL (*)(DWORD, LPCWSTR, HMODULE*);
using WindowsHook = HHOOK (*)(int, HOOKPROC, HINSTANCE, DWORD);
using WindowLong = LONG_PTR (*)(HWND, int, LONG_PTR);

#define K32 "KERNEL32.dll!"
#define API "api-ms-win-core-processthreads-l1-1-0.dll!"
#define U32 "USER32.dll!"

struct Mod {
    std::string id;
    testpe::Image image = testpe::make({
        {"KERNEL32.dll",
         {"GetModuleHandleA", "GetModuleHandleW", "GetModuleHandleExA", "GetModuleHandleExW", "GetProcAddress", "VirtualProtect",
          "VirtualProtectEx", "WriteProcessMemory", "#5"}},
        {"api-ms-win-core-processthreads-l1-1-0.dll", {"FlushInstructionCache", "SuspendThread", "ResumeThread"}},
        {"USER32.dll", {"SetWindowsHookExA", "SetWindowsHookExW", "SetWindowLongPtrA", "SetWindowLongPtrW"}, true},
        {"ntdll.dll", {"VirtualProtect"}},  // not a DLL whose functions are bound
    });
    std::vector<uint8_t> unbound = image.bytes;
    uint8_t* (*find)(const char*, void*) = nullptr;
    void (*read)(const void*, void*, size_t) = nullptr;

    void load(size_t index, unsigned generation) {
        find = &loader_find;  // as a new GreeneyeHost has them
        read = &loader_read;
        imports::on_loaded({image.bytes.data(), id, index, generation, &find, &read});
    }
    bool changed(const std::string& key) const {
        const uint32_t at = image.slot(key);
        return at && std::memcmp(image.bytes.data() + at, unbound.data() + at, 8) != 0;
    }
    template <class Fn>
    Fn fn(const std::string& key) const {
        uint64_t v = 0;
        std::memcpy(&v, image.bytes.data() + image.slot(key), 8);
        return reinterpret_cast<Fn>(static_cast<uintptr_t>(v));
    }
};

static size_t notes_of(const std::string& id, const std::string& text) {
    size_t n = 0;
    for (const record::Note& note : record::snapshot().notes) n += note.mod == id && note.text.find(text) != std::string::npos;
    return n;
}

static uintptr_t addr(const void* p) { return reinterpret_cast<uintptr_t>(p); }

// Another thread that holds the adapter's lock: it stays in here until it is let go.
static std::atomic<bool> g_in_lock{false}, g_let_go{false};
static thread_local bool t_stays = false;
static bool original(uintptr_t at, void* out, size_t n) {
    if (t_stays) {
        g_in_lock = true;
        while (!g_let_go) std::this_thread::yield();
    }
    return std::memcpy(out, g_exe + (at - addr(g_text)), n), true;
}

int main() {
    alarm(60);  // a lock taken where none may be: the test would wait for good
    for (size_t i = 0; i < sizeof g_text; ++i) g_text[i] = g_exe[i] = static_cast<uint8_t>(i * 3);
    imports::Watch watch;
    watch.text = addr(g_text);
    watch.text_size = sizeof g_text;
    watch.original = &original;
    watch.changed = [](const std::string& id, unsigned generation, const patches::Change& c) {
        std::lock_guard lock(g_told_mu);
        g_told.push_back({id, generation, c});
    };
    watch.log = [](const std::string& line) { g_log.push_back(line); };
    imports::install(watch);
    check(imports::on_loaded != nullptr, "the loader is told of");

    Mod a{"mod-a"};
    a.load(0, 1);
    for (const char* key : {K32 "GetModuleHandleA", K32 "GetModuleHandleW", K32 "GetModuleHandleExA", K32 "GetModuleHandleExW",
                            K32 "VirtualProtect", K32 "VirtualProtectEx", K32 "WriteProcessMemory", API "FlushInstructionCache",
                            U32 "SetWindowsHookExA", U32 "SetWindowsHookExW", U32 "SetWindowLongPtrA", U32 "SetWindowLongPtrW"})
        check(a.changed(key), key);
    check(!a.changed(K32 "GetProcAddress") && !a.changed("ntdll.dll!VirtualProtect") && !a.changed(K32 "#5"),
          "every other import is left alone");
    check(a.find != &loader_find && a.read != &loader_read, "find and read go through the adapter");

    // --- the bridge's module -------------------------------------------------------------------
    fake = Fake{};
    const auto handle_w = a.fn<HandleW>(K32 "GetModuleHandleW");
    check(handle_w(L"kiln-greeneye.dll") == kAdapterModule && handle_w(L"C:\\x\\KILN-GREENEYE") == kAdapterModule &&
              a.fn<HandleA>(K32 "GetModuleHandleA")("kiln-greeneye") == kAdapterModule && fake.module_calls == 0,
          "the bridge is the adapter");
    check(handle_w(L"user32.dll") == kOtherModule && !handle_w(nullptr) && fake.module_calls == 2, "other names are Windows's");
    HMODULE out = nullptr;
    a.fn<HandleExW>(K32 "GetModuleHandleExW")(GET_MODULE_HANDLE_EX_FLAG_PIN, L"kiln-greeneye.dll", &out);
    check(out == kAdapterModule && fake.last_flags == (GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS),
          "Ex keeps the caller's flags");
    a.fn<HandleExA>(K32 "GetModuleHandleExA")(0, "other.dll", &out);
    check(out == kOtherModule && fake.last_flags == 0, "Ex for another module");

    // --- the mod's own changes of the code -----------------------------------------------------
    const auto protect = a.fn<Protect>(K32 "VirtualProtect");
    DWORD old = 0;
    fake = Fake{};
    check(protect(g_text + 0x200, 8, PAGE_EXECUTE_READWRITE, &old) && old == PAGE_EXECUTE_READ, "Windows answers");
    g_text[0x200] = g_text[0x201] = 0x90;
    check(g_told.empty(), "not told while it is written");
    protect(g_text + 0x200, 8, PAGE_EXECUTE_READ, &old);
    check(fake.protects == 2 && g_told.size() == 1 && g_told[0].id == "mod-a" && g_told[0].generation == 1 &&
              g_told[0].change.at == addr(g_text + 0x200) && g_told[0].change.after.size() == 2,
          "told when the code closes");

    a.fn<ProtectEx>(K32 "VirtualProtectEx")(reinterpret_cast<HANDLE>(5), g_text + 0x280, 8, PAGE_EXECUTE_READWRITE, &old);
    g_text[0x280] = 0x90;
    a.fn<ProtectEx>(K32 "VirtualProtectEx")(reinterpret_cast<HANDLE>(5), g_text + 0x280, 8, PAGE_EXECUTE_READ, &old);
    check(g_told.size() == 1, "another process's memory is not the game's");

    const uint8_t jump[5] = {0xE9, 0x71, 0x72, 0x73, 0x74};
    a.fn<Write>(K32 "WriteProcessMemory")(GetCurrentProcess(), g_text + 0x300, jump, sizeof jump, nullptr);
    check(fake.writes == 1 && g_told.size() == 2 && g_told[1].change.after.size() == 5 && g_told[1].change.after[0] == 0xE9,
          "told after WriteProcessMemory");

    protect(g_text + 0x400, 16, PAGE_EXECUTE_READWRITE, &old);
    g_text[0x400] = 0x91;
    a.fn<Flush>(API "FlushInstructionCache")(GetCurrentProcess(), g_text + 0x400, 16);
    check(fake.flushes == 1 && g_told.size() == 3, "told at a flush");
    protect(g_text + 0x400, 16, PAGE_EXECUTE_READ, &old);
    check(g_told.size() == 3, "and not again at the close");

    protect(g_text + 0x500, 16, PAGE_EXECUTE_READWRITE, &old);
    g_text[0x500] = 0x92;
    imports::settle(0);
    check(g_told.size() == 4, "what stayed open is told after the start");

    // --- the game window -----------------------------------------------------------------------
    const auto window = a.fn<WindowLong>(U32 "SetWindowLongPtrW");
    check(window(nullptr, -21, 0) == 7 && notes_of("mod-a", "window") == 0, "other window data is no listening");
    check(window(nullptr, GWLP_WNDPROC, 0) == 7 && notes_of("mod-a", "listens to the game window itself") == 1,
          "a window procedure of its own");
    a.fn<WindowLong>(U32 "SetWindowLongPtrA")(nullptr, GWLP_WNDPROC, 0);
    a.fn<WindowsHook>(U32 "SetWindowsHookExA")(3, nullptr, nullptr, 0);
    check(fake.hooks == 1 && fake.longs == 3 && notes_of("mod-a", "window") == 1, "said once");

    // --- what it looks up and reads ------------------------------------------------------------
    check(a.find("48 8B 05", nullptr) == g_text + 0x100 && !a.find("DE AD", nullptr), "the loader's find answers");
    const int32_t rel = 0x100;
    g_text[0x600] = g_exe[0x600] = 0xE8;
    std::memcpy(g_text + 0x601, &rel, 4);
    uint8_t got[5] = {};
    a.read(g_text + 0x600, got, 5);
    check(got[0] == 0xE8, "the loader's read reads");
    a.read(g_text + 0x601, got, 4);  // the operand alone
    a.read(g_exe, got, 5);           // not the game's code
    a.read(g_text + 0x700, got, 5);  // no call there
    const record::Snapshot seen = record::snapshot();
    check(seen.lookups.size() == 2 && seen.lookups[0].mod == "mod-a" && seen.lookups[0].generation == 1 &&
              seen.lookups[0].at == addr(g_text + 0x100),
          "lookups with the mod's name");
    check(seen.calls.size() == 1 && seen.calls[0].at == addr(g_text + 0x600) && seen.calls[0].function == addr(g_text + 0x705) &&
              seen.calls[0].count == 2,
          "calls read out of the code");

    // --- a reload and another mod --------------------------------------------------------------
    a.load(0, 2);
    a.fn<Write>(K32 "WriteProcessMemory")(GetCurrentProcess(), g_text + 0x800, jump, sizeof jump, nullptr);
    check(g_told.size() == 5 && g_told[4].id == "mod-a" && g_told[4].generation == 2, "the new generation's changes");

    Mod b{"mod-b"};
    b.load(1, 1);
    check(b.fn<Protect>(K32 "VirtualProtect") != protect, "each mod has its own");
    b.fn<Write>(K32 "WriteProcessMemory")(GetCurrentProcess(), g_text + 0x900, jump, sizeof jump, nullptr);
    b.fn<WindowsHook>(U32 "SetWindowsHookExW")(3, nullptr, nullptr, 0);
    check(g_told.size() == 6 && g_told[5].id == "mod-b" && notes_of("mod-b", "window") == 1, "told under its own name");

    Mod late{"mod-late"};
    late.load(imports::kWatched, 1);
    check(late.changed(K32 "GetModuleHandleW") && !late.changed(K32 "VirtualProtect") && late.find == &loader_find &&
              late.fn<HandleW>(K32 "GetModuleHandleW")(L"kiln-greeneye") == kAdapterModule &&
              notes_of("mod-late", "not watched") == 1,
          "a mod past the limit still finds the bridge");

    // --- written while every other thread is stopped --------------------------------------------
    // One of them holds the adapter's lock, as it may when a mod stops it (The Worst Map Mod's switch).
    g_told.clear();
    const auto suspend = a.fn<Thread>(API "SuspendThread"), resume = a.fn<Thread>(API "ResumeThread");
    check(a.changed(API "SuspendThread") && a.changed(API "ResumeThread") && suspend(nullptr) == static_cast<DWORD>(-1),
          "stopping threads goes through the adapter");
    std::thread other([&] {
        t_stays = true;
        b.fn<Write>(K32 "WriteProcessMemory")(GetCurrentProcess(), g_text + 0xA00, jump, sizeof jump, nullptr);
    });
    while (!g_in_lock) std::this_thread::yield();
    const auto flush = a.fn<Flush>(API "FlushInstructionCache");  // before the count: the test's own lookups ask for memory
    const auto write = a.fn<Write>(K32 "WriteProcessMemory");
    int thread_a = 0, thread_b = 0;
    const size_t told = g_told.size(), news = t_news;
    suspend(&thread_a);
    suspend(&thread_b);
    protect(g_text + 0xB00, 8, PAGE_EXECUTE_READWRITE, &old);
    g_text[0xB01] = 0x90;
    flush(GetCurrentProcess(), g_text + 0xB00, 8);
    protect(g_text + 0xB00, 8, PAGE_EXECUTE_READ, &old);
    write(GetCurrentProcess(), g_text + 0xC00, jump, sizeof jump, nullptr);
    window(nullptr, GWLP_WNDPROC, 0);
    a.find("48 8B 05", nullptr);
    const bool quiet = t_news == news && g_told.size() == told;
    resume(&thread_a);
    check(quiet && g_told.size() == told, "nothing is asked for or told while threads are stopped");
    g_let_go = true;
    resume(&thread_b);
    other.join();
    size_t byte = 0, whole = 0;
    for (const Told& t : g_told) {
        byte += t.id == "mod-a" && t.change.at == addr(g_text + 0xB01) && t.change.before[0] == g_exe[0xB01] && t.change.after[0] == 0x90;
        whole += t.id == "mod-a" && t.change.at == addr(g_text + 0xC00) && t.change.after.size() == 5;
    }
    check(byte == 1 && whole == 1 && g_told.size() == 3, "both changes are told, once, when the last one runs again");

    protect(g_text + 0xB00, 8, PAGE_EXECUTE_READWRITE, &old);
    suspend(&thread_a);
    g_text[0xB01] = g_exe[0xB01];
    protect(g_text + 0xB00, 8, PAGE_EXECUTE_READ, &old);
    resume(&thread_a);
    check(g_told.size() == 4 && g_told[3].change.restored, "a range opened before and closed meanwhile");
    suspend(&thread_a);
    for (int i = 0; i < 300; ++i) protect(g_text + 0xD00, 8, PAGE_EXECUTE_READ, &old);
    check(notes_of("mod-a", "not every change") == 0, "too much at once waits too");
    resume(&thread_a);
    check(notes_of("mod-a", "not every change") == 1 && fake.stopped == 0, "and is then said");

    // --- a table that cannot be read -----------------------------------------------------------
    check(g_log.empty(), "nothing to complain of so far");
    Mod broken{"mod-broken"};
    broken.image.put<uint32_t>(testpe::kImports + 12, 0xFFFFFF00u);
    broken.unbound = broken.image.bytes;
    broken.load(2, 1);
    check(broken.image.bytes == broken.unbound && notes_of("mod-broken", "import table could not be read") == 1 &&
              g_log.size() == 1,
          "nothing is changed and it is said");
    Mod empty{"mod-empty"};
    empty.image.bytes.assign(testpe::kSize, 0);
    empty.load(3, 1);
    check(notes_of("mod-empty", "import table could not be read") == 1, "no PE at all");

    std::printf("record bind: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
