# ccc CMake Guardrail Macros
# Enforces 4-layer build isolation + Depth-1 Leaf Library tier + Dual-Mode RTOS sealing:
#   Layer 2: Contracts compiled by ccc_idl -> INTERFACE target (zero cross-contract deps, contracts.lock)
#   Leaf Libs: Static .a with NO deps parameter, restricted includes, -fPIC -fvisibility=hidden, CI .a gate
#   Layer 3 (Dynamic): MODULE .so with -fvisibility=hidden, --gc-sections, -Wl,--exclude-libs,ALL
#   Layer 3 (RTOS Static): Sealed .o via ld -r + objcopy --keep-global-symbol=<plugin>_describe

set(CCC_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "")
set(CCC_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated/contracts" CACHE INTERNAL "")
set(CCC_IDL_FILES "" CACHE INTERNAL "List of all registered Layer 2 IDL files")
set(CCC_CONTRACT_HEADERS "" CACHE INTERNAL "List of generated Layer 2 headers")

function(_ccc_resolve_idl OUT_VAR)
    if(TARGET ccc::ccc_idl)
        set(${OUT_VAR} ccc::ccc_idl PARENT_SCOPE)
    else()
        set(${OUT_VAR} ccc_idl PARENT_SCOPE)
    endif()
endfunction()

function(ccc_add_contract CONTRACT_NAME IDL_FILE)
    get_filename_component(IDL_ABS "${IDL_FILE}" ABSOLUTE)
    set(OUT_HEADER "${CCC_GENERATED_DIR}/${CONTRACT_NAME}.h")
    _ccc_resolve_idl(_CCC_IDL_TARGET)

    set(LOCK_ARGS "")
    set(LOCK_DEPS "")
    if(EXISTS "${CMAKE_SOURCE_DIR}/contracts/contracts.lock")
        set(LOCK_ARGS --lock "${CMAKE_SOURCE_DIR}/contracts/contracts.lock")
        set(LOCK_DEPS "${CMAKE_SOURCE_DIR}/contracts/contracts.lock")
    endif()

    add_custom_command(
        OUTPUT "${OUT_HEADER}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CCC_GENERATED_DIR}"
        COMMAND $<TARGET_FILE:${_CCC_IDL_TARGET}> "${IDL_ABS}" -o "${OUT_HEADER}" ${LOCK_ARGS}
        DEPENDS ${_CCC_IDL_TARGET} "${IDL_ABS}" ${LOCK_DEPS}
        COMMENT "Generating Layer 2 contract header: ${CONTRACT_NAME}.h"
        VERBATIM
    )

    add_custom_target(${CONTRACT_NAME}_gen ALL DEPENDS "${OUT_HEADER}")

    # Layer 2 target is strictly INTERFACE (header-only, no .cpp allowed)
    add_library(${CONTRACT_NAME} INTERFACE)
    add_dependencies(${CONTRACT_NAME} ${CONTRACT_NAME}_gen)
    target_include_directories(${CONTRACT_NAME} INTERFACE "${CCC_GENERATED_DIR}")

    # Track for Layer 1 approved contract allowlist generation
    set(CCC_IDL_FILES "${CCC_IDL_FILES};${IDL_ABS}" CACHE INTERNAL "")
    set(CCC_CONTRACT_HEADERS "${CCC_CONTRACT_HEADERS};${OUT_HEADER}" CACHE INTERNAL "")
endfunction()

# Depth-1 Leaf Library Macro:
# Intentionally accepts NO DEPS argument — cannot depend on other leaf libs or 3rd-party libs.
function(ccc_add_leaf_lib LIB_NAME)
    cmake_parse_arguments(ARG "" "INCLUDE_DIR" "SOURCES" ${ARGN})
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "ccc_add_leaf_lib(${LIB_NAME}): unexpected arguments (deps are strictly forbidden): ${ARG_UNPARSED_ARGUMENTS}")
    endif()

    add_library(${LIB_NAME} STATIC ${ARG_SOURCES})
    set_target_properties(${LIB_NAME} PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/leaf_libs"
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        POSITION_INDEPENDENT_CODE ON
    )
    if(ARG_INCLUDE_DIR)
        target_include_directories(${LIB_NAME} PUBLIC "${ARG_INCLUDE_DIR}")
    endif()
    target_compile_options(${LIB_NAME} PRIVATE
        -ffunction-sections
        -fdata-sections
        -fno-exceptions
        -fno-rtti
    )
