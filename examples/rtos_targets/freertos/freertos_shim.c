#include "task.h"

#include <stddef.h>

/* Deterministic single-core static FreeRTOS scheduler shim for host CI verification.
 * Executes all xTaskCreateStatic() tasks cleanly to completion with zero heap and zero dlopen.
 */
#define CCC_MAX_STATIC_TASKS 16

static StaticTask_t* g_tasks[CCC_MAX_STATIC_TASKS];
static size_t g_task_count = 0;
static TickType_t g_tick = 0;

TaskHandle_t xTaskCreateStatic(TaskFunction_t pxTaskCode,
                               const char* pcName,
                               uint32_t ulStackDepth,
                               void* pvParameters,
                               UBaseType_t uxPriority,
                               StackType_t* puxStackBuffer,
                               StaticTask_t* pxTaskBuffer) {
    (void)ulStackDepth;
    (void)puxStackBuffer;
    if (!pxTaskBuffer || g_task_count >= CCC_MAX_STATIC_TASKS) return NULL;
    pxTaskBuffer->fn = pxTaskCode;
    pxTaskBuffer->name = pcName;
    pxTaskBuffer->arg = pvParameters;
    pxTaskBuffer->priority = uxPriority;
    g_tasks[g_task_count++] = pxTaskBuffer;
    return (TaskHandle_t)pxTaskBuffer;
}

TickType_t xTaskGetTickCount(void) {
    return g_tick;
}

void vTaskDelayUntil(TickType_t* pxPreviousWakeTime, TickType_t xTimeIncrement) {
    if (pxPreviousWakeTime) {
        *pxPreviousWakeTime += xTimeIncrement;
        g_tick = *pxPreviousWakeTime;
    }
}

void vTaskDelete(TaskHandle_t xTaskToDelete) {
    (void)xTaskToDelete;
}

void vTaskStartScheduler(void) {
    for (size_t i = 0; i < g_task_count; ++i) {
        if (g_tasks[i] && g_tasks[i]->fn) {
            g_tasks[i]->fn(g_tasks[i]->arg);
        }
    }
}
