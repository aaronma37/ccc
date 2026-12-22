# Core Library Test & Example Checklist

**Goal:** Every core feature is verified by a self-contained test that also serves as a clean, runnable example.  
**Constraint:** Keep the Layer 1 core lightweight — optional diagnostics/redundancy features live in compile-time optional modules or privileged `CAP_WIRE_TAP` Layer 3 plugins.  
**References:** [SPEC.md](file:///home/aaron-ma/ccc/SPEC.md) · [SPEC_DELTAS.md](file:///home/aaron-ma/ccc/SPEC_DELTAS.md) · [tests/run_tests.sh](file:///home/aaron-ma/ccc/tests/run_tests.sh)

---

## 1. Baseline 4-Layer Gatekeeper & Pipeline
- [x] **IDL guardrails:** Reject cross-contract `import`, `void*`, and raw `[]u8` (`tests/bad_contracts/*.idl`)
- [x] **ELF gatekeeper:** Reject leaked symbols, undeclared heap, `dlopen`, and undeclared network calls (`tests/bad_plugins/*.c`)
- [x] **Layer 4 sandbox & thread policies:** Block `os.execute`, block `MEM_USES_HEAP` on `allow_heap = false`, block cross-thread sync service wires (`tests/bad_systems/*.lua`)
- [x] **LuaLS stub generation:** `--gen-lua-stubs` emits IDE definitions from compiled `.so` binaries
- [x] **Live 4-layer pipeline example:** `lidar_sim` → `voxel_filter` (+ `intensity_filter_svc`) → `logger_sink` (`systems/demo.lua`)

---

## 2. Lightweight Core, Size Caps & Leaf Libraries
- [x] **Core footprint check:** Stripped `ccc_host` verified at **~556 KB** (< 2 MB budget); `ccc_idl` builds with zero external dependencies
- [x] **Generated contract cleanliness:** Generated `point_cloud.h`, `imu_v1.h`, `imu_v2.h` include *only* `<stdint.h>`, `<stddef.h>`, `<stdbool.h>` and compile under strict `-std=c99 -Wall -Wextra -Werror`
- [x] **Plugin `.text + .rodata` size cap:** Oversized plugin rejected pre-`dlopen` by default, and accepted when granted `CAP_LARGE_BINARY` in Layer 4 (`examples/heavy_service/heavy_svc.lua`)
- [x] **Dead-code stripping check:** `-ffunction-sections -fdata-sections -Wl,--gc-sections` + `-Wl,--exclude-libs,ALL` active across all Layer 3 plugins (`cmake/ccc.cmake`)
- [x] **Leaf Library (`.a`) example & CI gate:** `examples/leaf_math/` passes `--verify-leaf` (271 bytes); `tests/bad_leaf_libs/uses_malloc.c` and `oversized.c` (>256 KB) rejected

---

## 3. Core-Baked Versioning & Host ABI
- [x] **`contracts.lock` immutability:** Editing `contracts/imu_v1.idl` in place fails `ccc_idl --lock contracts/contracts.lock` immediately
- [x] **Atomic `CCC_CONTRACT` (`<CONTRACT>_V<N>_CONTRACT_REF`) macro:** All plugins bind ports atomically via generated contract refs (`examples/versioning/*.cpp`, `plugins/*/*.cpp`)
- [x] **Host ABI (`core_api_sha256`) rejection:** `tests/bad_plugins/stale_abi.c` rejected pre-`dlopen` on `.ccc_meta` CoreApi hash mismatch
- [x] **Coexisting `v1` and `v2` on the same thread:** `examples/versioning/coexist.lua` runs `Imu@v1` and `Imu@v2` side-by-side with zero collision
- [x] **Stateless Adapter plugin (`v1 → v2`):** `examples/versioning/imu_v1_to_v2.cpp` + `adapter.lua` includes both `imu_v1.h` and `imu_v2.h` in one TU (zero ODR issues)
- [x] **Silent mutation detection:** Layer 1 boot-time `(name, version) → sha256` cross-plugin check + compiled-in `approved_contracts.h` verification
- [x] **Deprecation & sunset policies:** `deprecate("Imu", "v1")` logs `[DEPRECATION WARN]` (`adapter.lua`); `min_version("Imu", "v2")` aborts boot (`examples/versioning/sunset.lua`)

---

## 4. Deterministic Replay & Virtual Time
- [x] **Determinism ELF `UND` enforcement:** `tests/bad_plugins/nondet_clock.c` rejected pre-`dlopen` for importing `rand` under `DET_DETERMINISTIC`
- [x] **Thread determinism policy:** `tests/bad_systems/nondet_on_det_thread.lua` rejects `DET_NON_DETERMINISTIC` plugin on `deterministic = true` thread
- [x] **Bit-for-bit virtual-clock replay example:** `examples/replay/sim_loop.lua` replayed twice with `--replay --seed 42` produces bit-for-bit identical output
- [x] **Boundary Replay example:** `examples/replay/boundary_replay.lua` records `noisy_sensor` (`DET_NON_DETERMINISTIC`) and replays its recorded output port directly into `det_controller` with bit-for-bit identical results

---

## 5. Save/Load, Instant Rewind & Hot-Reload
- [x] **Tier-1 automatic save/load (`MEM_STATIC_ONLY`):** `examples/save_load/arena_state.lua` saves tick-5 arena snapshot, reloads it, and matches ticks 6–10 bit-for-bit
- [x] **Ring-buffered instant rewind + live `dlopen` hot-reload:** `--rewind 5 2` restores tick-3 arena state; `--hot-reload integ integrator_v2.so 4` swaps gain `1 → 10` in-place preserving exact arena state (`total 3 → 13`, zero serialization)
- [x] **Tier-2 hook save/load (`MEM_USES_HEAP`):** `examples/save_load/heap_hooks.lua` (`heap_counter.cpp`) saves/restores `std::vector` state via `save_state`/`load_state` hooks bit-for-bit
- [x] **`.blackbox` crash bundle round-trip:** Single-file `CCCB` v1 `.blackbox` writer (`runtime/blackbox.cpp`: base snapshot + last N ticks of inputs + embedded Lua topology + plugin SHA-256 manifest + async-signal-safe `SIGSEGV`/`SIGABRT`/`SIGFPE`/`SIGBUS` crash handler) + offline `--replay-blackbox` command (`examples/blackbox/crash_demo.lua`)

---

## 6. Dual-Mode Execution: Non-RTOS (`dlopen`) + RTOS Static Mode
- [x] **Non-RTOS Dynamic Mode (`dlopen`) symbol isolation:** `examples/isolation/conflict.lua` loads `iso_a.so` and `iso_b.so` (both statically linking conflicting `conflicting_magic_value()`) via `dlopen(RTLD_LOCAL)` → prints `111` and `222` with zero collision
- [x] **Linux `PREEMPT_RT` boot hooks:** Optional `SCHED_FIFO` / `pthread_setaffinity_np` / `mlockall` application in `Engine::run()` (`--rt`) with graceful fallback when unprivileged (`examples/realtime/rt_pipeline.lua`)
- [x] **RTOS Static Mode (`topology_generated.c`):** Exact same `examples/isolation/conflict.lua` compiled via `--emit-rtos-c`:
  - [x] Emits standalone C99 `topology_generated.c` (`static uint8_t` arenas, direct C vtable wiring, zero `dlopen`, zero Lua VM — verified by `ldd` and `nm -u`)
  - [x] Seals `iso_a_sealed.o` and `iso_b_sealed.o` via `ld -r --force-group-allocation` + `objcopy --keep-global-symbol=<plugin>_describe` — links and runs with zero duplicate symbol errors despite conflicting static libs
  - [x] Produces **bit-for-bit identical** stdout to the Linux `dlopen` `--replay` run

---

## 7. Fault Tolerance, Diagnostics & Redundancy (Optional Modules / `CAP_WIRE_TAP`)
- [x] **Deadline watchdog & atomic fallback wire:** `examples/fault_tolerance/deadline_fallback.lua` stalls `slow_primary` on tick 3, trips `[WATCHDOG]`, and atomically switches downstream to `fast_fallback` (`az=1.00 → 99.00`)
- [x] **Wire-level fault injection:** `examples/fault_tolerance/fault_inject.lua` (`drop_every = 2`) drops 3/6 packets with zero Layer 3 code changes
- [x] **Privileged `CAP_WIRE_TAP` recorder:** `examples/diagnostics/wire_tap.lua` (`wire_tap_rec.cpp`) captures all 5 packets with zero Layer 2 contract imports
- [x] **Conditional wire breakpoint (`break_if`):** Freeze virtual clock on POD field predicate (schema-resolved or explicit offset/type) and dump frozen port/arena state (`examples/diagnostics/break_if.lua`)
- [x] **Live Shadow Mode (Ghost Node):** Parallel `v1` (live) + `v2` (`shadow = true`, isolated arena, hardware/IO caps forbidden, unplugged actuator output) + diff node (`examples/shadow_mode/shadow_mode.lua`)
- [ ] **Two-process arena failover simulation:** `mmap(MAP_FIXED_NOREPLACE)` arena pinning + snapshot stream + replay catch-up across two host processes

---

## 8. Production Hardening Roadmap (Core SDK Todo)
- [x] **Lock-free zero-alloc SPSC queues:** Replaced `std::mutex` + `std::deque<std::vector<uint8_t>>` in `runtime/engine.cpp` with pre-allocated contiguous `SpscRingQueue` ring buffers (cache-line aligned `std::atomic` head/tail, dedicated fallback SPSC queue, zero heap on hot path, `mlockall`-ready)
- [x] **Runtime memory & syscall confinement:** (`runtime/confinement.hpp`, `runtime/confinement.cpp`, `examples/confinement/`)
  - [x] `MEM_INIT_ONLY` tick-time allocation trap (`thread_local tl_in_tick`) + per-plugin `max_host_mb` soft (80%) / hard (100%) accounting via glibc allocator interposition
  - [x] Optional per-thread `seccomp-bpf` filter (`--seccomp`) matching Layer 4 `granted_caps` (verified blocking raw `SYS_socket` with `EPERM`)
  - [x] Optional Ed25519 CI signature verification pre-`dlopen` (`--sign-plugin`, `--verify-sig-key`)
- [x] **Self-describing `.ccclg` log header (zero POD overhead):** `ccc_idl --allowlist` embeds canonical IDL schema text; `write_pod_log` writes schemas + stream map **once in `.ccclg` v2 header** with pure raw `memcpy` runtime packets; `tools/ccclg_decode.py` decodes offline with zero external Python deps
- [x] **Real vertical slice & real MCU RTOS target:**
  - [x] End-to-end 2D simulated robot loop (`examples/robot_service/`: functional interfaces `ISensor2D` / `IWaypointController` / `IMotorActuator` / `ITelemetrySink` + auto-generated `robot_state_tx` → `robot_state_rx` bridge via `ccc_add_async_bridge`) exercising Layer 1.5 built-in POD primitives (`include/ccc/primitives.h`: `TimestampNs`, `Vec3f`, `Quatf`)
  - [x] Real FreeRTOS (`--rtos-target freertos` → `xTaskCreateStatic`) and Zephyr (`--rtos-target zephyr` → `K_THREAD_DEFINE`) static task generation + target builds (`examples/rtos_targets/`) consuming `ld -r`/`objcopy` sealed plugins, matching Linux `dlopen` bit-for-bit
- [x] **Standalone Core SDK packaging (`find_package(ccc)`):** Installs/exports `ccc::ccc_host`, `ccc::ccc_idl`, `ccc::sdk`, `include/ccc/`, `core_api_hash.h`, and `cmake/ccc.cmake` + `--contracts-lock` support; verified out-of-tree via `examples/external_pkg/`

---

## 9. Future Functional-Bridge & Ergonomics Todos
- [x] **Single-method push async bridge codegen:** `ccc_idl --emit-bridge-tx/--emit-bridge-rx` + `ccc_add_async_bridge()` auto-generates zero-overhead `*_tx`/`*_rx` SPSC bridge plugins from push interfaces (e.g., `RobotState::ITelemetrySink`, `PointCloud::IPointCloudSink`)
- [x] **Functional-interface-first vocabulary & same-thread queue guardrail:**
  - [x] Promoted `ccc::interfaces(...)` / `ccc::provides(...)` / `ccc::uses(...)` / `ccc::InterfaceRef` (`ctx.provide` / `ctx.use`) as the primary C++ authoring API in `include/ccc/plugin_cpp.hpp`, moved raw SPSC queues under `ccc::transport::` (`in_slot`/`out_slot`, `Sender::push`/`Receiver::try_pop`), and added `.provides`/`.uses`/`.slot` aliases in Layer 4 Lua
  - [x] Enforced same-thread `CCC_PORT_OUT -> CCC_PORT_IN` queue rejection in `runtime/engine.cpp` unless justified by `fallback`, `fault_inject`, `CAP_WIRE_TAP`, or explicit `{ allow_same_thread = true }` (`tests/bad_systems/same_thread_queue.lua`)
  - [x] Added zero-cost `ccc_idl`-generated C++ `<Interface>Client` wrappers + ADL `ccc_bind_vtable` provider bindings (`ctx.use<ClientT>` / `ctx.provide<Vtable>(name, this)`) with zero extra headers or compile-time overhead
- [x] **Multi-method push async bridge codegen:** Generates a tagged-union POD `CccBridgeEnvelope` + `switch` dispatch in `*_tx`/`*_rx` for contracts whose `interface` exposes multiple push methods (`contracts/robot_cmd.idl`, `examples/bridges/multi_push_bridge.lua`)
- [x] **Latest-snapshot pull bridge codegen (`mut` out-params):** Auto-generates a latest-value `*_tx`/`*_rx` cache bridge (`overwrite_oldest` SPSC) for pull interfaces like `ISensor2D::sample(out_scan: mut Scan2D)` so a background sensor thread feeds a real-time control thread without blocking RPC (`examples/bridges/pull_bridge.lua`)
- [x] **Optional Layer 4 Lua sugar for bridged wires:** `wire_async(provider.provides("api"), consumer.uses("req"), { bridge = "robot_cmd", mode = "push"|"pull", queue_depth = 16 })` in `runtime/lua_wiring.cpp` automatically instantiates and wires the generated `tx`/`rx` pair on the respective threads
- [x] **Upgrade legacy `plugins/` & `systems/demo.lua` to functional-interface-first standard:**
  - [x] Added `PointCloud @ v2` (`contracts/point_cloud_v2.idl` + `IPointCloudSink`, locked in `contracts/contracts.lock`) and converted `plugins/voxel_filter/voxel_filter.cpp` and `plugins/logger_sink/logger_sink.cpp` to passive functional services (zero raw `InPort`/`OutPort` polling in domain logic)
  - [x] Updated `plugins/lidar_sim/lidar_sim.cpp` to invoke `voxel_filter` directly via `IPointCloudSink` functional interface on `sensor_rt` (eliminating same-thread `PORT_OUT -> PORT_IN` queue)
  - [x] Used auto-generated `ccc_add_async_bridge(point_cloud_v2 ... INTERFACE IPointCloudSink)` `point_cloud_v2_tx`/`point_cloud_v2_rx` plugins at the `sensor_rt` → `diagnostics` thread hop in `systems/demo.lua` (keeping `tests/bad_systems/heap_on_rt_thread.lua` and `cross_thread_service.lua` intact)

---

## 10. Pre-Production Hardening & Ecosystem Todos

### Tier 1 — Real-Time & Field Safety (Linux + Hardware Bring-Up)
- [x] **Drift-free `PREEMPT_RT` scheduling (`runtime/engine.cpp`):** Apply `pthread_setschedparam(SCHED_FIFO)`, `pthread_setaffinity_np(cpu)`, `mlockall(MCL_CURRENT | MCL_FUTURE)` (graceful fallback when unprivileged — see §6), and switch periodic loops from relative `sleep_for` to `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, ...)` (`examples/realtime/rt_pipeline.lua`)
- [x] **Lock-free RT logging:** Replaced `std::mutex g_log_mu` + `std::cout` on RT worker threads (`ctx.info()`, `[WATCHDOG]`, `[RT]`, `[SECCOMP]`) with per-thread lock-free `RtLogRing` buffers drained by a low-priority background `RtLogWriter` thread
- [x] **Queue overflow policies & runtime health metrics:**
  - [x] Support explicit SPSC overflow policies (`drop_newest` vs wait-free slot-exchanging `overwrite_oldest` / latest-frame semantics) in Layer 4 `wire(...)` options (`examples/realtime/overflow_drop.lua`, `overflow_latest.lua`)
  - [x] Track zero-alloc atomic counters for per-wire drops/pushes, per-node WCET / jitter (min/max/p99), thread overruns, and continuous deadline-miss reporting (`--metrics`)
- [x] **Deterministic ordered safe shutdown:** Replaced uncoordinated `g_stop_requested` thread exits with topological wave-based shutdown (stop producers → drain downstream queues/bridges → flush RT log rings → reverse-topological node `shutdown()`)
- [x] **`.blackbox` async-signal-safe crash bundle:** Double-buffered pre-allocated crash staging (`open`/`write`/`close`/`_exit` on `SIGSEGV`/`SIGABRT`/`SIGFPE`/`SIGBUS`) + watchdog/manual dump + `--replay-blackbox` with plugin SHA-256 verification and ASLR-safe Tier-1 handle relocation (`examples/blackbox/`)
- [ ] **Two-process fault containment:** Optional two-process isolation for untrusted/heavy ML plugins (see §7)
- [ ] **`aarch64` & real MCU cross-compile CI:**
  - [ ] Verify `elf_verifier.cpp` (`EM_AARCH64`) and `confinement.cpp` (`AUDIT_ARCH_AARCH64` + `aarch64` syscall table) on Linux `aarch64`
  - [ ] Add real `arm-none-eabi-gcc` FreeRTOS / Zephyr cross-compilation checks in CI

### Tier 2 — Ecosystem, Language Bindings & Security Verification
- [x] **Event-driven / blocking I/O threads (`hz = 0`):** Added per-worker Linux `eventfd` wakeup (`CccCoreApi::get_stop_fd` / `ctx.stop_fd()`) signaled on wave-ordered shutdown so non-periodic `hz = 0` driver threads block cleanly in `poll()`/`epoll_wait()` and push frames into auto-generated `*_tx` async bridges with zero busy-spinning (`examples/event_io/udp_event_demo.lua`)
- [ ] **Multi-language `ccc_idl` bindings:** Add `--lang rust` (`#![no_std]` `#[repr(C)]` + safe `trait`/client) and `--lang zig` (`extern struct` + `comptime` vtable binding), plus optional Layer 3 scripting host plugin for non-RT prototyping
- [x] **Sanitizer & fuzzing CI:** Added `-DCCC_SANITIZER=none|asan|tsan` in `CMakeLists.txt`, lock-free SPSC concurrency stress test (`tests/test_lockfree_stress.cpp` — 200k frames `DropNewest` + `OverwriteOldest` verified zero-race under TSan & ASan/UBSan), full host ASan/UBSan + TSan live threaded runs, and `libFuzzer` targets for `elf_verifier.cpp` (`tests/fuzz/fuzz_elf_verifier.cpp` — hardened bounds/NUL/alignment checks) and `ccc_idl` (`tests/fuzz/fuzz_ccc_idl.cpp`), orchestrated via `tests/run_sanitizers.sh`

