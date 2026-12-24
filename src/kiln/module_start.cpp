// SPDX-License-Identifier: MIT
// gate: binder raw (reads a loaded module's headers and tables; no game access)
#include "kiln/module_start.h"

#include <cstring>

namespace kgreeneye {

namespace {
struct Image {
    const uint8_t* at;
    size_t size;
    bool has(size_t off, size_t n) const { return off <= size && n <= size - off; }
    uint32_t u32(size_t off) const {
        uint32_t v = 0;
        if (has(off, 4)) std::memcpy(&v, at + off, 4);
        return v;
    }
    uint16_t u16(size_t off) const {
        uint16_t v = 0;
        if (has(off, 2)) std::memcpy(&v, at + off, 2);
        return v;
    }
};
}  // namespace

bool module_function_start(const uint8_t* image, size_t size, uint32_t rva) {
    const Image img{image, size};
    if (!image || rva >= size || img.u16(0) != 0x5A4D) return false;
    const size_t pe = img.u32(0x3C), opt = pe + 24;
    if (!img.has(pe, 24) || img.u32(pe) != 0x00004550 || !img.has(opt, 112 + 16 * 8) || img.u16(opt) != 0x20B) return false;
    const uint32_t directories = img.u32(opt + 108);
    const auto directory = [&](uint32_t i, uint32_t* at, uint32_t* length) {
        *at = *length = 0;
        if (i < directories) *at = img.u32(opt + 112 + i * 8), *length = img.u32(opt + 112 + i * 8 + 4);
        return *at && img.has(*at, *length);
    };
    uint32_t at, length;
    if (directory(0, &at, &length) && img.has(at, 40)) {  // exports: the address itself, unless it names another DLL's
        const uint32_t count = img.u32(at + 20), table = img.u32(at + 28);
        if (img.has(table, static_cast<size_t>(count) * 4))
            for (uint32_t i = 0; i < count; ++i)
                if (img.u32(table + i * 4) == rva && (rva < at || rva >= at + length)) return true;
    }
    if (!directory(3, &at, &length)) return false;
    uint32_t lo = 0, hi = length / 12;  // the exception table is sorted by where its functions begin
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2, begin = img.u32(at + mid * 12);
        if (begin < rva) lo = mid + 1;
        else if (begin > rva) hi = mid;
        else {
            const uint32_t unwind = img.u32(at + mid * 12 + 8);
            // an odd value points at another entry, and chained unwind information continues another function
            return !(unwind & 1) && img.has(unwind, 1) && !((img.at[unwind] >> 3) & 4);
        }
    }
    return false;
}

}  // namespace kgreeneye
