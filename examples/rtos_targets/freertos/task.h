#pragma once

#include "FreeRTOS.h"

TaskHandle_t xTaskCreateStatic(TaskFunction_t pxTaskCode,
                               const char* pcName,
                               uint32_t ulStackDepth,
                               void* pvParameters,
                               UBaseType_t uxPriority,
                               StackType_t* puxStackBuffer,
                               StaticTask_t* pxTaskBuffer);

TickType_t xTaskGetTickCount(void);
void vTaskDelayUntil(TickType_t* pxPreviousWakeTime, TickType_t xTimeIncrement);
void vTaskDelete(TaskHandle_t xTaskToDelete);
void vTaskStartScheduler(void);
