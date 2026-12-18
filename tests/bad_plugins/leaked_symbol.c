#include "ccc/core_api.h"

/* VIOLATION: exports an extra public symbol besides plugin_describe */
CCC_EXPORT int leaked_helper_fn(int x) { return x + 1; }

static CccPluginDescriptor kDesc = {
    .abi_version = CCC_ABI_VERSION,
    .plugin_name = "leaked_symbol",
    .ports = NULL,
    .port_count = 0,
    .memory_tier = CCC_MEM_STATIC_ONLY,
    .capabilities = CCC_CAP_NONE,
    .state_arena_bytes = 0,
    .init = NULL, .tick = NULL, .shutdown = NULL,
};

CCC_ELF_META(CCC_MEM_STATIC_ONLY, CCC_CAP_NONE);
CCC_EXPORT const CccPluginDescriptor* plugin_describe(void) { return &kDesc; }
