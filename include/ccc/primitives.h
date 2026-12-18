#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Layer 1.5 Frozen Built-in POD Primitives
 * Fixed-layout, zero-dependency value types available to all flat Layer 2 contracts.
 */
typedef uint64_t CccTimestampNs;

typedef struct {
    float x;
    float y;
    float z;
} CccVec3f;

typedef struct {
    float w;
    float x;
    float y;
    float z;
} CccQuatf;

#ifdef __cplusplus
}
#endif
