// SPDX-License-Identifier: MIT
// gate: binder raw (reads a loaded module's headers and tables; no game access)
// Is an address in another DLL the start of one of its functions, by the DLL's own tables? No Windows here (host tests).
#pragma once

#include <cstddef>
#include <cstdint>

namespace kgreeneye {

// `image`: the module as loaded, `size` bytes of it readable (its SizeOfImage). True when `rva` is where a function begins: an
// entry of the exception table that does not continue another one, or an address the module exports (a leaf or an export stub
// has no entry).
bool module_function_start(const uint8_t* image, size_t size, uint32_t rva);

}  // namespace kgreeneye
