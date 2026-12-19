#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__has_include)
  #if __has_include("core_api_hash.h")
    #include "core_api_hash.h"
  #endif
#endif

#ifndef CCC_CORE_API_SHA256_INIT
  #define CCC_CORE_API_SHA256_INIT { 0 }
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define CCC_ABI_VERSION 2u
#define CCC_META_MAGIC  0x4343434Du /* "CCCM" */
#define CCC_META_SECTION ".ccc_meta"

typedef enum {
    CCC_PORT_IN           = 0,
    CCC_PORT_OUT          = 1,
    CCC_PORT_SERVICE_REQ  = 2,
    CCC_PORT_SERVICE_PROV = 3
} CccPortDir;

typedef enum {
    CCC_MEM_HOST        = 0,
    CCC_MEM_DEVICE_VRAM = 1,
    CCC_MEM_UNIFIED     = 2
} CccMemoryDomain;

typedef enum {
    CCC_MEM_STATIC_ONLY = 0, /* Default: zero dynamic heap; snapshotable & RTOS eligible */
    CCC_MEM_INIT_ONLY   = 1, /* Opt-in: heap allowed only during init() */
    CCC_MEM_USES_HEAP   = 2  /* Opt-in: heap allowed; lower compliance tier */
} CccMemoryTier;

typedef enum {
    CCC_DET_DETERMINISTIC     = 0, /* Default: zero OS clock/RNG/threads; bit-for-bit replayable */
    CCC_DET_NON_DETERMINISTIC = 1  /* Opt-in: GPU/ML/hardware drivers; boundary-replayed */
} CccDeterminismTier;

typedef enum {
    CCC_CAP_NONE           = 0u,
    CCC_CAP_VULKAN_COMPUTE = 1u << 0,
    CCC_CAP_RT_THREAD      = 1u << 1,
    CCC_CAP_NETWORK        = 1u << 2,
    CCC_CAP_FILESYSTEM     = 1u << 3,
    CCC_CAP_DEVICE_IO      = 1u << 4,
    CCC_CAP_WIRE_TAP       = 1u << 5,
    CCC_CAP_LARGE_BINARY   = 1u << 6
} CccCapabilityFlags;

typedef enum {
    CCC_LOG_DEBUG = 0,
    CCC_LOG_INFO  = 1,
    CCC_LOG_WARN  = 2,
    CCC_LOG_ERROR = 3
} CccLogLevel;

/* Pre-dlopen ELF header embedded in .ccc_meta section */
typedef struct {
    uint32_t magic;
    uint32_t abi_version;
    uint32_t memory_tier;
    uint32_t determinism_tier;
    uint32_t capabilities;
    uint8_t  core_api_sha256[32];
} CccPluginElfMeta;

/* Atomic contract reference emitted by ccc_idl */
typedef struct {
    const char* name;
    const char* version;
    uint8_t     sha256[32];
} CccContractRef;

typedef struct {
    const char*    name;
    CccPortDir      dir;
    CccMemoryDomain domain;
    const char*    contract_name;
    const char*    contract_version;
    uint8_t        contract_sha256[32];
    size_t         element_size; /* Size of fixed-layout POD message struct */
    bool           optional;
} CccPortDescriptor;

/* Tier-2 state serialization buffers (used by MEM_INIT_ONLY / MEM_USES_HEAP plugins) */
typedef struct {
    uint8_t* data;
    size_t   capacity;
    size_t   size;
} CccWriteBuffer;

typedef struct {
    const uint8_t* data;
    size_t         size;
    size_t         offset;
} CccReadBuffer;

typedef struct CccPluginInstance* CccPluginHandle;
typedef struct CccPortEndpoint*   CccPortHandle;
typedef struct CccConfigView*     CccConfigHandle;

typedef struct {
    const void* vtable;
    void*       self;
    void*       owner; /* Opaque Layer 1 callee allocation-attribution handle (may be NULL) */
} CccServiceBinding;

/* Wire-tap record delivered to CAP_WIRE_TAP plugins */
typedef struct {
    const char*    src_node;
    const char*    src_port;
    uint64_t       timestamp_ns;
    const char*    contract_name;
    const char*    contract_version;
    uint8_t        contract_sha256[32];
    const void*    raw_bytes;
    size_t         byte_len;
} CccWireTapRecord;

typedef void (*CccWireTapCallback)(void* user_ctx, const CccWireTapRecord* record);

