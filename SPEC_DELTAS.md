# Specification Deltas & Prototype Gap Analysis (Rev 1 → Rev 2)

**Source Conversation:** [Gemini Share (Turns 44–67)](https://share.gemini.google/uJkrqbwFPF1r)  
**Updated Spec:** [SPEC.md](file:///home/aaron-ma/ccc/SPEC.md)  
**Scope:** Documentation & spec delta only — **no code changes applied yet.**

---

## 1. Summary of New Architectural Requirements (Spec Deltas)

| ID | Area | Delta Added in Rev 2 | Spec Section |
| :--- | :--- | :--- | :--- |
| **D1** | **Layer 2 Contracts & Versioning** | Versioned IDL identifiers (`Type_v1` in C, `ns::v1::Type` in C++), file-level alias convention, stateless Adapter plugins (`v1 → v2`), batch-oriented interface rule, and `(contract_name, contract_version)` metadata alongside `contract_sha256`. | §4.1, §4.2 |
| **D2** | **Core-Baked Versioning & Host ABI Gate** | `contracts.lock` enforced directly by `ccc_idl` (no in-place edits), `CCC_CONTRACT(name, vN)` macro for atomic `PortDescriptor` metadata, compiled-in `(name, version, sha256)` allowlist in Layer 1 & RTOS codegen, Layer 4 `deprecate()`/`min_version()`, and `core_api_hash.h` baked into `.ccc_meta`. | §3.1, §4.1, §5.3, §6.2, §7 |
| **D3** | **Binary Size Cap & Heavy Service Plugins** | Layer 1 ELF gatekeeper enforces `.text + .rodata` ceiling (default ~4 MB) unless `CAP_LARGE_BINARY` is granted in Layer 4; heavy libs (OpenCV/PCL/ONNX) isolated into single Service Plugins; `-ffunction-sections -fdata-sections -Wl,--gc-sections` + `strip`/`.debug` required in build macros. | §3.1, §5.1, §7 |
| **D4** | **Leaf Library Tier (`.a`)** | Depth-1 zero-dependency static utility tier via locked `define_leaf_lib` macro (`deps=[]`, restricted includes, `-fPIC -fvisibility=hidden`) + CI `.a` archive gatekeeper (`UND` allowlist, no `malloc`, 128–256 KB `.text + .rodata` cap). | §2, §5.2, §7 |
| **D5** | **Determinism Tiers & Virtual-Clock Replay** | `DeterminismTier` (`DET_DETERMINISTIC` default vs. `DET_NON_DETERMINISTIC` opt-in); ELF `UND` blocklist for `clock_gettime`/`gettimeofday`/`rand`/`random`; seeded RNG in `CoreApi`; deterministic virtual-clock + barrier replay scheduler (up to 300x CI speed); Boundary Replay around non-deterministic nodes. | §3.1, §5.3, §7, §8.2 |
| **D6** | **Dual-Mode Layer 4 (Linux `PREEMPT_RT` + MCU RTOS)** | Linux `PREEMPT_RT` setup (`isolcpus`, `mlockall`, `SCHED_FIFO`) for dynamic `.so` mode; build-time Lua → `topology_generated.c` static codegen for FreeRTOS/Zephyr; `ld -r` + `objcopy --keep-global-symbol=<plugin>_describe` for static symbol isolation without `dlopen()`. | §3.1, §5.1, §6.1, §10 |
| **D7** | **Deadline Watchdogs & Atomic Fallbacks** | Layer 4 per-node `deadline = { max_tick_ms = ... }` and `wire(..., { fallback = ... })`; Layer 1 atomically flips port routing to fallback plugin on deadline miss, OOM, or fault. | §3.1, §6.2 |
| **D8** | **X-Ray Telemetry, Fault Injection & Breakpoints** | Zero-code Layer 1 live telemetry (frame times, queue backpressure, arena high-water marks, IDL-decoded port values); Layer 4 wire-level fault injection (drop/jitter/freeze) and `break_if(...)` virtual-clock conditional breakpoints. | §3.1, §6.2, §9 |
| **D9** | **Save States, Shadow Mode & `.blackbox` Bundles** | Ring-buffered `memcpy` arena save states for instant rewind + hot-reload; Live Shadow Mode (parallel ghost node with isolated arena & diffing); single-file `.blackbox` crash bundles (snapshot + 10s inputs + topology + plugin hashes). | §6.2, §8.4, §9 |
| **D10** | **Two-Computer Redundancy & Online Failover** | Active-Active Lockstep (<1 ms failover via deterministic execution + tick heartbeat/arena hash), Active-Passive / Online Rejoin via `mmap(MAP_FIXED_NOREPLACE)` arena streaming + replay catch-up, and hardware watchdog/relay for split-brain prevention. | §3.1, §8.5 |
| **D11** | **Ecosystem & Rollout Direction** | Vertical-slice-first implementation (one complete closed-loop 2D sim robot before broad plugin library); durable flat Layer 2 contracts + disposable Layer 3 plugins. | §10 |

---

## 2. Concrete Deltas Against Current Prototype

Mapping the new Rev 2 requirements to the existing prototype codebase (for future implementation planning):

### 2.1 `include/ccc/core_api.h`
- **Current:** Has `CCC_ABI_VERSION`, `CccMemoryTier`, `CccCapabilityFlags` (up to `CCC_CAP_WIRE_TAP`), `CccPluginElfMeta`, `CccPortDescriptor` (no `contract_name`/`contract_version`), `CccCoreApi` (has `now_ns`, no deterministic RNG), `CccPluginDescriptor` (no `core_api_sha256`, no `determinism_tier`, no `save_state`/`load_state`).
- **Delta Needed:**
  - Add `CCC_CAP_LARGE_BINARY = 1u << 6` to `CccCapabilityFlags`.
  - Add `CccDeterminismTier` (`CCC_DET_DETERMINISTIC = 0`, `CCC_DET_NON_DETERMINISTIC = 1`).
  - Add `core_api_sha256[32]` and `determinism_tier` to `CccPluginElfMeta` and `CccPluginDescriptor`.
  - Add `contract_name` and `contract_version` to `CccPortDescriptor`.
  - Add deterministic seeded RNG function(s) (e.g., `rand_u64(void* host_ctx)`) to `CccCoreApi`.
  - Add optional `save_state` / `load_state` hooks to `CccPluginDescriptor`.

### 2.2 `tools/ccc_idl/main.cpp` & `contracts/*.idl`
- **Current:** Parses flat structs/interfaces, bans `import`/`void*`/`[]u8`, emits C99 header + `CONTRACT_SHA256` + `approved_contracts.h`.
- **Delta Needed:**
  - Add explicit contract version declaration in IDL syntax (e.g., `contract point_cloud @ v1;`) and emit `<NAME>_V<N>_NAME`, `<NAME>_V<N>_VERSION`, `CCC_CONTRACT(<name>, v<N>)` descriptor macro, and version-suffixed C identifiers (`Point3D_v1`) + optional C++ versioned namespace wrappers (`point_cloud::v1::Point3D`).
  - Include `(name, version, sha256)` tuples in `approved_contracts.h`.
  - Add `contracts.lock` verification directly inside `ccc_idl` to reject in-place edits to existing `*_vN.idl` files at compile time.
  - Generate `core_api_hash.h` (hash of `core_api.h`) at build time for both Layer 1 and `CCC_ELF_META(...)`.

### 2.3 `runtime/elf_verifier.hpp` & `runtime/elf_verifier.cpp`
- **Current:** Checks `.ccc_meta`, single exported symbol (`plugin_describe`), `DT_NEEDED` allowlist, and `UND` bans (`dlopen`, heap for `MEM_STATIC_ONLY`, network/fs/device/thread syscalls without caps).
- **Delta Needed:**
  - Verify `core_api_sha256` in `.ccc_meta` matches Layer 1's compiled-in hash.
  - Sum `.text` + `.rodata` section sizes and reject binaries exceeding default cap (e.g., 4 MB) unless `CCC_CAP_LARGE_BINARY` is declared & granted in Layer 4.
  - Add determinism `UND` checks: reject `clock_gettime`, `gettimeofday`, `time`, `rand`, `srand`, `random` when `determinism_tier == CCC_DET_DETERMINISTIC`.
  - Add companion CLI/CI checker for Leaf Library `.a` archives (`.o` `UND` allowlist + 128–256 KB size cap).

### 2.4 `cmake/ccc.cmake` & `CMakeLists.txt`
- **Current:** Defines `ccc_add_contract` and `ccc_add_plugin` with hidden visibility and export map.
- **Delta Needed:**
  - Add `-ffunction-sections -fdata-sections` and `-Wl,--gc-sections` + `-Wl,--exclude-libs,ALL` to `ccc_add_plugin`.
  - Add locked `ccc_add_leaf_lib` macro (no `DEPS` arg, restricted include paths, `-fPIC -fvisibility=hidden -ffunction-sections -fdata-sections`, wired to `.a` CI gatekeeper).
  - Add optional static RTOS target mode (`ld -r` + `objcopy --keep-global-symbol=<plugin>_describe`) when cross-compiling for MCU targets.

### 2.5 `runtime/lua_wiring.*` & `runtime/engine.*` (Prioritized Around Core Pillars)
- **Current:** Evaluates sandboxed Layer 4 Lua at boot, loads `.so` plugins via `dlopen`, validates topology/hashes/thread policies, runs live threads with `now_ns`.
- **Delta Needed (Phased — prioritizing Deterministic Replay, Save/Load, and Dual-Mode RTOS + `dlopen`):**
  - **Phase 1 — Deterministic Replay & Save/Load Foundations:**
    - Enforce `DET_DETERMINISTIC` (`UND` ban on OS clock/RNG) and add seeded RNG (`rand_u64`) to `CccCoreApi`.
    - Implement **Virtual-Clock + Deterministic Barrier Replay Scheduler** (runs on standard Linux/CI with zero OS thread races; supports Boundary Replay of recorded output ports around `DET_NON_DETERMINISTIC` nodes).
    - Implement **Layer 1 Save/Load**: Tier-1 contiguous `MEM_STATIC_ONLY` arena `memcpy` snapshot/restore + ring-buffered instant rewind, and Tier-2 `save_state`/`load_state` hooks + in-place `dlopen` hot-reload.
    - Enforce `(contract_name, contract_version) → sha256` immutability, `core_api_sha256`, binary size cap (`CAP_LARGE_BINARY`), and `deprecate()`/`min_version()` policies.
  - **Phase 2 — Dual-Mode RTOS + Non-RTOS (`dlopen`) Parity:**
    - Keep **Dynamic Mode (`dlopen(RTLD_LOCAL)`)** as the primary Linux `PREEMPT_RT` backend (add `mlockall`, `SCHED_FIFO`, core affinity, and live hot-reload).
    - Add **Static RTOS Mode** backend: build-time Lua evaluator that codegens `topology_generated.c` (`static uint8_t` SRAM arenas, direct C vtable wiring, FreeRTOS/Zephyr static tasks) + `ld -r`/`objcopy` symbol-isolation build macro for `MEM_STATIC_ONLY` zero-syscall plugins.
    - Add `ccc_add_leaf_lib` macro + `.a` CI gatekeeper.
  - **Phase 3 — Fault Tolerance, Diagnostics & Redundancy:**
    - Add `deadline = { max_tick_ms }` + `wire(..., { fallback = ... })` atomic switching, `fault_inject()`, `shadow()`, `break_if()` conditional breakpoints, `.blackbox` crash bundles (save-state + 10s inputs + topology + hashes), X-ray telemetry stream, and `MAP_FIXED_NOREPLACE` arena streaming for two-computer failover.
