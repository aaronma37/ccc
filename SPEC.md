# Architecture Specification: 4-Layer Flat Component Microkernel

**Status:** Draft Specification (Rev 2)  
**Target Domain:** High-frequency, single-process, threaded C++/polyglot robotics stack (ROS replacement) with native Vulkan compute support, deterministic replay, and dual-mode Linux `PREEMPT_RT` / MCU RTOS deployment  
**Source Context:** Distilled from architectural design sessions ([Session 1](https://share.gemini.google/IXc2xorU9Htt), [Session 2](https://share.gemini.google/uJkrqbwFPF1r))

---

## 1. Problem Statement & Design Goals

Large C++ robotics codebases built on hierarchical code reuse and vertically stacked message schemas inevitably degrade into deep dependency graphs (20–30+ layers). In such systems, a single mid-level header or message edit triggers cascading multi-hour or multi-day CI rebuilds and forces constant cross-team coordination.

Strict acyclic levelization alone is insufficient: an acyclic 30-layer DAG is still deep, leaks implementation details through C++ `#include` chains, and couples teams organizationally. Similarly, pub/sub-only message passing (e.g., ROS) degrades into distributed monoliths via global topic names, vertically nested "God Structs," and untraceable async control flow.

### Primary Goals
1. **Bounded CI Blast Radius & Maximum Parallelism:** Enforce a hard ceiling of **4 dependency layers** (plus a depth-1 zero-dependency Leaf Library utility tier) so every implementation unit (Layer 3) is an independent leaf node that compiles in parallel with zero downstream rebuild impact.
2. **Mechanical Enforcement (No Clean Workarounds):** Enforce dependency flatness, symbol isolation, binary size caps, capability boundaries, contract immutability/versioning, memory compliance, and determinism mechanically via the IDL compiler, build macros, ELF/archive verification, and the Layer 1 runtime gatekeeper—not developer honor systems.
3. **Zero-Copy In-Process Performance & Native GPU Interop:** Run nodes as threads and Vulkan compute queues inside a single trusted process, passing fixed-layout data and typed resource handles zero-copy across boundaries (~1–2 ns same-thread vtable calls; lock-free arena queues cross-thread).
4. **Polyglot Layer 3 with Contained Dependencies:** Support C++, C, Zig, Rust, Vulkan SPIR-V, and sandboxed Lua plugins side-by-side, allowing conflicting third-party library versions to coexist without symbol or header leakage.
5. **Verifiable Safety Compliance, Determinism & Redundancy:** Default to heap-free, deterministic, arena-backed plugins with bit-for-bit virtual-clock replay, instant save-state rewind, live shadow mode, `.blackbox` crash bundles, and two-computer live failover—while providing explicit, auditable opt-in tiers for plugins that require third-party C++ libraries.
6. **Write Once, Deploy to Linux or MCU RTOS:** Support a single Layer 4 Lua topology and identical `MEM_STATIC_ONLY` Layer 3 plugin code across both dynamic Linux `PREEMPT_RT` hosts (`.so` + `dlopen`) and statically compiled MCU RTOS firmware (FreeRTOS/Zephyr via C codegen + `ld -r`/`objcopy` symbol isolation).

### Explicit Tradeoffs & Non-Goals
- **No Vertical Code Reuse Across Domain Components:** Domain logic is never shared via header inheritance or plugin-to-plugin linking. Stateless Leaf Libraries, duplication, or explicit Layer 2 service contracts are preferred over coupling.
- **No C++ ABI Across Boundaries:** C++ `virtual` classes, templates, exceptions, RTTI, `std::string`, `std::vector`, and `std::shared_ptr` are forbidden at Layer 2 boundaries.
- **No User-Facing `main()`:** Application startup and topology wiring are strictly declarative (Layer 4) and executed by the Layer 1 host (at boot on Linux, or at build time on MCU RTOS).
- **Runtime vs. Compile-Time Wiring:** On Linux, concrete plugin composition is validated at boot/CI time by Layer 1 rather than at link time.
- **Explicit Multi-Machine Networking:** Multi-machine / fleet communication is never implicit DDS magic; it is wired explicitly via dedicated Layer 3 bridge plugins (e.g., `network_bridge.so`).

---

## 2. System Overview: The 4-Layer Architecture

```
┌─────────────────────────────────────────────────────────────────────────┐
│ Layer 4: Declarative System Wiring (Sandboxed Lua — Dual-Mode)          │
│   Threads, Vulkan queues, plugin instances, port wiring, budgets,       │
│   capabilities, deadlines/fallbacks, version policies, fault injection, │
│   shadow mode, and replay topologies.                                   │
│   [Linux: evaluated at boot]   [MCU RTOS: codegens topology_generated.c]│
├─────────────────────────────────────────────────────────────────────────┤
│ Layer 3: Self-Contained Plugins (.so / .dll / .spv / .lua / sealed .o)  │
│   Zero public headers. Zero Layer 3 → Layer 3 dependencies.             │
│   Statically links pinned 3rd-party libs & Leaf Libraries (-fPIC,       │
│   -fvisibility=hidden, -Wl,--exclude-libs,ALL, --gc-sections).          │
│   Single exported C-ABI symbol: plugin_describe().                      │
│   └─► [Leaf Library Tier (.a): depth-1 stateless utilities, deps=[],    │
│        CI archive gatekeeper, UND allowlist, 128–256 KB size cap]       │
├─────────────────────────────────────────────────────────────────────────┤
│ Layer 2: Flat Contracts (Tiny Custom IDL → Featherweight C-ABI)         │
│   Zero Layer 2 → Layer 2 imports. Fixed-layout POD structs, typed       │
│   opaque handles, batch-oriented vtables, versioned identifiers,        │
│   (name, version) + canonical AST SHA-256 hash.                         │
│   [Optional Layer 1.5: Frozen POD primitives e.g. Timestamp, Vec3]      │
├─────────────────────────────────────────────────────────────────────────┤
│ Layer 1: Core Runtime & Gatekeeper Host (C/C++ or Zig, C-ABI surface)   │
│   Owns main(), ELF/signature/size gatekeeper, contract & version        │
│   registry, PREEMPT_RT thread & queue engine, virtual-clock replay      │
│   scheduler, deadline watchdogs, Vulkan host & arenas, X-ray telemetry, │
│   boot-only Lua VM, wire-tap & .blackbox crash recorder.                │
└─────────────────────────────────────────────────────────────────────────┘
```

### Strict Dependency Matrix

| Layer | May Depend On | Explicitly Forbidden From Depending On |
| :--- | :--- | :--- |
| **Layer 1 (Core Host)** | OS (`PREEMPT_RT` / RTOS), hardware runtimes (Vulkan/CUDA/CAN), embedded Lua VM, approved Layer 2 hash allowlist | Layer 3 plugins (at compile time), non-hardware 3rd-party libs (OpenCV, PCL, etc.) |
| **Layer 2 (Contracts)** | Layer 1.5 frozen POD primitives (optional), C99 `stdint`/`stddef`/`stdbool` | **Any sibling Layer 2 contract**, Layer 3, Layer 4, STL/JSON |
| **Leaf Libraries (`.a`)** | C/C++ standard library headers (minimal math/runtime allowlist), own directory only | **Any other Leaf Library**, any 3rd-party library, Layer 2, Layer 3, dynamic heap |
| **Layer 3 (Plugins)** | Layer 1 C-ABI runtime API, any Layer 2 contracts, Leaf Libraries, pinned immutable static 3rd-party libs (`//third_party/...`) | **Any other Layer 3 plugin**, unpinned `main`/`HEAD` internal libs |
| **Layer 4 (Wiring)** | Compiled Layer 3 artifacts (by name/path), Layer 1 Lua wiring API | Arbitrary OS/IO APIs, business logic, static library build graphs |

---

## 3. Layer 1: Core Runtime & Gatekeeper Host

Layer 1 is implemented in C, C++, or Zig and exposes a stable, versioned C-ABI (`CoreApi`) to Layer 3 plugins. It owns the OS `main()` entry point and acts as an **omniscient, fail-fast gatekeeper**: the system refuses to boot if any Layer 2, Layer 3, or Layer 4 constraint is violated.

**Scope & Lightweight Core Rule:** Layer 1 is intentionally kept **minimal and featherweight** (~2–5 MB on Linux; tens of KB on MCU RTOS). It is reserved strictly for OS scheduling, contiguous memory arenas, mechanical gatekeeping, and **hardware-bound runtimes** (Vulkan, CUDA/TensorRT device runtimes, CAN/network drivers). Non-hardware libraries (OpenCV, PCL, ONNX) must never be promoted into Layer 1. Furthermore, higher-level capabilities (Vulkan host, X-ray telemetry transport, fault injection, `.blackbox` bundling, and two-computer arena streaming) are structured as **compile-time optional modules** or privileged `CAP_WIRE_TAP` Layer 3 plugins—never bloating the minimal Core Kernel or MCU RTOS builds.

### 3.1 Core Subsystems
1. **Plugin Loader & Gatekeeper**
   - Inspects every native plugin binary *before* calling `dlopen(..., RTLD_LOCAL)` (Linux) / `LoadLibrary` (Windows).
   - Verifies cryptographic signatures (e.g., Ed25519 signed by CI) in production/strict modes.
   - Verifies **Host ABI compatibility** (`host_abi_version` and `core_api_sha256`) before invoking any plugin function pointer.
   - Enforces a **hard `.text + .rodata` binary-size cap** (e.g., 4 MB default) unless the plugin is granted an explicit `CAP_LARGE_BINARY` waiver in Layer 4.
   - Loads plugins with `RTLD_LOCAL` so symbols never leak into the global process symbol table.
2. **Contract & Version Registry**
   - Maintains a compiled-in allowlist of CI-approved Layer 2 `(contract_name, contract_version, contract_sha256)` tuples.
   - Enforces **contract immutability** across all loaded plugins (halts boot if two plugins claim the same `(name, version)` with different `contract_sha256` hashes).
   - Enforces Layer 4 deprecation warnings (`deprecate`) and hard sunset gates (`min_version`).
   - Maps `(ContractID, version, contract_sha256) -> vtable_ptr` for synchronous service bindings.
3. **Real-Time Thread, Queue & Determinism Engine**
   - **Live Mode (Linux `PREEMPT_RT`):** Spawns OS threads declared in Layer 4, configuring CPU core isolation (`isolcpus` / `nohz_full` affinity), memory locking (`mlockall()` so RT arenas never page-fault), `SCHED_FIFO` priorities for `MEM_STATIC_ONLY` control threads, and memory compliance policies.
   - **Replay Mode (Virtual Clock & Barrier Scheduler):** Replaces wall-clock time with a deterministic virtual clock (`CoreApi->now_ns`) driven by recorded log timestamps, and steps the Layer 4 graph in a fixed deterministic order (single-threaded or barrier-synchronized) so recorded missions replay bit-for-bit on standard Linux/CI runners at up to 300x speed.
   - Provides deterministic seeded RNG via `CoreApi` so plugins never call OS randomness directly.
   - Owns lock-free inter-thread queues for zero-copy passing of host pointers, slices, and typed opaque handles.
   - Applies optional per-thread `seccomp-bpf` filters (Linux) to block raw-syscall capability bypasses.
4. **Deadline Watchdog & Atomic Fallback Controller**
   - Monitors per-node tick budgets (`max_tick_ms`), memory ceilings, and fault signals.
   - On deadline miss, OOM violation, or fault, atomically switches the affected port wire to the Layer 4-declared fallback plugin on the next tick (safe limp mode).
5. **Vulkan Runtime & Memory Manager**
   - Owns the `VkDevice`, compute queues, and memory arenas (`MEM_HOST`, `MEM_DEVICE_VRAM`, `MEM_UNIFIED`).
   - Optionally pins host arenas at deterministic virtual addresses (`mmap` with `MAP_FIXED_NOREPLACE`) to support cross-machine live arena transfer.
   - Loads `.spv` (SPIR-V) compute plugins and manages `VK_KHR_buffer_device_address` / `std430` buffers.
   - Inserts Vulkan pipeline barriers and timeline semaphores for GPU→GPU port edges (zero CPU round-trip) and automatic staging-buffer DMA transfers across `MEM_HOST` ↔ `MEM_DEVICE_VRAM` wires.
6. **X-Ray Telemetry, Fault Injection & Breakpoint Engine**
   - Automatically streams live per-node CPU/GPU frame time, queue backpressure, arena high-water marks, and IDL-decoded port values with zero instrumentation in Layer 3.
   - Supports wire-level fault injection (packet drop, latency/jitter, stream freeze) and wire-level conditional breakpoints (`break_if(...)`) that freeze the virtual clock and halt the graph for inspection.
7. **Embedded Lua VM (Boot-Only on Linux / Build-Time on RTOS)**
   - Runs the Layer 4 `.lua` wiring script in a stripped, read-only sandbox at boot, validates the topology graph, and immediately executes `lua_close()` before starting execution loops—incurring **zero runtime overhead** on the hot path.
8. **Tooling & Introspection CLI**
   - Supports `--gen-lua-stubs <plugin_dir>` to scan compiled Layer 3 binaries via `plugin_describe()` and emit LuaLS type definitions, giving Layer 4 authors IDE autocomplete and static checking without exposing Layer 3 source code.

---

## 4. Layer 2: Flat Contracts (Tiny Custom IDL → C-ABI)

Layer 2 is defined in a **tiny, purpose-built IDL** (~300-line parser + codegen; no expressions, control flow, or optimizer) rather than raw C++ pure virtual classes or hand-written C headers.

### 4.1 Language Rules & Enforced Guardrails
- **No `import` Keyword:** Layer 2 contracts physically cannot reference sibling Layer 2 contracts, permanently eliminating vertical message stacking ("God Structs"). (Optional Layer 1.5 frozen POD primitives such as `TimestampNs` or `Vec3f` may be built-in primitives of the IDL.)
- **Batch-Oriented Interface Design Rule:** Because same-thread cross-plugin calls cannot be inlined across `.so` boundaries (~1–2 ns vtable call + C-ABI register convention), Layer 2 service methods must be **batch-oriented** (e.g., operating on slices per frame rather than per-element inner-loop calls).
- **Allowed Types Only:**
  - Fixed-size scalar primitives (`i8`..`i64`, `u8`..`u64`, `f32`, `f64`, `bool`).
  - Fixed-layout POD `data` structs with explicit alignment (matching C ABI and Vulkan `std430`).
  - Typed slices `(const T* data, size_t len)` for zero-copy variable-length views.
  - **Typed Opaque Handles** (e.g., `opaque Texture;`, `opaque BufferHandle;`): distinct, un-dereferenceable, un-castable resource tokens (32/64-bit IDs or incomplete struct pointers) safe for passing GPU/OS resources without leaking implementation layouts or enabling covert data smuggling.
  - Pure `interface` method signatures compiled to C structs of function pointers.
- **Banned Types (Anti-Tunneling):**
  - `void*`, `any`, raw untyped byte slices (`[]u8`), and arbitrary unvalidated strings are **forbidden** in Layer 2 signatures to prevent covert coupling between plugins.
  - No heap-owning containers (`std::string`, `std::vector`, `std::shared_ptr`) and no function bodies.
- **Core-Baked Immutable Versioning & Canonical AST Hashing:**
  - Every contract file declares an explicit name and version (e.g., `imu_v1.idl` → `contract imu @ v1;`). `ccc_idl` enforces immutability locally and in CI via a flat `contracts.lock` file mapping `(name, version) -> sha256`; editing an existing `*_vN.idl` in place immediately fails compilation.
  - The IDL compiler hashes the canonical AST (ignoring comments/whitespace) to emit a `CONTRACT_SHA256[32]` constant alongside `CONTRACT_NAME`, `CONTRACT_VERSION`, and a `CCC_CONTRACT(<name>, v<N>)` helper macro that populates `PortDescriptor` fields atomically (preventing mismatched version/hash metadata).
  - Build-time hashing of `core_api.h` (`core_api_hash.h`) bakes `core_api_sha256` into both Layer 1 and every plugin's `.ccc_meta` section for pre-`dlopen` Host ABI verification.

### 4.2 Versioned Codegen, File-Level Aliases & Adapter Plugins
- **Versioned Identifiers (Zero ODR Violations):** The IDL generator bakes the contract version into generated identifiers (`ImuData_v1` in C99; `imu::v1::ImuData` in C++).
- **Ergonomic File-Level Aliases:** Standard Layer 3 plugins place a single alias at the top of the file (`using ImuData = imu::v1::ImuData;` in C++, or `typedef ImuData_v1 ImuData;` in C). Upgrading a plugin to `v2` is a one-character edit at the top of the file, and repo-wide deprecation audits remain trivially greppable.
- **Stateless Adapter Plugins:** During rolling upgrades, when Node A emits `imu@v1` and Node B consumes `imu@v2`, a tiny stateless Layer 3 Adapter plugin (`imu_v1_to_v2.so`) `#include`s both headers cleanly in the same translation unit without ODR violations and converts `v1 → v2` on the same thread (~2 ns vtable call + field copy). Once Node A upgrades, the adapter is deleted from Layer 4.

### 4.3 Featherweight Codegen & Serialization Quarantine
- **Primary Contract Header (`<name>_v<N>.h`):** Pure C99 depending *only* on `<stdint.h>`, `<stddef.h>`, and `<stdbool.h>`. Compiles in milliseconds with zero template or JSON bloat.
- **Ergonomic Bindings:** The IDL generator optionally emits thin, header-only C++ wrapper classes (namespaced by version), Zig/Rust bindings, and Vulkan/SPIR-V `std430` struct definitions—all backed by the exact same C-ABI binary layout.
- **Quarantined Debug/JSON Codegen:** Serialization (`to_json`, human-readable formatters) is emitted into a completely separate opt-in file (`<name>_v<N>_debug.c/.h`) compiled *only* by dedicated diagnostic/UI tooling—never pulled into production plugin headers.

#### Example Generated C99 Contract
```c
// Generated from point_filter_v1.idl — dependencies: stdint.h, stddef.h, stdbool.h
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define POINT_FILTER_V1_NAME    "point_filter"
#define POINT_FILTER_V1_VERSION "v1"
static const uint8_t POINT_FILTER_V1_SHA256[32] = { /* canonical AST hash */ };

typedef struct {
    float x, y, z, intensity;
} Point3D_v1;

typedef struct PointFilterHandle_v1* PointFilterHandle_v1; // Typed opaque handle

typedef struct {
    void (*filter)(PointFilterHandle_v1 self,
                   const Point3D_v1* in, size_t count,
                   Point3D_v1* out, float threshold);
} IPointFilter_v1;
```

---

## 5. Layer 3: Self-Contained Plugins & Leaf Libraries

Layer 3 plugins are isolated, independently compiled binary islands (`.so`/`.dll` for CPU, `.spv` for Vulkan compute, sandboxed `.lua` scripts, or sealed `.o` modules for static MCU RTOS builds) with **zero public headers**.

### 5.1 Build, Linking & Size Hygiene Rules (Native Plugins)
- **Target Type (Linux Dynamic Mode):** Built as un-linkable module binaries (e.g., CMake `MODULE`, Bazel `cc_binary(linkshared = True)` with visibility restricted to Layer 4).
- **Total Symbol Hiding (Hard Requirement):**
  - **Linux (`.so`):** Compiled with `-fvisibility=hidden` and linked with `-Wl,--exclude-libs,ALL` (Linux) / explicit `/EXPORT` (MSVC) so **only** `plugin_describe` is exported.
  - **MCU RTOS (Static Mode):** Sealed via a 2-step macro pipeline: partial link (`ld -r`) combining the plugin's objects and static dependencies into `<plugin>_sealed.o`, followed by `objcopy --keep-global-symbol=<plugin>_describe <plugin>_sealed.o` to localize all other symbols before final firmware link. This preserves full symbol isolation without `dlopen()`.
- **Dead-Code Stripping & Deployment Size:**
  - All Layer 3 and Leaf Library build macros enforce `-ffunction-sections -fdata-sections` and `-Wl,--gc-sections` (with LTO where applicable) so every function unreachable from `plugin_describe()` is discarded.
  - Deployed `.so` binaries are stripped (`strip`) for target storage/OTA efficiency, with separate `.debug` files archived in CI for post-mortem symbolication.
- **Self-Contained Static Dependencies & Heavy Library Isolation:**
  - **Small, hot libraries** (Eigen, Leaf Libraries, parsers): Statically linked (`-fPIC`) inside the plugin for full inlining and LTO.
  - **Massive libraries** (OpenCV, PCL, ONNX, inference engines): Must NOT be duplicated across N plugins (avoiding RAM/RSS and L1i/L2 I-cache pressure). Instead, isolate each heavy library inside **one dedicated Layer 3 Service Plugin** granted an explicit `CAP_LARGE_BINARY` waiver in Layer 4, exposing a clean Layer 2 contract. Conflicting versions (e.g., `opencv_v4_svc.so` and `opencv_v5_svc.so`) can still coexist side-by-side during migrations.
  - **Domain/Stateful Internal Libraries** (coordinate conventions, safety limits, calibration logic) are forbidden as pinned static libs to prevent runtime version-skew bugs; they must be exposed as Layer 2 contracts/plugins.
  - Build-system visibility rules strictly forbid any Layer 3 target from depending on another Layer 3 target.
- **Private Messaging (Proxy/Stub Pattern):** Where nodes communicate across threads with custom internal formats, a plugin pair may encapsulate private message structures internally while exposing only flat Layer 2 contracts externally—eliminating public vertical message sprawl.

### 5.2 Leaf Library Tier (Zero-Dependency Static Utilities)
To allow full compiler inlining for lightweight common utilities (quaternions, ring buffers, PID controllers, CRC checks) without recreating a tangled internal library web, Layer 3 may statically link **Leaf Libraries** (`.a`) governed by two mechanical rules:
1. **Locked Build Macro (`define_leaf_lib` / `ccc_add_leaf_lib`):**
   - Literally accepts **no `deps` parameter** (`deps = []`), making Leaf → Leaf and Leaf → 3rd-party dependencies structurally impossible.
   - Restricts compiler include paths strictly to standard library headers and the leaf library's own directory.
   - Forces `-fPIC -fvisibility=hidden -ffunction-sections -fdata-sections`.
2. **CI Archive (`.a`) Gatekeeper:**
   - Inspects every `.o` inside the compiled `.a` archive before merge/publish.
   - **Undefined Symbol (`UND`) Allowlist:** Rejects any external symbol outside a minimal math/runtime allowlist (`libm`, `memcpy`, `memset`, etc.)—blocking `malloc`, OS syscalls, and hidden 3rd-party calls.
   - **Hard Size Cap:** Enforces a strict `.text + .rodata` ceiling (e.g., 128–256 KB) so lightweight utilities cannot bloat into mini-frameworks.
   - **Depth-1 Guarantee:** `Layer 3 Plugin → Leaf Lib` is always a dead end; editing a leaf library only rebuilds plugins that explicitly link it.

### 5.3 Self-Describing Binary Metadata (`PluginDescriptor` & `.ccc_meta`)
Every native plugin embeds a pre-`dlopen` `.ccc_meta` ELF section (containing magic, `host_abi_version`, `core_api_sha256`, `memory_tier`, `determinism_tier`, and `capabilities`) and exports exactly one C-ABI symbol: `const PluginDescriptor* plugin_describe(void)`. Scripted Lua plugins return the equivalent table from a top-level `describe()` function.

```c
typedef enum {
    PORT_IN,
    PORT_OUT,
    PORT_SERVICE_REQ,
    PORT_SERVICE_PROV
} PortDir;

typedef enum {
    MEM_HOST,
    MEM_DEVICE_VRAM,
    MEM_UNIFIED
} MemoryDomain;

typedef enum {
    MEM_STATIC_ONLY = 0, // Default: zero dynamic heap; snapshotable, RTOS & safety-tier eligible
    MEM_INIT_ONLY   = 1, // Opt-in: heap allowed only during init() (e.g., 3rd-party C++ libs)
    MEM_USES_HEAP   = 2  // Opt-in: unrestricted heap (lowest compliance tier, runtime-tracked)
} MemoryTier;

typedef enum {
    DET_DETERMINISTIC     = 0, // Default: zero OS clock/RNG/rogue threads; bit-for-bit replayable
    DET_NON_DETERMINISTIC = 1  // Opt-in: GPU neural nets, multi-threaded SDKs, hardware drivers
} DeterminismTier;

typedef struct {
    const char*  name;                // e.g., "left_cam", "filtered_points"
    PortDir      dir;
    MemoryDomain domain;
    const char*  contract_name;       // e.g., "point_cloud"
    const char*  contract_version;    // e.g., "v1"
    uint8_t      contract_sha256[32]; // Exact Layer 2 canonical AST hash
    size_t       element_size;        // Fixed-layout POD message size
    bool         optional;
} PortDescriptor;

typedef struct {
    uint32_t              host_abi_version;
    uint8_t               core_api_sha256[32];
    const char*           plugin_name;
    const PortDescriptor* ports;
    size_t                port_count;
    MemoryTier            memory_tier;
    DeterminismTier       determinism_tier;
    uint32_t              capabilities; // Bitflags: CAP_VULKAN_COMPUTE, CAP_RT_THREAD,
                                        // CAP_NETWORK, CAP_FILESYSTEM, CAP_DEVICE_IO,
                                        // CAP_WIRE_TAP, CAP_LARGE_BINARY
    size_t                state_arena_bytes;
    // Lifecycle & Tier-2 state hooks (optional for MEM_STATIC_ONLY arena plugins)
    bool (*init)(PluginHandle* out_self, const CoreApi* core, const ConfigView* cfg);
    void (*tick)(PluginHandle self, const CoreApi* core);
    void (*shutdown)(PluginHandle self, const CoreApi* core);
    bool (*save_state)(PluginHandle self, WriteBuffer* out);
    bool (*load_state)(PluginHandle self, const ReadBuffer* in);
} PluginDescriptor;

// The ONLY exported symbol in a Layer 3 .so / .dll
const PluginDescriptor* plugin_describe(void);
```

### 5.4 Scripted Layer 3 Plugins (Sandboxed Lua)
- Executed inside an isolated per-plugin `lua_State` with `require`, `dofile`, `io`, `os`, and `package` stripped from `_ENV`.
- Only explicitly wired Layer 2 contract bindings are injected into the plugin's environment.

### 5.5 Vulkan Compute Plugins (`.spv`)
- Compiled to SPIR-V using the exact `std430` struct layouts generated from Layer 2 IDL.
- Declared with `MEM_DEVICE_VRAM` ports and `CAP_VULKAN_COMPUTE`, wired seamlessly alongside CPU plugins in Layer 4.

---

## 6. Layer 4: Declarative System Wiring (Sandboxed Lua — Dual-Mode)

Layer 4 replaces imperative `main()` with a declarative Lua script that describes the execution topology, resource budgets, capability grants, version policies, and fault-tolerance rules.

### 6.1 Dual-Mode Execution (One Lua File, Two Backends)
Both execution modes consume the **exact same Layer 4 `.lua` topology** and **identical `MEM_STATIC_ONLY` Layer 3 plugin source code**:
1. **Non-RTOS Dynamic Mode (Required Default — Linux `PREEMPT_RT`, Simulation, CI Replay):**
   - Evaluated by Layer 1's embedded Lua VM at boot, then closed (`lua_close()`).
   - **Requires `dlopen(RTLD_LOCAL)`** on `.so` plugins—never collapsed into a monolithic static Linux binary—because dynamic loading is what delivers:
     - **Free symbol isolation** for conflicting 3rd-party C++ libraries (e.g., OpenCV v4 and v5 side-by-side) without `ld -r`/C++ exception/LTO friction.
     - **Zero-recompile topology & diagnostics** (swap sensors, attach loggers/fault-injectors/replayers in Lua without invoking a compiler).
     - **Live hot-reloading** (`dlclose` + `dlopen` in-place while preserving Layer 1 arenas and Vulkan VRAM).
     - **Sub-second dev iteration & small per-plugin OTA updates** (rebuild/push one 200 KB `.so` instead of a 300 MB monolith).
2. **RTOS Static Mode (MCU Firmware — FreeRTOS / Zephyr, or Safety-Certified Builds):**
   - Runs the exact same Layer 4 `.lua` file on the host at **build time** to code-generate `topology_generated.c` (`static uint8_t` SRAM arenas verified at link time, direct C vtable assignments, `xTaskCreateStatic` / `K_THREAD_DEFINE` tasks).
   - Drops `dlopen()` and the Lua VM from the target binary; accepts only `MEM_STATIC_ONLY`, zero-OS-syscall Layer 3 plugins, sealed via `ld -r` + `objcopy --keep-global-symbol=<plugin>_describe` to preserve hard symbol isolation.

### 6.2 Responsibilities
- **Thread & Queue Declaration:** Declares OS threads (with `SCHED_FIFO` priority, core affinity, and compliance policies such as `allow_heap = false`, `deterministic = true`) and Vulkan compute queues.
- **Node Instantiation & Attachment:** Instantiates Layer 3 plugins with typed configuration parameters, assigns each instance to a declared thread or GPU queue, sets memory budgets (`max_host_mb`, `max_vram_mb`), tick deadlines (`max_tick_ms`), and explicit capability grants (`CAP_DEVICE_IO`, `CAP_LARGE_BINARY`, etc.).
- **Port Wiring & Atomic Fallbacks:** Connects named ports (`wire(src.port("a"), dst.port("b"))`), including 1-to-N fan-out, Adapter plugins for rolling contract upgrades, and atomic fallback wires (`fallback = ...`) triggered by deadline misses or faults.
- **Version Sunset Policies:** Declares `deprecate(contract, version)` (boot warning) and `min_version(contract, version)` (hard boot error in CI/prod).
- **Testing, Replay, Shadow Mode & Diagnostics:**
  - Unit tests, integration tests, and offline/boundary replay runs are small Layer 4 `.lua` files wiring real plugins to mocks or `log_replayer.so`.
  - **Fault Injection:** Attach packet-drop, latency/jitter, or stream-freeze rules to any wire without touching Layer 3 code.
  - **Conditional Breakpoints:** Attach `break_if("<port>.<field> <op> <val>")` watchpoints to halt the virtual clock on exact conditions.
  - **Shadow Mode (Ghost Nodes):** Run a candidate plugin (`v2`) alongside the live plugin (`v1`) with identical inputs, an isolated arena, unplugged actuator outputs, and a diff node logging divergences.

### 6.3 Sandbox Guardrail
The Layer 4 `lua_State` exposes only pure math/table helpers and the declarative wiring DSL (`thread`, `gpu_queue`, `node`, `wire`, `deprecate`, `min_version`, `fault_inject`, `break_if`, `shadow`). `os`, `io`, and arbitrary runtime loops are stripped; the script must return a static topology table so Layer 4 cannot become a backdoor for business logic.

#### Example Layer 4 Topology
```lua
deprecate("imu", "v1")
min_version("robot_cmd", "v1")

local rt_ctrl  = thread("control_loop", { priority = 90, cpu = 2, allow_heap = false, deterministic = true })
local perc_thr = thread("perception",   { priority = 50, allow_heap = true })
local gpu_q    = gpu_queue("compute_0")

local front_lidar = node("lidar_driver.so", {
    thread = perc_thr,
    caps   = { "CAP_DEVICE_IO" },
    config = { device_id = 0 },
    budget = { max_host_mb = 32 },
})

local voxel_gpu = node("voxel_filter.spv", {
    queue  = gpu_q,
    budget = { max_vram_mb = 128 },
})

local slam = node("slam_node.so", {
    thread   = perc_thr,
    caps     = { "CAP_LARGE_BINARY" },
    budget   = { max_host_mb = 512 },
    deadline = { max_tick_ms = 20 },
})

local odom_fallback = node("wheel_odom.so", {
    thread = rt_ctrl,
    budget = { max_host_mb = 4 },
})

-- Layer 1 validates directions, (name, version, SHA-256), policies,
-- inserts host->device DMA staging, and wires atomic deadline fallback.
wire(front_lidar.port("raw_points"), voxel_gpu.port("in_points"))
wire(voxel_gpu.port("out_points"),   slam.port("cloud"))
wire(slam.port("pose"),              controller.port("pose"), {
    fallback = odom_fallback.port("pose"),
})
```

---

## 7. Mechanical Verification & Boot-Time Gatekeeping

Before spawning any node thread or executing `init()`, Layer 1 (and CI for `.a` Leaf Libraries and `.idl` immutability) runs a deterministic validation pipeline. Any failure aborts boot/CI with an exact diagnostic.

| Check Stage | What Is Verified | Failure Action |
| :--- | :--- | :--- |
| **0a. `ccc_idl` Lockfile (`contracts.lock`)** | Existing `*_vN.idl` files match `contracts.lock` `(name, version) → sha256`; in-place edits fail IDL compilation immediately | Fail build / CI |
| **0b. CI Leaf Lib (`.a`) Gate** | `deps=[]`, `UND` allowlist (minimal math/runtime only; no `malloc`/3rd-party), `.text + .rodata` ≤ 128–256 KB | Reject archive in CI |
| **1. Signature (Prod/CI)** | Ed25519 signature on `.so` / `.spv` issued by CI | Reject binary before `dlopen` |
| **2. Host ABI & `.ccc_meta`** | Valid magic, matching `host_abi_version` and `core_api_sha256` | Reject binary before `dlopen` |
| **3. Binary Size Cap** | `.text + .rodata` ≤ default cap (e.g., 4 MB) unless `CAP_LARGE_BINARY` granted in Layer 4 | Reject binary before `dlopen` |
| **4. ELF Exports (`.dynsym`)** | Only `plugin_describe` is exported (no leaked symbols) | Reject binary before `dlopen` |
| **5. ELF Dynamic Deps (`DT_NEEDED`)** | Only OS allowlist (e.g., `libc.so.6`, `libm.so.6`) | Reject binary before `dlopen` |
| **6. ELF Imports (`UND`)** | Ban `dlopen`/`dlsym`. Ban `malloc`/`calloc`/`realloc`/`free`/`operator new` unless `memory_tier != MEM_STATIC_ONLY`. Ban `clock_gettime`/`gettimeofday`/`rand`/`random` unless `determinism_tier == DET_NON_DETERMINISTIC`. Ban `socket`/`connect`/`shm_open`/`open`/`fopen`/`ioctl`/`pthread_create` unless matching capability is declared & granted. | Reject binary before `dlopen` |
| **7. Contract Allowlist & Versioning** | Every `(contract_name, contract_version, contract_sha256)` is in Layer 1's allowlist; no two plugins disagree on hash for the same `(name, version)`; `min_version` sunset rules satisfied | Abort boot (warn on `deprecate`) |
| **8. Topology & Policy Graph** | Port directions compatible; `(name, version, sha256)` match on every wire; all required ports wired; no illegal dependency cycles; hardware capabilities available; `CAP_DEVICE_IO` paths single-owner; no heap-using plugin on `allow_heap = false` threads; no `DET_NON_DETERMINISTIC` plugin on `deterministic = true` threads | Abort boot |
| **9. Runtime Confinement** | Lock RT arenas (`mlockall`), apply `SCHED_FIFO` + core affinity, attach per-thread `seccomp-bpf` filter (Linux), close Layer 4 `lua_State` | Kill offending thread on raw syscall |

---

## 8. Memory Compliance, Determinism, State Reloading & Redundancy

### 8.1 Memory Compliance Tiers
1. **`MEM_STATIC_ONLY` (Default — Safety-Critical, Control, Watchdogs, MCU RTOS)**
   - Zero dynamic heap (`malloc`/`new` banned by ELF `UND` check).
   - Uses only stack memory and pre-allocated Layer 1 arenas.
   - Eligible for `allow_heap = false` real-time threads, MCU RTOS static builds, NASA Power-of-10 / MISRA C++ / ISO 26262 workflows.
2. **`MEM_INIT_ONLY` (Opt-In — Perception, SLAM, 3rd-Party C++ Libs)**
   - Heap allocation permitted *only* during `plugin_init()`.
   - Once Layer 1 enters the running state, it sets `thread_local bool g_in_realtime_loop = true`; any `malloc`/`new` during `tick()` triggers an immediate violation log (and fails CI).
3. **`MEM_USES_HEAP` (Opt-In — Non-RT / General)**
   - Heap permitted at runtime, explicitly visible in `PluginDescriptor`, code reviews, and boot logs. Disallowed on safety-locked threads.

### 8.2 Determinism Tiers & Boundary Replay
1. **`DET_DETERMINISTIC` (Default):**
   - No OS clock calls, unseeded randomness, internal thread pools (`pthread_create`/OpenMP/TBB), or pointer-keyed hash-map iteration. Third-party libraries compiled single-threaded (e.g., `-DWITH_OPENMP=OFF`) using `CoreApi` RNG seeds qualify automatically.
   - Guarantees bit-for-bit identical replay under Layer 1's virtual clock and deterministic barrier scheduler on any machine (Linux CI, developer laptop, `gdb`).
2. **`DET_NON_DETERMINISTIC` (Opt-In):**
   - Required for GPU neural nets, multi-threaded vendor SDKs, or live hardware drivers.
   - **Boundary Replay:** Because Layer 1 records every port wire, Layer 4 replays the recorded *output ports* of `DET_NON_DETERMINISTIC` nodes directly into the 100% deterministic planning, state-estimation, and control subgraph.

### 8.3 Per-Plugin Memory Accounting & CI Soak Gates
- **Arena & VRAM Budgets:** Layer 1 tracks byte counters per host arena and Vulkan allocator against Layer 4 budgets (`max_host_mb`, `max_vram_mb`).
- **Heap Interposition (for `MEM_INIT_ONLY` / `MEM_USES_HEAP`):** Layer 1 interposes `malloc`/`free`/`calloc`/`realloc` (or uses per-heap arenas via `mimalloc`/`jemalloc`), attributing allocations via `thread_local uint32_t g_current_plugin_id`.
- **Two-Threshold Enforcement:** Soft warning at 80% budget (telemetry alert); hard ceiling triggers controlled node restart or atomic fallback before the OS OOM-killer terminates the process.
- **CI Soak Testing:** Replay logs at 10x–300x speed in CI; fail PRs if peak memory exceeds declared budget, if allocation slope indicates a leak, or if a `MEM_INIT_ONLY` plugin allocates during `tick()`.

### 8.4 Save/Load, State Snapshots, Instant Rewind, Hot-Reload & `.blackbox` Bundles
Save/load is a first-class Layer 1 primitive that unifies **instant rewind**, **live hot-reload**, **`.blackbox` crash reproduction**, and **redundant failover**:
- **Tier 1 — Automatic Zero-Serialization Save/Load (`MEM_STATIC_ONLY` Arena Plugins):**
  - Layer 1 allocates and owns each plugin's contiguous `(void* state_mem, size_t state_arena_bytes)` arena. Arena memory must contain no vtables, raw function pointers, or external heap pointers (use array indices and typed opaque handles; if internal arena pointers are ever needed across machines, pin base addresses with `mmap(..., MAP_FIXED_NOREPLACE)`).
  - **Save:** Raw `memcpy` / `fwrite(state_mem, state_arena_bytes)` plus current virtual-clock tick & queue state.
  - **Load / Instant Rewind:** Pause tick loop → `memcpy` saved arena bytes back into `state_mem` → restore virtual clock → resume. Ring-buffering periodic snapshots enables emulator-style rewind in simulation/replay (rewind N seconds, hot-reload a tweaked `.so`, play forward from that exact millisecond).
  - **Hot-Reload (Dynamic `dlopen` Mode):** Pause thread → `dlclose(old)` → `dlopen(new)` → pass identical `state_mem` pointer → resume. Zero serialization.
- **Tier 2 — Explicit Hook Save/Load (`MEM_INIT_ONLY` / `MEM_USES_HEAP` Plugins):**
  - Opt-in plugins implement `save_state(self, WriteBuffer* out)` and `load_state(self, const ReadBuffer* in)` in `PluginDescriptor`.
  - **Save/Load & Hot-Reload:** Pause thread → `old->save_state(&buf)` → `old->shutdown()` + `dlclose` → `dlopen` + `new->init()` + `new->load_state(&buf)` → resume. (Plugins that omit these hooks are explicitly flagged as non-snapshotable.)
- **Self-Contained `.blackbox` Crash Bundles:**
  - On segfault, deadline miss, or watchdog trip, Layer 1 writes a compact `.blackbox` file containing: the last full save-state snapshot (e.g., `t - 10s`), the last 10s of recorded port inputs, the Layer 4 Lua topology, and exact plugin SHA-256s—enabling single-file bit-for-bit crash reproduction via deterministic replay on any developer machine.
- **Vulkan State Survival:** Because Layer 1 owns `VkDevice`, VRAM arenas, and typed opaque handles, GPU buffers and textures persist automatically across CPU/GPU plugin reloads.

### 8.5 Two-Computer Redundancy & Online Failover
Contiguous `MEM_STATIC_ONLY` arenas + deterministic execution enable live failover across a redundant computer pair (`Primary A` and `Backup B`):
1. **Active-Active Lockstep (<1 ms Failover):**
   - Both computers boot the identical Layer 4 topology and receive identical sensor streams (Ethernet multicast, CAN-FD, or hardware splitter).
   - Deterministic execution keeps their Layer 1 arenas bit-for-bit identical; they exchange only a per-tick heartbeat + arena hash. Only `Primary A` drives actuators; if `A` fails, `B` takes over on the next tick.
2. **Active-Passive / Online Rejoin (Arena Streaming):**
   - Both machines map each plugin's arena at identical fixed virtual addresses (`mmap` with `MAP_FIXED_NOREPLACE`) so internal arena pointers remain valid across raw `memcpy`.
   - `Primary A` streams arena snapshots (or dirty 4 KB pages / LZ4 deltas) to `Backup B`. For online rejoin after a reboot, `A` sends one snapshot at tick $T$ plus recorded port inputs $[T, T+k]$; `B` loads the snapshot and fast-forwards via the deterministic replay engine to lock back in without stopping the robot.
3. **Hardware Split-Brain Prevention:**
   - Software over Ethernet cannot safely arbitrate split-brain alone. A dedicated hardware watchdog / safety relay (or small MCU) on the actuator bus requires a physical per-tick heartbeat pin toggle from `Primary A`; on missed heartbeat or power loss, hardware physically disconnects `A`'s actuator line and enables `B`'s.

---

## 9. Logging, Recording, X-Ray Telemetry & Shadow Mode

1. **Selective Logging (Typed Port Fan-Out):** Layer 4 fans out specific output ports to a normal Layer 3 logger plugin (`wire(lidar.out, slam.in)` and `wire(lidar.out, logger.in)`).
2. **Universal Recording (Layer 1 Wire-Tap):** To avoid a monolithic Recorder plugin that imports every Layer 2 contract, Layer 1 exposes a privileged `CAP_WIRE_TAP` capability granted in Layer 4. Layer 1 streams `(port_name, timestamp, contract_sha256, const void* raw_bytes, size_t len)` directly from its queues to the Recorder.
3. **Zero-Serialization POD Logs (MCAP-Style):** At boot, the Recorder writes the IDL schema and `contract_sha256` once into the log file header. At runtime, recording is a pure `memcpy` of fixed-layout POD bytes to a buffered disk writer—zero JSON or reflection overhead on the robot.
4. **Zero-Code "X-Ray" Live Telemetry:** Layer 1 streams per-node CPU/GPU frame times, queue backpressure, arena high-water marks, and IDL-decoded live port values to a lightweight visualizer with zero instrumentation in Layer 3.
5. **Live Shadow Mode (Ghost Nodes):** Layer 4 wires a candidate plugin (`v2`) in parallel with the live plugin (`v1`) on real hardware—identical sensor inputs, isolated arena, unplugged actuator outputs, and a diff node logging divergences above threshold.
6. **Live & Deterministic Replay Parity:**
   - **Offline Tools:** Python, Jupyter, Rust, or web visualizers decode logs directly from embedded IDL schemas without C++ or Layer 1.
   - **Live & CI Analyzers:** A Layer 3 analyzer plugin (drift detector, safety watchdog, metrics) runs the exact same compiled `.so` live on the robot (`lidar_driver.so → analyzer.so`) or offline in CI at 300x speed (`log_replayer.so → analyzer.so`) simply by swapping the Layer 4 Lua file.

---

## 10. Resolved Decisions, Open Design Items & Ecosystem Rollout

### Resolved Architectural Decisions
- **Custom Layer 2 IDL:** Confirmed (implemented in `tools/ccc_idl`, zero external deps, canonical AST SHA-256).
- **Target OS & RTOS Strategy:** Linux `PREEMPT_RT` (dynamic `.so` + `dlopen`) as the primary Layer 1 host, with Dual-Mode Layer 4 static C codegen + `ld -r`/`objcopy` symbol isolation for FreeRTOS/Zephyr MCU firmware.
- **Runtime Fault-Tolerance:** Layer 4 supports declarative deadline monitoring and atomic fallback wire switching (not strictly static-only error handling).

### Remaining Open Design Decisions
1. **Layer 1 Implementation Language (Long-Term):** Current prototype is C++20/C11; evaluate whether to stay in C++20 or migrate Layer 1 to Zig for cross-compilation and native SPIR-V tooling.
2. **Layer 1.5 Primitive Types:** Finalize the exact list of built-in frozen POD primitives in the IDL (e.g., `TimestampNs`, `Vec3f`, `Quatf`, `Transform3D`) to avoid repetitive boilerplate across flat Layer 2 contracts.
3. **Windows PE Gatekeeper Support:** Whether to defer Windows PE Import Table / MSVC `/EXPORT` verification until Linux `PREEMPT_RT` + MCU RTOS static mode are complete.
4. **Dynamic Mode Transitions (Beyond Fallbacks):** Whether Layer 4 should also support general state-triggered topology mode swaps (e.g., `Navigation` ↔ `Docking`) beyond atomic fault fallbacks.

### Ecosystem & Rollout Strategy
Because Layer 1 acts as an automated mechanical gatekeeper, Layer 3 plugins are cheap and disposable—while **Layer 2 contracts are durable**:
1. **Build One Complete Vertical Slice First:** Wire one end-to-end closed loop (e.g., 2D simulated robot: mock LiDAR → localizer → controller → live X-ray telemetry viewer) to surface `CoreApi` and IDL ergonomics issues before writing many standalone plugins.
2. **Wrap Heavy Math, Rapidly Build Glue & Tooling:** Wrap battle-tested open-source libraries for complex numerical/perception algorithms (in `CAP_LARGE_BINARY` Service Plugins), and rapidly build mocks, fault injectors, `v1 → v2` adapters, and visualizers.
3. **Keep Layer 2 Contracts Small & Flat:** Invest slow, deliberate design in Layer 2 POD contracts; treat Layer 3 implementations as disposable and easily replaceable.
