#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

float leaf_clamp_f32(float v, float lo, float hi);
uint32_t leaf_fnv1a_u32(const uint8_t* data, uint32_t len);

#ifdef __cplusplus
}
#endif
