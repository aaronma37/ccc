#include "ccc/core_api.h"
#include <stdlib.h>

/* VIOLATION: declares DET_DETERMINISTIC but calls OS rand() directly */
static void bad_tick(CccPluginHandle self, const CccCoreApi* core) {
    (void)self;
    (void)core;
    volatile int r = rand();
    (void)r;
}

static CccPluginDescriptor kDesc = {
    .abi_version = CCC_ABI_VERSION,
    .plugin_name = "nondet_clock",
    .ports = NULL,
    .port_count = 0,
    .memory_tier = CCC_MEM_STATIC_ONLY,
    .determinism_tier = CCC_DET_DETERMINISTIC,
    .capabilities = CCC_CAP_NONE,
    .state_arena_bytes = 0,
    .init = NULL, .tick = bad_tick, .shutdown = NULL,
};

CCC_ELF_META(CCC_MEM_STATIC_ONLY, CCC_CAP_NONE);
CCC_EXPORT const CccPluginDescriptor* plugin_describe(void) { return &kDesc; }
