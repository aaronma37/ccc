cmake_minimum_required(VERSION 3.20)
project(ccc VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LUA REQUIRED IMPORTED_TARGET lua5.1)
find_package(Threads REQUIRED)
find_package(OpenSSL QUIET)

set(CCC_SANITIZER "none" CACHE STRING "Sanitizer mode for host/tools: none|asan|tsan")
set(CCC_SAN_FLAGS "")
if(CCC_SANITIZER STREQUAL "asan")
    set(CCC_SAN_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -g)
elseif(CCC_SANITIZER STREQUAL "tsan")
    set(CCC_SAN_FLAGS -fsanitize=thread -fno-omit-frame-pointer -g)
elseif(NOT CCC_SANITIZER STREQUAL "none")
    message(FATAL_ERROR "Unknown CCC_SANITIZER='${CCC_SANITIZER}' (expected none|asan|tsan)")
endif()

include(cmake/ccc.cmake)

# ============================================================================
# Tool: Layer 2 Tiny Custom IDL Compiler (zero external deps)
# ============================================================================
add_executable(ccc_idl tools/ccc_idl/main.cpp)
target_compile_options(ccc_idl PRIVATE -Wall -Wextra -Wpedantic ${CCC_SAN_FLAGS})
target_link_options(ccc_idl PRIVATE ${CCC_SAN_FLAGS})

# Generate compiled-in CoreApi SHA-256 hash header (pre-dlopen Host ABI verification)
set(CORE_API_HASH_H "${CMAKE_BINARY_DIR}/generated/core_api_hash.h")
add_custom_command(
    OUTPUT "${CORE_API_HASH_H}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/generated"
    COMMAND $<TARGET_FILE:ccc_idl> --hash-file "${CMAKE_SOURCE_DIR}/include/ccc/core_api.h" CCC_CORE_API -o "${CORE_API_HASH_H}"
    DEPENDS ccc_idl "${CMAKE_SOURCE_DIR}/include/ccc/core_api.h"
    COMMENT "Generating CoreApi SHA-256 hash header: core_api_hash.h"
    VERBATIM
)
add_custom_target(core_api_hash_gen DEPENDS "${CORE_API_HASH_H}")

# ============================================================================
# Layer 2: Approved Flat Contracts
# ============================================================================
ccc_add_contract(point_cloud    contracts/point_cloud.idl)
ccc_add_contract(point_cloud_v2 contracts/point_cloud_v2.idl)
ccc_add_contract(imu_v1         contracts/imu_v1.idl)
ccc_add_contract(imu_v2         contracts/imu_v2.idl)
ccc_add_contract(robot_state    contracts/robot_state.idl)
ccc_add_contract(sensor_svc     contracts/sensor_svc.idl)
ccc_add_contract(controller_svc contracts/controller_svc.idl)
ccc_add_contract(actuator_svc   contracts/actuator_svc.idl)
ccc_add_contract(robot_cmd      contracts/robot_cmd.idl)

# Generate compiled-in Layer 1 contract allowlist from all registered Layer 2 IDLs
set(APPROVED_CONTRACTS_H "${CMAKE_BINARY_DIR}/generated/approved_contracts.h")
add_custom_command(
    OUTPUT "${APPROVED_CONTRACTS_H}"
    COMMAND $<TARGET_FILE:ccc_idl> --allowlist "${APPROVED_CONTRACTS_H}" ${CCC_IDL_FILES}
    DEPENDS ccc_idl ${CCC_IDL_FILES}
    COMMENT "Generating Layer 1 approved Layer 2 contract SHA-256 allowlist"
    VERBATIM
)
add_custom_target(approved_contracts_gen DEPENDS "${APPROVED_CONTRACTS_H}")

