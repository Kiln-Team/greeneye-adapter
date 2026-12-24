// SPDX-License-Identifier: MIT
// The import tables of a DLL that Windows has mapped: which slot holds which function of which DLL. The image is a mod's, so
// nothing in it is trusted: every step stays inside the image, and a table that does not add up gives no rows and a reason.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kgreeneye::imports {

struct Import {
    std::string dll;    // as the table names it
    std::string name;   // the function (imports by ordinal are left out)
    uint32_t slot = 0;  // RVA of the 8 bytes the loaded module calls through
    bool delay = false;
};

constexpr size_t kMaxDlls = 256, kMaxImports = 8192;

// The by-name imports of a mapped 64-bit image of `size` bytes, from the import and the delay-load directory. False: a table
// is broken (`why`); `out` then holds what was read before that and is not to be used.
bool read_imports(const uint8_t* image, size_t size, std::vector<Import>& out, std::string& why);

// SizeOfImage of the module at `image`, read from its headers (at most the first `header` bytes); 0: no 64-bit PE there.
size_t image_size(const uint8_t* image, size_t header);

}  // namespace kgreeneye::imports
