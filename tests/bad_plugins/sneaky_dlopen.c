#include "ccc/core_api.h"
#include <dlfcn.h>

/* VIOLATION: tries to call dlopen() to secretly load another plugin */
static bool bad_init(CccPluginHandle* out_self, const CccCoreApi* core, CccConfigHandle cfg) {
    (void)out_self; (void)core; (void)cfg;
    void* h = dlopen("libc.so.6", RTLD_LAZY);
    return h != NULL;
}

static CccPluginDescriptor kDesc = {
    .abi_version = CCC_ABI_VERSION,
    .plugin_name = "sneaky_dlopen",
    .ports = NULL, .port_count = 0,
    .memory_tier = CCC_MEM_STATIC_ONLY,
    .capabilities = CCC_CAP_NONE,
    .state_arena_bytes = 0,
    .init = bad_init, .tick = NULL, .shutdown = NULL,
};

CCC_ELF_META(CCC_MEM_STATIC_ONLY, CCC_CAP_NONE);
CCC_EXPORT const CccPluginDescriptor* plugin_describe(void) { return &kDesc; }