# ============================================================================
# Layer 1: Core Runtime & Gatekeeper Host
# ============================================================================
add_executable(ccc_host
    runtime/main.cpp
    runtime/elf_verifier.cpp
    runtime/lua_wiring.cpp
    runtime/engine.cpp
    runtime/confinement.cpp
    runtime/blackbox.cpp
    runtime/rtos_codegen.cpp
    runtime/stub_gen.cpp
)
add_dependencies(ccc_host approved_contracts_gen core_api_hash_gen)
target_include_directories(ccc_host PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_BINARY_DIR}/generated"
)
target_link_libraries(ccc_host PRIVATE
    PkgConfig::LUA
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
if(OpenSSL_FOUND)
    target_compile_definitions(ccc_host PRIVATE CCC_HAVE_OPENSSL=1)
    target_link_libraries(ccc_host PRIVATE OpenSSL::Crypto)
endif()
target_compile_options(ccc_host PRIVATE -Wall -Wextra -Wpedantic ${CCC_SAN_FLAGS})
target_link_options(ccc_host PRIVATE ${CCC_SAN_FLAGS})

# ============================================================================
# Layer 3: Self-Contained Example Plugins
# ============================================================================
ccc_add_plugin(lidar_sim
    SOURCES plugins/lidar_sim/lidar_sim.cpp
    CONTRACTS point_cloud_v2
)

ccc_add_plugin(intensity_filter_svc
    SOURCES plugins/intensity_filter_svc/intensity_filter_svc.cpp
    CONTRACTS point_cloud_v2
)

ccc_add_plugin(voxel_filter
    SOURCES plugins/voxel_filter/voxel_filter.cpp
    CONTRACTS point_cloud_v2
)

ccc_add_plugin(logger_sink
    SOURCES plugins/logger_sink/logger_sink.cpp
    CONTRACTS point_cloud_v2
)

# Auto-generated cross-thread SPSC tx/rx bridge plugins for PointCloud@v2 IPointCloudSink
ccc_add_async_bridge(point_cloud_v2 contracts/point_cloud_v2.idl INTERFACE IPointCloudSink)

# ============================================================================
# Depth-1 Leaf Libraries (zero deps, CI .a gatekeeper verified)
# ============================================================================
ccc_add_leaf_lib(leaf_math
    SOURCES examples/leaf_math/leaf_math.c
    INCLUDE_DIR "${CMAKE_SOURCE_DIR}/examples/leaf_math"
)

# Conflicting static libs (both define conflicting_magic_value()) for Dual-Mode isolation tests
ccc_add_leaf_lib(conflict_a SOURCES examples/isolation/conflict_a.c)
ccc_add_leaf_lib(conflict_b SOURCES examples/isolation/conflict_b.c)

# Intentionally violating Leaf Libs (for --verify-leaf rejection tests)
ccc_add_leaf_lib(bad_leaf_malloc    SOURCES tests/bad_leaf_libs/uses_malloc.c)
ccc_add_leaf_lib(bad_leaf_oversized SOURCES tests/bad_leaf_libs/oversized.c)

# ============================================================================
# Example Plugins (serve as both tests and runnable examples)
# ============================================================================
ccc_add_plugin(imu_prod_v1    SOURCES examples/versioning/imu_prod_v1.cpp    CONTRACTS imu_v1)
ccc_add_plugin(imu_cons_v1    SOURCES examples/versioning/imu_cons_v1.cpp    CONTRACTS imu_v1)
ccc_add_plugin(imu_prod_v2    SOURCES examples/versioning/imu_prod_v2.cpp    CONTRACTS imu_v2)
ccc_add_plugin(imu_cons_v2    SOURCES examples/versioning/imu_cons_v2.cpp    CONTRACTS imu_v2)
ccc_add_plugin(imu_v1_to_v2   SOURCES examples/versioning/imu_v1_to_v2.cpp   CONTRACTS imu_v1 imu_v2)

ccc_add_plugin(noisy_sensor   SOURCES examples/replay/noisy_sensor.cpp       CONTRACTS imu_v1)
ccc_add_plugin(det_controller SOURCES examples/replay/det_controller.cpp     CONTRACTS imu_v1 STATIC_LIBS leaf_math)

ccc_add_plugin(integrator_v1  SOURCES examples/save_load/integrator_v1.cpp)
ccc_add_plugin(integrator_v2  SOURCES examples/save_load/integrator_v2.cpp)
ccc_add_plugin(heap_counter   SOURCES examples/save_load/heap_counter.cpp)

ccc_add_plugin(iso_a          SOURCES examples/isolation/iso_a.cpp           STATIC_LIBS conflict_a)
ccc_add_plugin(iso_b          SOURCES examples/isolation/iso_b.cpp           STATIC_LIBS conflict_b)

ccc_add_plugin(slow_primary   SOURCES examples/fault_tolerance/slow_primary.cpp  CONTRACTS imu_v1)
ccc_add_plugin(fast_fallback  SOURCES examples/fault_tolerance/fast_fallback.cpp CONTRACTS imu_v1)
ccc_add_plugin(ctrl_live_v1   SOURCES examples/shadow_mode/ctrl_live_v1.cpp      CONTRACTS imu_v1)
ccc_add_plugin(ctrl_shadow_v2 SOURCES examples/shadow_mode/ctrl_shadow_v2.cpp    CONTRACTS imu_v1)
ccc_add_plugin(shadow_diff    SOURCES examples/shadow_mode/shadow_diff.cpp       CONTRACTS imu_v1)
ccc_add_plugin(wire_tap_rec   SOURCES examples/diagnostics/wire_tap_rec.cpp)
ccc_add_plugin(heavy_svc      SOURCES examples/heavy_service/heavy_svc.cpp)
ccc_add_plugin(init_only_bad  SOURCES examples/confinement/init_only_bad.cpp)
ccc_add_plugin(heap_hog       SOURCES examples/confinement/heap_hog.cpp)
ccc_add_plugin(seccomp_net_probe SOURCES examples/confinement/seccomp_net_probe.cpp)
ccc_add_plugin(burst_pub      SOURCES examples/realtime/burst_pub.cpp       CONTRACTS imu_v1)
ccc_add_plugin(burst_sub      SOURCES examples/realtime/burst_sub.cpp       CONTRACTS imu_v1)
ccc_add_plugin(crash_node     SOURCES examples/blackbox/crash_node.cpp)
ccc_add_plugin(cmd_sender     SOURCES examples/bridges/cmd_sender.cpp     CONTRACTS robot_cmd)
ccc_add_plugin(cmd_receiver   SOURCES examples/bridges/cmd_receiver.cpp   CONTRACTS robot_cmd)
ccc_add_plugin(udp_rx_driver  SOURCES examples/event_io/udp_rx_driver.cpp CONTRACTS robot_cmd)

# Multi-method push bridge (robot_cmd) & latest-snapshot pull bridge (sensor_svc)
ccc_add_async_bridge(robot_cmd  contracts/robot_cmd.idl)
ccc_add_async_bridge(sensor_svc contracts/sensor_svc.idl)

# Recommended Interface-First 2D Robot Example (functional services + auto-generated tx/rx bridge)
ccc_add_plugin(sim_sensor_svc     SOURCES examples/robot_service/sim_sensor_svc.cpp     CONTRACTS sensor_svc)
ccc_add_plugin(waypoint_ctrl_svc  SOURCES examples/robot_service/waypoint_ctrl_svc.cpp  CONTRACTS controller_svc)
ccc_add_plugin(motor_actuator_svc SOURCES examples/robot_service/motor_actuator_svc.cpp CONTRACTS actuator_svc)
ccc_add_plugin(control_loop       SOURCES examples/robot_service/control_loop.cpp       CONTRACTS sensor_svc controller_svc actuator_svc robot_state)
ccc_add_plugin(telemetry_logger   SOURCES examples/robot_service/telemetry_logger.cpp   CONTRACTS robot_state)

# Auto-generated cross-thread SPSC tx/rx bridge plugins from contracts/robot_state.idl (zero hand-written bridge code!)
ccc_add_async_bridge(robot_state contracts/robot_state.idl RTOS_SEALED)

# Static RTOS Mode: seal iso_a/iso_b + robot_service plugins via `ld -r` + `objcopy`
ccc_add_rtos_sealed_plugin(iso_a              SOURCES examples/isolation/iso_a.cpp                 STATIC_LIBS conflict_a)
ccc_add_rtos_sealed_plugin(iso_b              SOURCES examples/isolation/iso_b.cpp                 STATIC_LIBS conflict_b)
ccc_add_rtos_sealed_plugin(sim_sensor_svc     SOURCES examples/robot_service/sim_sensor_svc.cpp     CONTRACTS sensor_svc)
ccc_add_rtos_sealed_plugin(waypoint_ctrl_svc  SOURCES examples/robot_service/waypoint_ctrl_svc.cpp  CONTRACTS controller_svc)
ccc_add_rtos_sealed_plugin(motor_actuator_svc SOURCES examples/robot_service/motor_actuator_svc.cpp CONTRACTS actuator_svc)
ccc_add_rtos_sealed_plugin(control_loop       SOURCES examples/robot_service/control_loop.cpp       CONTRACTS sensor_svc controller_svc actuator_svc robot_state)
ccc_add_rtos_sealed_plugin(telemetry_logger   SOURCES examples/robot_service/telemetry_logger.cpp   CONTRACTS robot_state)

# ============================================================================
# Tests: Intentionally Violating Plugins (for Gatekeeper Verification)
# ============================================================================
enable_testing()

function(ccc_add_bad_plugin NAME SRC)
    add_library(${NAME} MODULE ${SRC})
    add_dependencies(${NAME} core_api_hash_gen)
    set_target_properties(${NAME} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${NAME}"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bad_plugins"
        C_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON
    )
    target_include_directories(${NAME} PRIVATE
        "${CMAKE_SOURCE_DIR}/include"
        "${CMAKE_BINARY_DIR}/generated"
    )
endfunction()

ccc_add_bad_plugin(bad_leaked_symbol   tests/bad_plugins/leaked_symbol.c)
ccc_add_bad_plugin(bad_undeclared_heap tests/bad_plugins/undeclared_heap.c)
ccc_add_bad_plugin(bad_sneaky_dlopen   tests/bad_plugins/sneaky_dlopen.c)
ccc_add_bad_plugin(bad_undeclared_net  tests/bad_plugins/undeclared_net.c)
ccc_add_bad_plugin(bad_stale_abi       tests/bad_plugins/stale_abi.c)
ccc_add_bad_plugin(bad_nondet_clock    tests/bad_plugins/nondet_clock.c)

add_test(
    NAME ccc_e2e_suite
    COMMAND bash "${CMAKE_SOURCE_DIR}/tests/run_tests.sh" "${CMAKE_BINARY_DIR}" "${CMAKE_SOURCE_DIR}"
)

# ============================================================================
# Standalone Installable Core SDK (find_package(ccc))
# ============================================================================
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

add_library(ccc_sdk INTERFACE)
add_dependencies(ccc_sdk core_api_hash_gen)
set_target_properties(ccc_sdk PROPERTIES EXPORT_NAME sdk)
target_include_directories(ccc_sdk INTERFACE
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/generated>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

install(TARGETS ccc_idl ccc_host ccc_sdk
    EXPORT cccTargets
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(DIRECTORY "${CMAKE_SOURCE_DIR}/include/ccc"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
install(FILES "${CORE_API_HASH_H}"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
install(FILES
    "${CMAKE_SOURCE_DIR}/cmake/ccc.cmake"
    "${CMAKE_SOURCE_DIR}/cmake/plugin_exports.map"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ccc"
)
install(EXPORT cccTargets
    FILE cccTargets.cmake
    NAMESPACE ccc::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ccc"
)

configure_package_config_file(
    "${CMAKE_SOURCE_DIR}/cmake/cccConfig.cmake.in"
    "${CMAKE_BINARY_DIR}/cccConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ccc"
)
write_basic_package_version_file(
    "${CMAKE_BINARY_DIR}/cccConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_BINARY_DIR}/cccConfig.cmake"
    "${CMAKE_BINARY_DIR}/cccConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ccc"
)