typedef struct {
    /* Arena allocation owned by Layer 1 (for MEM_STATIC_ONLY state & scratch) */
    void* (*arena_alloc)(void* host_ctx, size_t bytes, size_t alignment);

    /* Data port lookup & bounded message passing (PORT_OUT -> PORT_IN) */
    CccPortHandle (*get_port)(void* host_ctx, const char* port_name);
    bool (*port_publish)(void* host_ctx, CccPortHandle port, const void* data, size_t bytes);
    bool (*port_try_recv)(void* host_ctx, CccPortHandle port, void* out_buf, size_t buf_bytes, size_t* out_len);

    /* Service contract binding (PORT_SERVICE_PROV -> PORT_SERVICE_REQ) */
    bool (*register_service)(void* host_ctx, const char* port_name, const void* vtable, void* self);
    bool (*get_service)(void* host_ctx, const char* port_name, CccServiceBinding* out_binding);

    /* Config parameter queries (populated from Layer 4 Lua config table) */
    bool (*cfg_get_i64)(CccConfigHandle cfg, const char* key, int64_t* out_val);
    bool (*cfg_get_f64)(CccConfigHandle cfg, const char* key, double* out_val);
    bool (*cfg_get_bool)(CccConfigHandle cfg, const char* key, bool* out_val);
    bool (*cfg_get_str)(CccConfigHandle cfg, const char* key, const char** out_val);

    /* Structured logging via Layer 1 */
    void (*log)(void* host_ctx, CccLogLevel level, const char* msg);

    /* Monotonic timestamp in nanoseconds (virtual clock in replay mode) */
    uint64_t (*now_ns)(void* host_ctx);

    /* Deterministic per-node seeded PRNG (replaces OS rand/random) */
    uint64_t (*rand_u64)(void* host_ctx);

    /* Privileged wire-tap registration (requires CCC_CAP_WIRE_TAP) */
    bool (*register_wire_tap)(void* host_ctx, CccWireTapCallback cb, void* user_ctx);

    /* Waitable stop eventfd for hz=0 blocking I/O threads (-1 in replay/RTOS) */
    int (*get_stop_fd)(void* host_ctx);

    /* Scoped callee memory-budget attribution across `provides` boundaries */
    void* (*enter_service_scope)(void* host_ctx, void* callee_owner);
    void  (*leave_service_scope)(void* host_ctx, void* prev_scope);

    void* host_ctx;
} CccCoreApi;

typedef struct {
    uint32_t                abi_version;
    const char*             plugin_name;
    const CccPortDescriptor* ports;
    size_t                  port_count;
    CccMemoryTier            memory_tier;
    CccDeterminismTier       determinism_tier;
    uint32_t                capabilities;
    size_t                  state_arena_bytes; /* Pre-allocated by Layer 1 */

    bool (*init)(CccPluginHandle* out_self, const CccCoreApi* core, CccConfigHandle cfg);
    void (*tick)(CccPluginHandle self, const CccCoreApi* core);
    void (*shutdown)(CccPluginHandle self, const CccCoreApi* core);

    /* Optional Tier-2 state hooks (for MEM_INIT_ONLY / MEM_USES_HEAP plugins) */
    bool (*save_state)(CccPluginHandle self, CccWriteBuffer* out);
    bool (*load_state)(CccPluginHandle self, CccReadBuffer* in);

    /* Optional worker-thread lifecycle hooks (invoked on assigned worker thread before first tick / exit) */
    bool (*on_thread_start)(CccPluginHandle self, const CccCoreApi* core);
    void (*on_thread_stop)(CccPluginHandle self, const CccCoreApi* core);
} CccPluginDescriptor;

/* Helper macro to declare the single exported entry point + pre-dlopen ELF metadata */
#if defined(__GNUC__) || defined(__clang__)
  #define CCC_EXPORT __attribute__((visibility("default")))
  #if defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 11)
    #define CCC_META_ATTR __attribute__((section(CCC_META_SECTION), used, retain, aligned(4)))
  #else
    #define CCC_META_ATTR __attribute__((section(CCC_META_SECTION), used, aligned(4)))
  #endif
  #define CCC_ELF_META_EX(tier, det, caps)                                              \
      CCC_META_ATTR                                                                     \
      static const CccPluginElfMeta ccc_plugin_elf_meta_ = {                             \
          CCC_META_MAGIC, CCC_ABI_VERSION, (uint32_t)(tier),             \
          (uint32_t)(det), (uint32_t)(caps), CCC_CORE_API_SHA256_INIT           \
      }
  #define CCC_ELF_META(tier, caps) CCC_ELF_META_EX((tier), CCC_DET_DETERMINISTIC, (caps))
#else
  #define CCC_EXPORT
  #define CCC_ELF_META_EX(tier, det, caps)
  #define CCC_ELF_META(tier, caps)
#endif

/* Every Layer 3 plugin MUST export ONLY this symbol */
typedef const CccPluginDescriptor* (*CccPluginDescribeFn)(void);

#ifdef __cplusplus
}
#endif
