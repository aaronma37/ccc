#include "ccc/core_api.h"
#include <stdlib.h>

/* VIOLATION: claims CCC_MEM_STATIC_ONLY but imports malloc/free */
static bool bad_init(CccPluginHandle* out_self, const CccCoreApi* core, CccConfigHandle cfg) {
    (void)core; (void)cfg;
    void* p = malloc(64);
    *out_self = (CccPluginHandle)p;
    return p != NULL;
}
static void bad_shutdown(CccPluginHandle self, const CccCoreApi* core) {
    (void)core;
    free(self);
}

static CccPluginDescriptor kDesc = {
    .abi_version = CCC_ABI_VERSION,
    .plugin_name = "undeclared_heap",
    .ports = NULL, .port_count = 0,
    .memory_tier = CCC_MEM_STATIC_ONLY,
    .capabilities = CCC_CAP_NONE,
    .state_arena_bytes = 0,
    .init = bad_init, .tick = NULL, .shutdown = bad_shutdown,
};

CCC_ELF_META(CCC_MEM_STATIC_ONLY, CCC_CAP_NONE);
CCC_EXPORT const CccPluginDescriptor* plugin_describe(void) { return &kDesc; }