endfunction()

function(ccc_add_plugin PLUGIN_NAME)
    cmake_parse_arguments(ARG "" "OUTPUT_DIR" "SOURCES;CONTRACTS;STATIC_LIBS" ${ARGN})
    set(OUT_DIR "${CMAKE_BINARY_DIR}/plugins")
    if(ARG_OUTPUT_DIR)
        set(OUT_DIR "${ARG_OUTPUT_DIR}")
    endif()

    # MODULE library: CMake strictly forbids other targets from linking against MODULEs
    add_library(${PLUGIN_NAME} MODULE ${ARG_SOURCES})
    if(TARGET ccc::sdk)
        target_link_libraries(${PLUGIN_NAME} PRIVATE ccc::sdk)
    else()
        add_dependencies(${PLUGIN_NAME} core_api_hash_gen)
        target_include_directories(${PLUGIN_NAME} PRIVATE
            "${CMAKE_SOURCE_DIR}/include"
            "${CMAKE_BINARY_DIR}/generated"
        )
    endif()
    set_target_properties(${PLUGIN_NAME} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${PLUGIN_NAME}"
        LIBRARY_OUTPUT_DIRECTORY "${OUT_DIR}"
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        POSITION_INDEPENDENT_CODE ON
    )

    target_compile_options(${PLUGIN_NAME} PRIVATE
        -ffunction-sections
        -fdata-sections
    )

    # Link only approved Layer 2 contract interfaces and pinned static libs / Leaf Libs
    foreach(CONTRACT ${ARG_CONTRACTS})
        target_link_libraries(${PLUGIN_NAME} PRIVATE ${CONTRACT})
    endforeach()

    foreach(SLIB ${ARG_STATIC_LIBS})
        target_link_libraries(${PLUGIN_NAME} PRIVATE ${SLIB})
    endforeach()

    # Hide ALL symbols (including static .a libs) except 'plugin_describe' + dead-code strip
    target_link_options(${PLUGIN_NAME} PRIVATE
        "-Wl,--as-needed"
        "-Wl,--gc-sections"
        "-Wl,--exclude-libs,ALL"
        "-Wl,--version-script=${CCC_CMAKE_DIR}/plugin_exports.map"
    )
endfunction()

# Static RTOS Plugin Macro:
# Compiles plugin + its static libs, partially links via `ld -r`, renames plugin_describe ->
# <PLUGIN_NAME>_describe, and localizes ALL other symbols via `objcopy` for full symbol isolation
# without dlopen().
function(ccc_add_rtos_sealed_plugin PLUGIN_NAME)
    cmake_parse_arguments(ARG "" "" "SOURCES;CONTRACTS;STATIC_LIBS" ${ARGN})

    add_library(${PLUGIN_NAME}_rtos_obj OBJECT ${ARG_SOURCES})
    if(TARGET ccc::sdk)
        target_link_libraries(${PLUGIN_NAME}_rtos_obj PRIVATE ccc::sdk)
    else()
        add_dependencies(${PLUGIN_NAME}_rtos_obj core_api_hash_gen)
        target_include_directories(${PLUGIN_NAME}_rtos_obj PRIVATE
            "${CMAKE_SOURCE_DIR}/include"
            "${CMAKE_BINARY_DIR}/generated"
        )
    endif()
    target_compile_definitions(${PLUGIN_NAME}_rtos_obj PRIVATE
        plugin_describe=${PLUGIN_NAME}_describe
    )
    target_compile_options(${PLUGIN_NAME}_rtos_obj PRIVATE
        -fvisibility=hidden
        -ffunction-sections
        -fdata-sections
        -fno-exceptions
        -fno-rtti
    )
    foreach(CONTRACT ${ARG_CONTRACTS})
        target_link_libraries(${PLUGIN_NAME}_rtos_obj PRIVATE ${CONTRACT})
    endforeach()

    set(PARTIAL_O "${CMAKE_BINARY_DIR}/rtos_sealed/${PLUGIN_NAME}_partial.o")
    set(SEALED_O  "${CMAKE_BINARY_DIR}/rtos_sealed/${PLUGIN_NAME}_sealed.o")

    set(SLIB_FILES "")
    foreach(SLIB ${ARG_STATIC_LIBS})
        list(APPEND SLIB_FILES $<TARGET_FILE:${SLIB}>)
    endforeach()

    add_custom_command(
        OUTPUT "${SEALED_O}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/rtos_sealed"
        COMMAND ld -r --force-group-allocation $<TARGET_OBJECTS:${PLUGIN_NAME}_rtos_obj> ${SLIB_FILES} -o "${PARTIAL_O}"
        COMMAND objcopy --keep-global-symbol=${PLUGIN_NAME}_describe "${PARTIAL_O}" "${SEALED_O}"
        DEPENDS $<TARGET_OBJECTS:${PLUGIN_NAME}_rtos_obj> ${ARG_STATIC_LIBS}
        COMMENT "Sealing RTOS static plugin (ld -r + objcopy): ${PLUGIN_NAME}_sealed.o"
        VERBATIM
    )
    add_custom_target(${PLUGIN_NAME}_rtos_sealed ALL DEPENDS "${SEALED_O}")
    set(${PLUGIN_NAME}_SEALED_OBJ "${SEALED_O}" PARENT_SCOPE)
