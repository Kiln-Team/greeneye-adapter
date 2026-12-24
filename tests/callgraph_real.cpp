// SPDX-License-Identifier: MIT
// The search for a function's other callers (kiln/callgraph.h) over a real game exe, read from its file: how long one pass
// takes, and what it finds for each function named on the command line (name=0xRVA). No game value is kept here.
//   callgraph_real <exe> name=0xRVA ...
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "kiln/callgraph.h"

namespace {
template <class T>
T get(const std::vector<uint8_t>& f, size_t at) {
    T v{};
    if (at + sizeof v <= f.size()) std::memcpy(&v, f.data() + at, sizeof v);
    return v;
}
}  // namespace

int main(int argc, char** argv) {
    namespace cg = kgreeneye::callgraph;
    if (argc < 3) return 2;
    std::vector<uint8_t> file;
    if (FILE* f = std::fopen(argv[1], "rb")) {
        uint8_t block[1 << 16];
        for (size_t n; (n = std::fread(block, 1, sizeof block, f)) != 0;) file.insert(file.end(), block, block + n);
        std::fclose(f);
    }
    const size_t pe = get<uint32_t>(file, 0x3C), optional = pe + 24;
    if (get<uint32_t>(file, pe) != 0x4550 || get<uint16_t>(file, optional) != 0x20B) {
        std::printf("FAIL not a 64-bit exe: %s\n", argv[1]);
        return 1;
    }
    // unrelocated: every address is the preferred base plus the RVA, as the pointers in the file are
    const uintptr_t base = get<uint64_t>(file, optional + 24);
    size_t section = optional + get<uint16_t>(file, pe + 20), text = 0;
    std::vector<cg::Bytes> code, data;
    for (int i = 0; i < get<uint16_t>(file, pe + 6); ++i, section += 40) {
        const uint32_t size = (std::min)(get<uint32_t>(file, section + 8), get<uint32_t>(file, section + 16));
        const uint32_t rva = get<uint32_t>(file, section + 12), raw = get<uint32_t>(file, section + 20);
        const uint32_t flags = get<uint32_t>(file, section + 36);
        if (!(flags & 0x40000000) || (flags & 0x02000000) || raw + static_cast<size_t>(size) > file.size()) continue;
        (flags & 0x20000000 ? code : data).push_back({base + rva, file.data() + raw, size});
        if (std::memcmp(file.data() + section, ".text", 6) == 0) text = size;
    }
    std::vector<std::string> names;
    std::vector<uintptr_t> targets;
    for (int i = 2; i < argc; ++i) {
        const char* equals = std::strchr(argv[i], '=');
        if (!equals) return 2;
        names.emplace_back(static_cast<const char*>(argv[i]), equals);
        targets.push_back(base + std::strtoull(equals + 1, nullptr, 16));
    }
    double best = 1e9;
    std::vector<cg::Refs> refs;
    for (int run = 0; run < 3; ++run) {
        const auto begin = std::chrono::steady_clock::now();
        refs = cg::references(code, data, targets);
        best = (std::min)(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
    }
    int failed = 0;
    for (size_t i = 0; i < refs.size(); ++i) {
        const cg::Refs& r = refs[i];
        const char* why = cg::only_call(r, r.call);
        std::printf("%s %s: %u call(s) (last at 0x%llx), %u jump(s) or lea, %u pointer(s)%s%s\n", why ? "FAIL" : "PASS",
                    names[i].c_str(), r.calls, static_cast<unsigned long long>(r.call ? r.call - base : 0), r.jumps, r.pointers,
                    why ? ": " : "", why ? why : "");
        failed += why != nullptr;
    }
    // Meant to take about 50 ms, once per process. The runners are shared, so only ten times that fails: a search that became
    // slow by itself, not a busy machine.
    const bool quick = best < 500;
    std::printf("%s one pass over .text 0x%zx and the data: %.1f ms (meant: 50, fails at 500)\n", quick ? "PASS" : "FAIL", text, best);
    return failed || !quick ? 1 : 0;
}
