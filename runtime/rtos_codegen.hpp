#pragma once

#include "engine.hpp"

#include <string>
#include <vector>

namespace ccc {

enum class RtosTarget {
    Baremetal = 0,
    FreeRTOS  = 1,
    Zephyr    = 2,
};

// Evaluates a validated Layer 4 SystemSpec (using compiled .so metadata at build time)
// and emits a standalone, zero-dlopen, zero-Lua, zero-heap C99 topology_generated.c
// suitable for MCU RTOS firmware (FreeRTOS xTaskCreateStatic / Zephyr K_THREAD_DEFINE)
// or baremetal static safety builds.
// Links against sealed plugin objects produced by `ld -r` + `objcopy`.
bool emit_rtos_static_c(const SystemSpec& spec,
                        const std::string& out_c_path,
                        std::vector<std::string>& errors,
                        RtosTarget target = RtosTarget::Baremetal);

} // namespace ccc