endfunction()

# Auto-Generated Cross-Thread Functional Bridge Macro:
# Generates `<CONTRACT_NAME>_tx` and `<CONTRACT_NAME>_rx` plugins directly from a push-style
# Layer 2 interface IDL via `ccc_idl --emit-bridge-tx/--emit-bridge-rx` so domain plugins never
# write queue/port boilerplate or commit to a transport.
function(ccc_add_async_bridge CONTRACT_NAME IDL_FILE)
    cmake_parse_arguments(ARG "RTOS_SEALED" "INTERFACE" "" ${ARGN})
    get_filename_component(IDL_ABS "${IDL_FILE}" ABSOLUTE)
    _ccc_resolve_idl(_CCC_IDL_TARGET)

    set(BRIDGE_DIR "${CMAKE_BINARY_DIR}/generated/bridges")
    set(TX_CPP "${BRIDGE_DIR}/${CONTRACT_NAME}_tx.cpp")
    set(RX_CPP "${BRIDGE_DIR}/${CONTRACT_NAME}_rx.cpp")

    set(LOCK_ARGS "")
    set(LOCK_DEPS "")
    if(EXISTS "${CMAKE_SOURCE_DIR}/contracts/contracts.lock")
        set(LOCK_ARGS --lock "${CMAKE_SOURCE_DIR}/contracts/contracts.lock")
        set(LOCK_DEPS "${CMAKE_SOURCE_DIR}/contracts/contracts.lock")
    endif()

    set(IFACE_ARGS "")
    if(ARG_INTERFACE)
        set(IFACE_ARGS --interface "${ARG_INTERFACE}")
    endif()

    add_custom_command(
        OUTPUT "${TX_CPP}" "${RX_CPP}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${BRIDGE_DIR}"
        COMMAND $<TARGET_FILE:${_CCC_IDL_TARGET}> "${IDL_ABS}"
                --emit-bridge-tx "${TX_CPP}"
                --emit-bridge-rx "${RX_CPP}"
                --header "${CONTRACT_NAME}.h"
                ${IFACE_ARGS}
                ${LOCK_ARGS}
        DEPENDS ${_CCC_IDL_TARGET} "${IDL_ABS}" ${LOCK_DEPS}
        COMMENT "Generating Layer 2 async tx/rx bridge plugins for ${CONTRACT_NAME}"
        VERBATIM
    )

    ccc_add_plugin(${CONTRACT_NAME}_tx SOURCES "${TX_CPP}" CONTRACTS ${CONTRACT_NAME})
    ccc_add_plugin(${CONTRACT_NAME}_rx SOURCES "${RX_CPP}" CONTRACTS ${CONTRACT_NAME})

    if(ARG_RTOS_SEALED)
        ccc_add_rtos_sealed_plugin(${CONTRACT_NAME}_tx SOURCES "${TX_CPP}" CONTRACTS ${CONTRACT_NAME})
        ccc_add_rtos_sealed_plugin(${CONTRACT_NAME}_rx SOURCES "${RX_CPP}" CONTRACTS ${CONTRACT_NAME})
    endif()
endfunction()
