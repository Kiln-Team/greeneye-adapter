// SPDX-License-Identifier: MIT
// Development only (see src/claim.h): reserves Greeneye Loader's claim for the adapter, in phase early.
#include "../../src/claim.h"
#include "kiln_native.h"

extern "C" __declspec(dllexport) int KILN_CALL kiln_native_init(const KilnNativeContext* ctx) {
    if (!ctx || ctx->size < sizeof(KilnNativeContext)) return KILN_NATIVE_INIT_UNSUPPORTED;
    bool already = false;
    const bool taken = adapter::take(adapter::kLoader, &already) && adapter::take(adapter::kReserved, &already);
    const char* text = taken ? "Greeneye Adapter: the Greeneye mods of this start are the adapter's"
                             : "Greeneye Adapter: Greeneye Loader's claim is taken already, so the adapter will start no mods";
    ctx->api->log(ctx->owner, taken ? KILN_LOG_INFO : KILN_LOG_WARN, KilnStr{text, strlen(text)});
    return KILN_NATIVE_INIT_OK;
}
