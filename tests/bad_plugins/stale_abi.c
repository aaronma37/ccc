#include "ccc/core_api.h"

/* VIOLATION: compiled against a stale/mismatched CoreApi SHA-256 */
static CccPluginDescriptor kDesc = {
    .abi_version = CCC_ABI_VERSION,
    .plugin_name = "stale_abi",
    .ports = NULL,
    .port_count = 0,
    .memory_tier = CCC_MEM_STATIC_ONLY,
    .determinism_tier = CCC_DET_DETERMINISTIC,
    .capabilities = CCC_CAP_NONE,
    .state_arena_bytes = 0,
};

__attribute__((section(CCC_META_SECTION), used, retain, aligned(4)))
static const CccPluginElfMeta ccc_plugin_elf_meta_ = {
    CCC_META_MAGIC, CCC_ABI_VERSION,
    CCC_MEM_STATIC_ONLY, CCC_DET_DETERMINISTIC, CCC_CAP_NONE,
    { 0xDE, 0xAD, 0xBE, 0xEF }
};

CCC_EXPORT const CccPluginDescriptor* plugin_describe(void) { return &kDesc; }
