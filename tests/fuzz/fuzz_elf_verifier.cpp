#include "elf_verifier.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    (void)ccc::verify_plugin_elf_bytes(data, size, "fuzz.so");
    return 0;
}
