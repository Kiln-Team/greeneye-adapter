// SPDX-License-Identifier: MIT
#include "pe_imports.h"

#include <cstring>

namespace kgreeneye::imports {

namespace {

struct Image {
    const uint8_t* p;
    size_t size;

    bool has(uint64_t at, size_t n) const { return at <= size && n <= size - at; }
    template <class T>
    bool get(uint64_t at, T& out) const {
        if (!has(at, sizeof(T))) return false;
        std::memcpy(&out, p + at, sizeof(T));
        return true;
    }
    // A name of 1 to 255 bytes with its end inside the image.
    bool text(uint64_t at, std::string& out) const {
        if (!has(at, 1)) return false;
        const size_t most = size - at < 256 ? static_cast<size_t>(size - at) : 256;
        const void* end = std::memchr(p + at, 0, most);
        if (!end || end == p + at) return false;
        out.assign(reinterpret_cast<const char*>(p + at), static_cast<const char*>(end));
        return true;
    }
};

struct Headers {
    uint32_t size_of_image = 0;
    uint32_t import_rva = 0, delay_rva = 0;
};

bool headers(const Image& im, Headers& h) {
    uint16_t mz = 0, magic = 0;
    uint32_t pe = 0, signature = 0, directories = 0;
    if (!im.get(0, mz) || mz != 0x5A4D || !im.get(0x3C, pe) || !im.get(pe, signature) || signature != 0x4550) return false;
    const uint64_t optional = uint64_t(pe) + 24;
    if (!im.get(optional, magic) || magic != 0x20B) return false;  // PE32+
    if (!im.get(optional + 56, h.size_of_image) || !im.get(optional + 108, directories)) return false;
    auto directory = [&](uint32_t index, uint32_t& rva) {
        rva = 0;
        return index >= directories || im.get(optional + 112 + index * 8, rva);
    };
    return directory(1, h.import_rva) && directory(13, h.delay_rva);
}

// The names of one DLL: `names` is the table of name RVAs, `slots` the table the module calls through, entry for entry.
bool thunks(const Image& im, const std::string& dll, uint32_t names, uint32_t slots, bool delay, std::vector<Import>& out,
            std::string& why) {
    if (slots % 8) return why = "an address table that is not aligned", false;  // Windows writes whole pointers there
    for (uint32_t i = 0;; ++i) {
        uint64_t entry = 0;
        if (!im.get(uint64_t(names) + uint64_t(i) * 8, entry)) return why = "a name table runs out of the image", false;
        if (!entry) return true;
        if (out.size() >= kMaxImports) return why = "more imports than a DLL has", false;
        const uint64_t slot = uint64_t(slots) + uint64_t(i) * 8;
        if (!im.has(slot, 8)) return why = "an address table runs out of the image", false;
        if (entry >> 63) continue;  // by ordinal
        Import imp{dll, {}, static_cast<uint32_t>(slot), delay};
        if (entry > 0xFFFFFFFFu || !im.text(entry + 2, imp.name)) return why = "a function name is not in the image", false;
        out.push_back(std::move(imp));
    }
}

}  // namespace

size_t image_size(const uint8_t* image, size_t header) {
    Headers h;
    if (!image || !headers(Image{image, header}, h)) return 0;
    return h.size_of_image;
}

bool read_imports(const uint8_t* image, size_t size, std::vector<Import>& out, std::string& why) {
    out.clear();
    why.clear();
    const Image im{image, size};
    Headers h;
    if (!image || !headers(im, h)) return why = "not a 64-bit PE image", false;

    for (size_t i = 0; h.import_rva; ++i) {
        // OriginalFirstThunk, TimeDateStamp, ForwarderChain, Name, FirstThunk
        uint32_t d[5];
        if (i >= kMaxDlls) return why = "the import table does not end", false;
        if (!im.get(uint64_t(h.import_rva) + i * sizeof(d), d)) return why = "the import table runs out of the image", false;
        if (!d[3] && !d[4]) break;
        std::string dll;
        if (!d[3] || !d[4] || !im.text(d[3], dll)) return why = "a broken import entry", false;
        // Without a name table of its own the loader has already written over the only one.
        if (d[0] && !thunks(im, dll, d[0], d[4], false, out, why)) return false;
    }

    for (size_t i = 0; h.delay_rva; ++i) {
        // Attributes, DllNameRVA, ModuleHandleRVA, ImportAddressTableRVA, ImportNameTableRVA, ... (8 dwords)
        uint32_t d[8];
        if (i >= kMaxDlls) return why = "the delay-load table does not end", false;
        if (!im.get(uint64_t(h.delay_rva) + i * sizeof(d), d)) return why = "the delay-load table runs out of the image", false;
        if (!d[1]) break;
        std::string dll;
        if (!(d[0] & 1) || !d[3] || !d[4] || !im.text(d[1], dll)) return why = "a broken delay-load entry", false;
        if (!thunks(im, dll, d[4], d[3], true, out, why)) return false;
    }
    return true;
}

}  // namespace kgreeneye::imports
