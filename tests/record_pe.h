// SPDX-License-Identifier: MIT
// A small mapped PE32+ image with import and delay-load tables, for the host tests; and a DLL file laid out as Windows
// maps it (headers and sections at their RVAs), every offset checked.
#pragma once
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace testpe {

struct Dll {
    std::string name;
    std::vector<std::string> functions;  // "#n": by ordinal
    bool delay = false;
};

struct Image {
    std::vector<uint8_t> bytes;
    std::vector<std::pair<std::string, uint32_t>> slots;  // "dll!function" -> RVA of its IAT entry

    template <class T>
    void put(uint32_t at, T v) {
        if (bytes.size() < at + sizeof(T)) bytes.resize(at + sizeof(T));
        std::memcpy(bytes.data() + at, &v, sizeof(T));
    }
    uint32_t text(uint32_t at, const std::string& s) {
        for (size_t i = 0; i <= s.size(); ++i) put<uint8_t>(at + static_cast<uint32_t>(i), i < s.size() ? s[i] : 0);
        return at;
    }
    uint32_t slot(const std::string& key) const {
        for (const auto& [name, at] : slots)
            if (name == key) return at;
        return 0;
    }
};

inline constexpr uint32_t kImports = 0x200, kDelay = 0x600, kData = 0x1000, kSize = 0x8000;

inline Image make(const std::vector<Dll>& dlls) {
    Image im;
    im.bytes.assign(kSize, 0);
    im.put<uint16_t>(0, 0x5A4D);
    im.put<uint32_t>(0x3C, 0x80);
    im.put<uint32_t>(0x80, 0x4550);
    const uint32_t optional = 0x80 + 24;
    im.put<uint16_t>(optional, 0x20B);
    im.put<uint32_t>(optional + 56, kSize);
    im.put<uint32_t>(optional + 108, 16);
    im.put<uint32_t>(optional + 112 + 1 * 8, kImports);
    im.put<uint32_t>(optional + 112 + 13 * 8, kDelay);
    uint32_t data = kData;
    auto take = [&](uint32_t n) {
        const uint32_t at = data;
        data += (n + 15) & ~15u;
        return at;
    };
    uint32_t normal = 0, delayed = 0;
    for (const Dll& d : dlls) {
        const uint32_t name = take(static_cast<uint32_t>(d.name.size() + 1));
        im.text(name, d.name);
        const uint32_t names = take(static_cast<uint32_t>(d.functions.size() + 1) * 8);
        const uint32_t slots = take(static_cast<uint32_t>(d.functions.size() + 1) * 8);
        for (size_t i = 0; i < d.functions.size(); ++i) {
            uint64_t entry = 0;
            if (d.functions[i][0] == '#') {
                entry = (uint64_t(1) << 63) | std::stoul(d.functions[i].substr(1));
            } else {
                const uint32_t by_name = take(static_cast<uint32_t>(d.functions[i].size() + 3));
                im.text(by_name + 2, d.functions[i]);
                entry = by_name;
            }
            im.put<uint64_t>(names + static_cast<uint32_t>(i) * 8, entry);
            im.put<uint64_t>(slots + static_cast<uint32_t>(i) * 8, 0x1111000000000000ull + slots + i);  // as if already bound
            im.slots.emplace_back(d.name + "!" + d.functions[i], slots + static_cast<uint32_t>(i) * 8);
        }
        if (d.delay) {
            const uint32_t at = kDelay + delayed++ * 32;
            im.put<uint32_t>(at, 1);
            im.put<uint32_t>(at + 4, name);
            im.put<uint32_t>(at + 12, slots);
            im.put<uint32_t>(at + 16, names);
        } else {
            const uint32_t at = kImports + normal++ * 20;
            im.put<uint32_t>(at, names);
            im.put<uint32_t>(at + 12, name);
            im.put<uint32_t>(at + 16, slots);
        }
    }
    return im;
}

// The DLL file at `path` as the loader would map it; empty: not a PE file this can lay out.
inline std::vector<uint8_t> map_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto get = [&](size_t at, auto& out) {
        if (at + sizeof(out) > file.size()) return false;
        std::memcpy(&out, file.data() + at, sizeof(out));
        return true;
    };
    uint32_t pe = 0, size = 0, headers = 0;
    uint16_t sections = 0, optional = 0;
    if (!get(0x3C, pe) || !get(pe + 6, sections) || !get(pe + 20, optional) || !get(pe + 24 + 56, size) ||
        !get(pe + 24 + 60, headers) || !size || size > (64u << 20) || headers > size || headers > file.size())
        return {};
    std::vector<uint8_t> image(size, 0);
    std::memcpy(image.data(), file.data(), headers);
    for (uint32_t i = 0; i < sections; ++i) {
        const size_t s = pe + 24 + optional + i * 40;
        uint32_t vsize = 0, va = 0, rsize = 0, raw = 0;
        if (!get(s + 8, vsize) || !get(s + 12, va) || !get(s + 16, rsize) || !get(s + 20, raw)) return {};
        const uint32_t n = vsize && vsize < rsize ? vsize : rsize;
        if (uint64_t(va) + n > size || uint64_t(raw) + n > file.size()) return {};
        std::memcpy(image.data() + va, file.data() + raw, n);
    }
    return image;
}

}  // namespace testpe
