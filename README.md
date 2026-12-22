# ccc

**A ~630 KB strict 4-layer plugin runtime and build/boot gatekeeper for real-time robotics and embedded systems.**

Enforce zero-coupling binary isolation, deterministic replay, and capability confinement across **Linux (`dlopen(RTLD_LOCAL)`)** and **static MCU RTOS firmware (FreeRTOS / Zephyr)** — from a single declarative Lua table.

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C99 / C++20](https://img.shields.io/badge/std-C99%20%7C%20C%2B%2B20-lightgrey.svg)](#quick-start)
[![Targets](https://img.shields.io/badge/targets-Linux%20%7C%20FreeRTOS%20%7C%20Zephyr-green.svg)](docs/sdk_and_rtos.md)

---

## Philosophy: Why `ccc`?

Modern robotics and embedded codebases tend to fail in the same four ways. `ccc` is built around four convictions to prevent them mechanically:

### 1. Functional Interfaces First — Plugins Are Not Threads
Pub/sub middleware (like ROS) encourages turning every component into an independent message-listening node. Inside a single control loop, that pays an unnecessary tax in queue copies, polling boilerplate, and scheduling jitter.

In `ccc`, **most plugins are passive functional services with no `tick()` loop at all.** A sensor, controller, and actuator share a thread and communicate via **~1–2 ns C-ABI vtable calls** (`ccc::provides` / `ccc::uses`). Message queues (`ccc::transport::`) are reserved strictly for explicit cross-thread boundaries — and `ccc_add_async_bridge` auto-generates the tx/rx bridge plugins from your IDL so domain code never commits to a transport.

### 2. Zero Transitive Coupling by Construction
Header-level coupling turns multi-team robotics repos into fragile monorepos where two libraries collide over Eigen, Protobuf, or OpenCV versions.

In `ccc`, **plugins cannot link against each other and expose zero public headers.** Every plugin is a sealed binary island exporting *only* a single C symbol (`plugin_describe`). All shared types live in flat, zero-import Layer 2 IDL contracts hashed by canonical AST SHA-256 and pinned in `contracts.lock`. Two plugins can statically embed conflicting versions of the same library on the same thread without ever colliding.

### 3. Gatekeepers Over Conventions
Code-review rules like *"don't call `malloc` in the real-time loop"* or *"don't call `clock_gettime` in deterministic simulation"* erode under deadline pressure.

`ccc` enforces architectural invariants mechanically **before a single plugin instruction executes**:
- **Build time:** Locked CMake macros hide all symbols, forbid transitive leaf-lib dependencies, and reject in-place mutations of versioned contracts.
- **Pre-`dlopen` boot time:** The ELF gatekeeper inspects `.ccc_meta`, `core_api_sha256`, `.dynsym`, `DT_NEEDED`, and `UND` imports against each plugin's declared memory tier, determinism tier, and capabilities — plus optional Ed25519 signatures.
- **Runtime:** Per-thread Linux `seccomp-bpf` filters block unauthorized syscalls even through raw `syscall()` instructions, and `MEM_INIT_ONLY` / `max_host_mb` trap heap violations immediately.

### 4. One Topology, From Linux Prototype to Static MCU Firmware
Moving a control stack from a Linux workstation to a microcontroller shouldn't require a rewrite.

The exact same `MEM_STATIC_ONLY` plugins and Layer 4 Lua table run dynamically on Linux (`dlopen(RTLD_LOCAL)`) or compile into **`ld -r` + `objcopy` sealed `.o` objects** paired with generated static C99 for **Baremetal, FreeRTOS (`xTaskCreateStatic`), or Zephyr (`K_THREAD_DEFINE`)** — with **zero `dlopen`, zero Lua VM, and zero dynamic heap** on the target.

---

## Architecture at a Glance

### The 4-Layer Dependency Graph (Levels 1–4)

Every arrow means **"depends on"** — strictly downward across layers, with **no sideways Plugin → Plugin or Contract → Contract edges**:

```mermaid
%%{init: {'flowchart': {'rankSpacing': 28, 'nodeSpacing': 18, 'padding': 6}}}%%
flowchart TB
    subgraph L4["Layer 4 · Configuration"]
        direction LR
        SYS(["system.lua"])
    end

    subgraph L3["Layer 3 · Plugin"]
        direction LR
        P1["sensor.so"]
        P2["controller.so"]
        P3["logger.so"]
    end

    subgraph L2["Layer 2 · Contract"]
        direction LR
        C1["SensorSvc@v1"]
        C2["Control@v1"]
        C3["Imu@v1"]
        C4["Telemetry@v1"]
    end

    subgraph L1["Layer 1 · Foundations"]
        direction LR
        CORE(["ccc_host · core_api.h · frozen primitives"])
    end

    SYS --> P1 & P2 & P3
    P1 --> C1 & C3
    P2 --> C1 & C2
    P3 --> C3 & C4
    C1 & C2 & C3 & C4 --> CORE

    classDef l4 fill:#6366f1,stroke:#4f46e5,color:#ffffff,font-weight:bold
    classDef l3 fill:#0ea5e9,stroke:#0284c7,color:#ffffff,font-weight:bold
    classDef l2 fill:#10b981,stroke:#059669,color:#ffffff,font-weight:bold
    classDef l1 fill:#f59e0b,stroke:#d97706,color:#111827,font-weight:bold

    class SYS l4
    class P1,P2,P3 l3
    class C1,C2,C3,C4 l2
    class CORE l1

    style L4 fill:transparent,stroke:#6366f1,stroke-dasharray:4 4
    style L3 fill:transparent,stroke:#0ea5e9,stroke-dasharray:4 4
    style L2 fill:transparent,stroke:#10b981,stroke-dasharray:4 4
    style L1 fill:transparent,stroke:#f59e0b,stroke-dasharray:4 4
```

**The Dependency Laws (no sideways or upward edges):**

| Layer | Can Depend On | Strictly Forbidden | Enforced By |
|---|---|---|---|
| **Layer 4 (`.lua`)** | Layer 1 schema & Layer 3 `.so` paths | `os`, `io`, `require`, `dofile`, network/FS | Stripped Lua 5.1 sandbox (closed before tick 0) |
| **Layer 3 (Plugins)** | Layer 1 ABI, Layer 2 contracts, private Depth-1 leaf libs | **Layer 3 → Layer 3** (no plugin-to-plugin linking, no public headers) | CMake `MODULE` targets + `--exclude-libs,ALL` + ELF `.dynsym` gatekeeper |
| **Depth-1 Leaf Libs (`.a`)** | Standard C/math headers only | **Leaf → Leaf**, 3rd-party libs, dynamic heap, >256 KB | `ccc_add_leaf_lib` (no `DEPS` arg) + `ccc_host --verify-leaf` in CI |
| **Layer 2 (`.idl`)** | Layer 1.5 frozen primitives only | **Layer 2 → Layer 2** (`import` forbidden), `void*`, raw `[]u8` | `ccc_idl` compiler + `contracts.lock` SHA-256 |
| **Layer 1 (`ccc_host`)** | C++20 stdlib, Lua 5.1 (boot-only), optional OpenSSL | Any Layer 3 plugin headers or concrete implementations | Strict C-ABI `plugin_describe` boundary |

**What this unlocks — Pinning, Coexistence & Explicit Versioning:**
- **Every layer pins independently:** Layer 2 pins contract ASTs in `contracts.lock` (SHA-256); Layer 3 pins private static libs (hidden via `--exclude-libs,ALL`) and bakes `core_api_sha256` + contract hashes into `.ccc_meta`; Layer 4 pins the deployed plugin set, Ed25519 signatures, and version policies.
- **Different versions coexist side-by-side:** Because there are no transitive contract imports or plugin-to-plugin links, `Imu@v1` and `Imu@v2` — or two plugins embedding conflicting versions of the same static library — run cleanly on the exact same thread.
- **No silent ABI edits, no flag-day rewrites:** Mutating a locked `*_v1.idl` in place fails CI immediately. Breaking changes become `*_v2.idl`, bridged gradually with stateless adapter plugins (`imu_v1_to_v2.so`), warned via Layer 4 `deprecate = { { "Imu", "v1" } }`, and sunset via `min_version = { { "Imu", "v2" } }`.

### Same-Thread Vtables vs. Cross-Thread Auto-Bridges

Domain plugins only ever call or implement functional interfaces. Moving a plugin to another thread requires **zero C++ changes** — just add `bridge = "..."` in Layer 4:

```mermaid
flowchart LR
    subgraph RT["control_rt Thread (90 prio · deterministic · no heap)"]
        direction LR
        S["<b>sim_sensor_svc</b><br/><i>passive service</i>"]
        C["<b>waypoint_ctrl_svc</b><br/><i>passive service</i>"]
        A["<b>motor_actuator_svc</b><br/><i>passive service</i>"]
        L["<b>control_loop</b><br/><i>orchestrator tick()</i>"]
        TX["<b>robot_state_tx</b><br/><i>auto-generated</i>"]

        L -->|"~1-2 ns C vtable"| S
        L -->|"~1-2 ns C vtable"| C
        L -->|"~1-2 ns C vtable"| A
        L -->|"~1-2 ns C vtable"| TX
    end

    subgraph BG["telemetry_bg Thread (10 prio)"]
        direction LR
        RX["<b>robot_state_rx</b><br/><i>auto-generated</i>"]
        LOG["<b>telemetry_logger</b><br/><i>passive service</i>"]
        RX -->|"~1-2 ns C vtable"| LOG
    end

    TX ==>|"Lock-free SPSC<br/>Ring Buffer"| RX
```

### Dual-Mode Deployment (Linux & Static RTOS)

```mermaid
flowchart LR
    SRC["<b>Same Plugins (.cpp) +<br/>Same Topology (.lua)</b>"]
    SRC -->|"Linux Workstation / Robot"| LINUX["<b>ccc_host</b><br/>Pre-dlopen ELF Gatekeeper<br/><code>dlopen(RTLD_LOCAL)</code><br/>Hot-Reload · Replay · seccomp"]
    SRC -->|"MCU / Safety Target"| RTOS["<b>--emit-rtos-c</b><br/><code>ld -r</code> + <code>objcopy</code> sealed <code>.o</code><br/>Static C99 (FreeRTOS / Zephyr)<br/>Zero dlopen · Zero Lua · Zero Heap"]
```

---

## Capabilities, Dependency Control & CI / Deployment

`ccc` treats **dependencies and OS privileges as auditable, lockable artifacts** across the entire build → CI → robot deployment lifecycle:

```mermaid
flowchart LR
    A["<b>1. Contract Lock</b><br/><code>ccc_idl --lock</code><br/>Rejects in-place ABI edits"] -->
    B["<b>2. Leaf &amp; Plugin Build</b><br/><code>--verify-leaf</code><br/>Zero-dep · hidden symbols"] -->
    C["<b>3. CI Topology Gate</b><br/><code>--validate-only</code><br/><code>--sign-plugin</code> (Ed25519)"] -->
    D["<b>4. Target Boot</b><br/><code>--verify-sig-key</code><br/>ELF check → <code>--seccomp</code>"]
```

| Control Surface | How It's Declared | Mechanical Enforcement |
|---|---|---|
| **Contract ABI & Versioning** | `contracts.lock` (AST SHA-256) + Layer 4 `min_version` / `deprecate` | `ccc_idl --lock` fails CI on in-place edits; Layer 1 verifies `core_api_sha256` & contract hashes pre-`dlopen` |
| **Transitive Dependencies** | `ccc_add_leaf_lib` (no `DEPS` arg) & `ccc_add_plugin` | `ld --exclude-libs,ALL` + version script hide all symbols; `--verify-leaf` enforces zero-dep, heap-free, size-capped `.a` libs in CI |
| **Memory & Determinism** | `CCC_MEM_STATIC_ONLY` / `INIT_ONLY` / `USES_HEAP`, `CCC_DET_DETERMINISTIC` | Pre-`dlopen` ELF `UND` check bans `malloc`/`new`/`clock_gettime`/`rand`; runtime traps `MEM_INIT_ONLY` ticks & enforces `max_host_mb` |
| **OS Capabilities** | Plugin `.ccc_meta` + Layer 4 `caps = { "CAP_NETWORK", ... }` | Pre-`dlopen` ELF `UND` blocks undeclared `socket`/`open`/`ioctl`; `--seccomp` installs per-thread Linux BPF filters (`EPERM` on raw syscalls) |
| **Supply-Chain & Multi-Repo Deploy** | Standalone `find_package(ccc)` SDK + `--sign-plugin` | Independent repos build & install `.so` plugins + `contracts.lock` into a shared store with zero monorepo coupling; `--verify-sig-key` enforces Ed25519 signatures pre-`dlopen` |

---

## Runtime Superpowers (Earned by the Architecture)

Because Layer 1 owns the state arenas, clocks, PRNG, and wires, advanced robotics workflows come built-in with zero plugin boilerplate:

- **Faster-Than-Real-Time Deterministic & Boundary Replay:** Virtual-clock barrier scheduler (`--replay --seed`) runs unthrottled (faster than real time for CI/Monte Carlo sweeps, or paced via `--replay-pace-ms` for live visualization) and reproduces runs bit-for-bit. Non-deterministic hardware/GPU/ML plugins are isolated via self-describing `.ccclg` Boundary Replay (`--record-log` / `--replay-log`, raw `memcpy` at runtime, offline-decodable with zero third-party deps).
- **Zero-Serialization Save/Load & Instant Rewind:** `CCC_MEM_STATIC_ONLY` state lives in a Layer 1-owned arena, so `--save-at-tick`, `--load-snapshot`, and ring-buffer `--rewind` work via raw arena snapshots (with optional `save_state`/`load_state` hooks for Tier-2 heap plugins).
- **Live In-Place Hot-Reload:** `--hot-reload <id> <new.so> <tick>` runs the full pre-`dlopen` ELF/ABI/signature gatekeeper on the replacement `.so` and swaps it live while preserving the plugin's Tier-1 state arena.
- **Flight-Recorder `.blackbox` Crash Bundles:** Async-signal-safe `SIGSEGV`/`SIGABRT`/`SIGFPE`/`SIGBUS` handler writes a single-file `.blackbox` (base snapshot + recent input ring + embedded Lua topology + plugin SHA-256 manifest) for offline `--replay-blackbox` reproduction.
- **Fault Tolerance & Zero-Import Wire-Tap:** Per-plugin `deadline = { max_tick_ms = ... }` watchdogs atomically switch to `fallback` wires; `fault_inject` drops/freezes packets at the wire level; `CAP_WIRE_TAP` captures every raw packet without importing a single Layer 2 contract.
- **Multi-Language C-ABI Plugins (C / C++ / Rust / Zig):** Because Layer 2 compiles to pure C99 headers and Layer 3 exports a single C-ABI symbol (`plugin_describe`), plugins written in C, C++, Rust (`cdylib`), or Zig can call each other on the same thread via ~1–2 ns C vtables with zero custom FFI glue.
- **Drop-in OpenGL / Vulkan Visualizers & GPU Plugins:** Non-deterministic display/GPU plugins (`CCC_DET_NON_DETERMINISTIC`, `CCC_MEM_USES_HEAP`, `CAP_VULKAN_COMPUTE`) run on isolated background threads fed by auto-generated `overwrite_oldest` SPSC bridges — so you can swap a headless telemetry logger for a live OpenGL/Vulkan 3D visualizer in a single Layer 4 line without touching or slowing down the deterministic physics/control thread.
- **Static MCU RTOS Codegen:** `--emit-rtos-c --rtos-target baremetal|freertos|zephyr` + `ccc_add_rtos_sealed_plugin` compiles the exact same topology into standalone C99 + `ld -r`/`objcopy`-sealed `.o` objects (zero `dlopen`, zero Lua, zero heap).

---

## How `ccc` Compares

| Dimension | **ccc** | **ROS 2** | **F Prime (`F'` / FPP)** | **AUTOSAR (Classic / Adaptive)** |
|---|---|---|---|---|
| **Core Mental Model** | Functional C-ABI interfaces (`~1–2 ns` vtables) + explicit cross-thread SPSC bridges | Distributed pub/sub DDS nodes (opt-in intra-process) | Typed component ports (`passive` / `queued` / `active`) via FPP | Standardized ECU components + generated RTE |
| **Binary & Dep Isolation** | Strict: zero public headers, zero plugin-to-plugin linking, flat zero-import IDL, hidden static libs | Header & shared-library coupling across workspace | Single statically linked C++ flight binary | Heavy vendor tooling; strict RTE boundaries |
| **Pre-Load Gatekeeper** | Pre-`dlopen` ELF/ABI/`UND`/Ed25519 verifier + per-thread `seccomp-bpf` | None built-in (relies on OS/containers) | Static compile-time checks (no dynamic plugins) | Vendor safety-qualified toolchains & OS partitions |
| **Replay & Simulation** | Faster-than-real-time virtual-clock `--replay`, Boundary Replay, zero-ser arena save/load, `--rewind`, `.blackbox` | `rosbag2` record/playback (`/clock`) | Ground-system (GDS) telemetry & commanding | External HIL / trace tooling |
| **Live Hot-Reload** | `--hot-reload` (ELF-gated, preserves Tier-1 arena) | Restart node / lifecycle manager | Rebuild & reflash | ECU OTA reflash |
| **Languages** | C, C++, Rust, Zig (pure C99 ABI + single `plugin_describe`) | C++, Python (client libs) | C++ (FPP codegen) | C (Classic), C++ (Adaptive) |
| **Linux & RTOS Targets** | Same plugins + Lua table → Linux `.so` or static FreeRTOS / Zephyr / Baremetal C99 (0 Lua, 0 heap) | Linux (`micro-ROS` is a separate MCU stack) | Flight-proven C++ on Linux & MCUs (FreeRTOS, VxWorks, etc.) | Separate Classic (MCU) vs. Adaptive (POSIX) stacks |
| **Best Fit** | Multi-repo teams needing hard ABI/dep isolation, deterministic replay & Linux→MCU parity | Rich off-the-shelf ecosystem (Nav2, MoveIt, drivers) | NASA-heritage spaceflight software & GDS workflows | Automotive ISO 26262 OEM supply chains |

---

## 30-Second Taste

### 1. Define a Flat Layer 2 Contract (`contracts/sensor_svc.idl`)
```idl
contract SensorSvc @ v1;

opaque SensorHandle;

data SensorReading {
    stamp: TimestampNs;
    pos:   Vec3f;
    vel:   Vec3f;
};

interface ISensor2D {
    fn sample(self: SensorHandle, mut out: SensorReading) -> bool;
};
```

### 2. Write a Passive Layer 3 Plugin (`sim_sensor_svc.cpp`)
No `tick()` loop, no message queues, no public headers — just a C++ struct bound to the C-ABI contract:
```cpp
#include "ccc/plugin_cpp.hpp"
#include "sensor_svc.h"

struct SimSensorSvc {
    static constexpr const char* kName = "sim_sensor_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(ccc::provides("sensor_api", SENSOR_SVC_V1_CONTRACT_REF));
    }

    bool init(ccc::Context& ctx, ccc::Config&) {
        return ctx.provide<ISensor2D>("sensor_api", this);
    }

    bool sample(SensorReading* out) {
        out->pos = {1.0f, 0.0f, 0.0f};
        return true;
    }
};

CCC_REGISTER_PLUGIN(SimSensorSvc)
```

### 3. Wire the System in a Single Layer 4 Lua Table (`robot_service.lua`)
Zero global side effects — just return a declarative table. The Lua VM closes before tick 0:
```lua
return {
    threads = {
        { id = "control_rt",   priority = 90, hz = 20, allow_heap = false, deterministic = true },
        { id = "telemetry_bg", priority = 10, hz = 20, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor",   plugin = "sim_sensor_svc.so",     thread = "control_rt" },
        { id = "ctrl",     plugin = "waypoint_ctrl_svc.so",  thread = "control_rt", config = { goal_x = 5, goal_y = 2 } },
        { id = "actuator", plugin = "motor_actuator_svc.so", thread = "control_rt" },
        { id = "loop",     plugin = "control_loop.so",       thread = "control_rt" },
        { id = "logger",   plugin = "telemetry_logger.so",   thread = "telemetry_bg" },
    },

    wires = {
        { "sensor.sensor_api",     "loop.sensor" },
        { "ctrl.ctrl_api",         "loop.ctrl" },
        { "actuator.actuator_api", "loop.actuator" },
        { "logger.sink_api",       "loop.telemetry", bridge = "robot_state", queue_depth = 16 },
    },
}
```

---

## Quick Start

### Build & Run the Full Test Suite

```bash
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

### Run the Interface-First Robot Example

```bash
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --replay --ticks 6
```

### Record & Offline-Decode a Self-Describing `.ccclg` Log

```bash
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --replay --ticks 6 --record-log /tmp/run.ccclg

python3 tools/ccclg_decode.py /tmp/run.ccclg
```

### Emit Standalone Static RTOS Firmware (FreeRTOS / Zephyr)

```bash
# FreeRTOS (xTaskCreateStatic)
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --emit-rtos-c /tmp/topology_freertos.c --rtos-target freertos

# Zephyr (K_THREAD_DEFINE)
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --emit-rtos-c /tmp/topology_zephyr.c --rtos-target zephyr
```

### Install & Consume as a Standalone Core SDK

```bash
cmake --install build --prefix ~/.local/ccc
```

Then in any external repository (see [examples/external_pkg/](examples/external_pkg/)):

```cmake
find_package(ccc REQUIRED)
ccc_add_contract(ping contracts/ping.idl)
ccc_add_plugin(ping_node SOURCES src/ping_node.cpp CONTRACTS ping)
```

---

## CLI Quick Reference

| Command / Flag | Purpose |
|---|---|
| `ccc_host <sys.lua> --plugin-dir <dir>` | Validate and run a Layer 4 topology in live threaded mode |
| `--validate-only` | Run pre-`dlopen` ELF, ABI, contract, capability, and graph checks only |
| `--replay [--seed <U64>] [--ticks <N>]` | Run deterministic virtual-clock barrier scheduler |
| `--record-log <file.ccclg>` / `--replay-log <file.ccclg>` | Record self-describing POD log / Boundary Replay |
| `--save-at-tick <N> <file>` / `--load-snapshot <file>` | Save/restore Tier-1 arena or Tier-2 hook state |
| `--rewind <at_tick> <back>` | Instant ring-buffer state rewind |
| `--hot-reload <id> <new.so> <tick>` | Live in-place `dlopen` swap preserving Tier-1 arena |
| `--seccomp` | Install per-thread Linux `seccomp-bpf` filter matching `granted_caps` |
| `--sign-plugin <priv.pem> <plugin.so>` | Write detached Ed25519 `<plugin>.so.sig` |
| `--verify-sig-key <pub.pem>` | Require valid Ed25519 signature pre-`dlopen` |
| `--contracts-lock <contracts.lock>` | Load external approved contract hashes for standalone SDK repos |
| `--emit-rtos-c <out.c> [--rtos-target baremetal\|freertos\|zephyr]` | Emit zero-`dlopen`, zero-Lua static C99 RTOS topology |
| `--gen-lua-stubs <plugin_dir> -o <stubs.lua>` | Generate LuaLS IDE type stubs from compiled `.so` binaries |
| `--verify-leaf <lib.a>` | CI gatekeeper for zero-dep, heap-free Depth-1 Leaf Libraries |

---

## Documentation

- **[Architecture & Mental Model](docs/architecture.md)** — 4-layer rules, Functional Interfaces vs. Async Ports, compliance tiers, and confinement
- **[IDL, Plugins & Lua Wiring](docs/idl_and_plugins.md)** — Writing Layer 2 contracts, Layer 3 plugins, and Layer 4 tables
- **[Standalone SDK, Hardening & Static RTOS](docs/sdk_and_rtos.md)** — `find_package(ccc)`, Ed25519/seccomp hardening, and FreeRTOS/Zephyr builds
- **[Full Architectural Specification](SPEC.md)** — Complete design & invariants spec
- **[Verified Feature & Test Checklist](TEST_CHECKLIST.md)** — End-to-end verification matrix

## License

MIT — see [LICENSE](LICENSE).
