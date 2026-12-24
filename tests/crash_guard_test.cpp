// SPDX-License-Identifier: MIT
// crash_guard.cpp over real files: each `Start` is one start of the game.
#include <cstdio>
#include <fstream>
#include <iterator>

#include "../src/host/crash_guard.h"

namespace fs = std::filesystem;
using kgreeneye::CrashGuard;

static int g_failed = 0;
#define CHECK(x) ((x) ? void() : (void)(++g_failed, std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x)))

static void put(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; }
static std::string get(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const fs::path dir = argv[1], a = dir / "a.dll", b = dir / "b.dll";
    const fs::path mark = dir / CrashGuard::kMarkName;
    put(a, "one");
    put(b, "two");

    {  // nothing to pick up; a start that comes back leaves nothing behind
        CrashGuard g;
        CHECK(g.init(dir).empty());
        CHECK(!g.skip("air-time", a));
        g.begin("air-time", a);
        CHECK(fs::exists(mark));
        g.end();
        CHECK(!fs::exists(mark) && !fs::exists(g.list_file()));
    }
    {  // the game goes down inside this start
        CrashGuard g;
        CHECK(g.init(dir).empty());
        g.begin("air-time", a);
    }
    for (int start = 0; start < 2; ++start) {  // left out now, and at the start after that; other mods aren't
        CrashGuard g;
        CHECK(g.init(dir) == (start == 0 ? "air-time" : ""));
        CHECK(!fs::exists(mark));
        CHECK(g.skip("air-time", a));
        CHECK(!g.skip("find", b));
    }
    {  // a second mod goes down: both are left out
        CrashGuard g;
        g.init(dir);
        g.begin("find", b);
    }
    {
        CrashGuard g;
        CHECK(g.init(dir) == "find");
        CHECK(g.skip("air-time", a) && g.skip("find", b));
    }
    put(a, "an update");
    {  // an update is tried again, and the list forgets it
        CrashGuard g;
        bool changed = false;
        g.init(dir);
        CHECK(!g.skip("air-time", a, &changed) && changed);
        CHECK(!g.skip("air-time", a, &changed) && !changed);
        CHECK(g.skip("find", b));
        CHECK(get(g.list_file()).find("air-time") == std::string::npos);
    }
    {  // same size, other time
        fs::last_write_time(b, fs::last_write_time(b) + std::chrono::seconds(5));
        CrashGuard g;
        g.init(dir);
        CHECK(!g.skip("find", b));
        CHECK(!fs::exists(g.list_file()));
    }
    {  // the player deletes the list
        CrashGuard g;
        g.init(dir);
        g.begin("air-time", a);
        CrashGuard next;
        next.init(dir);
        CHECK(next.skip("air-time", a));
        fs::remove(next.list_file());
        CrashGuard after;
        CHECK(after.init(dir).empty() && !after.skip("air-time", a));
    }
    {  // damaged files are no entries
        put(mark, "nonsense");
        put(dir / CrashGuard::kListName, "# note\n\n12\n12\tx\tfind\n3\t4\t\n99999999999999999999999\t1\tfind\n\t\t\t\n");
        CrashGuard g;
        CHECK(g.init(dir).empty() && !fs::exists(mark));
        CHECK(!g.skip("find", b) && !g.skip("", b));
        put(mark, "");
        CHECK(g.init(dir).empty());
        fs::remove(g.list_file());
    }
    {  // an id with a line break stays one entry; a DLL that is gone is not started, so nothing is written
        CrashGuard g;
        g.init(dir);
        g.begin("odd\n1\t2\tfind", b);
        CrashGuard next;
        CHECK(!next.init(dir).empty());
        CHECK(next.skip("odd\n1\t2\tfind", b) && !next.skip("find", b));
        next.begin("gone", dir / "gone.dll");
        CHECK(!fs::exists(mark));
    }
    {  // an end without a begin takes nothing away: the mark may be another process's
        put(mark, "3\t4\tfind\n");
        CrashGuard g;
        g.end();
        CHECK(fs::exists(mark));
        CrashGuard h;
        CHECK(h.init(dir) == "find");
        h.end();
        CHECK(!h.skip("find", b));  // another size: it has changed since
    }
    {  // without init (no state folder) it does nothing
        CrashGuard g;
        g.begin("find", b);
        g.end();
        CHECK(!g.skip("find", b));
    }
    std::printf(g_failed ? "crash_guard_test: %d failed\n" : "crash_guard_test: ok\n", g_failed);
    return g_failed != 0;
}
