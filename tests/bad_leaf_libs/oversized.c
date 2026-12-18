#include <stdint.h>

/* VIOLATION: exceeds 256 KB Leaf Library .text+.rodata cap */
const uint8_t kOversizedTable[300 * 1024] = { 1, 2, 3, 4 };

uint8_t bad_leaf_lookup(uint32_t i) {
    return kOversizedTable[i % sizeof(kOversizedTable)];
}
