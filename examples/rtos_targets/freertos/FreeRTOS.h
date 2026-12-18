#pragma once

#include <stdint.h>

/* Minimal FreeRTOS static-allocation API surface for host simulation & CI.
 * On real Cortex-M/STM32 targets, point -I at the official FreeRTOS-Kernel/include
 * directory with configSUPPORT_STATIC_ALLOCATION = 1.
 */
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;
typedef uint32_t UBaseType_t;
typedef int32_t  BaseType_t;
typedef void*    TaskHandle_t;
typedef void (*TaskFunction_t)(void*);

typedef struct {
    TaskFunction_t fn;
    const char* name;
    void* arg;
    UBaseType_t priority;
} StaticTask_t;

#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
