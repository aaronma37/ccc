#pragma once

#include "ccc/core_api.h"

#include <cstddef>
#include <string>
#include <vector>

namespace ccc {

static constexpr size_t kDefaultMaxPluginBytes = 4u * 1024u * 1024u; // 4 MB
static constexpr size_t kDefaultMaxLeafBytes   = 256u * 1024u;       // 256 KB

struct ElfVerifyResult {
    bool ok = false;
    CccPluginElfMeta meta{};
    size_t code_rodata_bytes = 0;
    std::vector<std::string> errors;
    std::vector<std::string> exported_symbols;
    std::vector<std::string> needed_libs;
};

// Inspects an ELF64 shared object on disk BEFORE dlopen() is ever called.
// Enforces:
//   1. Presence & validity of .ccc_meta (magic, abi_version, core_api_sha256)
//   2. .text + .rodata size ceiling (unless CCC_CAP_LARGE_BINARY is declared)
//   3. Only 'plugin_describe' is exported in .dynsym
//   4. DT_NEEDED restricted to tiny OS allowlist
//   5. UND imports comply with banned symbols (dlopen/pthread_create),
//      MemoryTier (no malloc/new for MEM_STATIC_ONLY),
//      DeterminismTier (no clock_gettime/rand for DET_DETERMINISTIC),
//      and declared Capabilities.
ElfVerifyResult verify_plugin_elf(const std::string& so_path,
                                  size_t max_code_rodata_bytes = kDefaultMaxPluginBytes);

// In-memory ELF64 verifier (used by verify_plugin_elf and libFuzzer targets).
ElfVerifyResult verify_plugin_elf_bytes(const uint8_t* data,
                                        size_t file_size,
                                        const std::string& label,
                                        size_t max_code_rodata_bytes = kDefaultMaxPluginBytes);

// Inspects a static Leaf Library archive (.a) at CI/build time.
// Enforces:
//   1. Valid Unix 'ar' archive containing ELF64 relocatable objects (ET_REL)
//   2. Total .text + .rodata size <= max_code_rodata_bytes (default 256 KB)
//   3. External UND symbols restricted to minimal math/runtime allowlist
//      (bans malloc/new, syscalls, 3rd-party libs, and sibling leaf libs)
ElfVerifyResult verify_leaf_archive(const std::string& archive_path,
                                    size_t max_code_rodata_bytes = kDefaultMaxLeafBytes);

} // namespace ccc
