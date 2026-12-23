# ccc

**A ~630 KB strict 4-layer plugin runtime and build/boot gatekeeper for real-time robotics and embedded systems.**

Zero-coupling binary isolation, deterministic replay, and capability confinement across **Linux (`dlopen(RTLD_LOCAL)`)** and **static MCU RTOS firmware (FreeRTOS / Zephyr)** — from a single declarative Lua table.

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C99 / C++20](https://img.shields.io/badge/std-C99%20%7C%20C%2B%2B20-lightgrey.svg)](#quick-start)
[![Targets](https://img.shields.io/badge/targets-Linux%20%7C%20FreeRTOS%20%7C%20Zephyr-green.svg)](docs/sdk_and_rtos.md)

---

## Philosophy

1. **Functional Interfaces Over Pub/Sub:** Most plugins are passive services with no `tick()` loop. Same-thread plugins call each other via **~1–2 ns C-ABI vtables** (`ccc::provides` / `ccc::uses`). Message queues exist *only* at explicit cross-thread boundaries via auto-generated SPSC bridges.
2. **Zero Transitive Coupling:** Plugins never link against each other and expose zero public headers—only a single C symbol (`plugin_describe`). Contracts never import other contracts. Conflicting library versions coexist on the same thread without colliding.
3. **Mechanical Gatekeepers, Not Conventions:** Memory tiers, determinism, ABI hashes, and OS capabilities are enforced by build macros, a pre-`dlopen` ELF verifier, and per-thread Linux `seccomp-bpf`—before a single plugin instruction runs.
4. **One Topology, Linux to MCU:** The same `MEM_STATIC_ONLY` plugins and Lua table run via `dlopen` on Linux or compile into `ld -r`/`objcopy`-sealed `.o` objects + static C99 for **Baremetal, FreeRTOS, or Zephyr** (zero `dlopen`, zero Lua, zero heap).

---

## The 4-Level Dependency Tree

**Strictly 4 levels. Every dependency points downward. No sideways edges.**

```mermaid
%%{init: {'flowchart': {'rankSpacing': 28, 'nodeSpacing': 18, 'padding': 6}}}%%
flowchart TB
    subgraph L4["Level 4 · System Topology"]
        direction LR
        SYS(["system.lua"])
    end

    subgraph L3["Level 3 · Plugins (sealed binaries)"]
        direction LR
        P1["sensor.so"]
        P2["controller.so"]
        P3["logger.so"]
    end

    subgraph L2["Level 2 · Flat Shared Building Blocks (no sideways edges)"]
        direction LR
        subgraph L2C["Contracts (.idl)"]
            direction LR
            C1["SensorSvc@v1"]
            C2["Control@v1"]
            C3["Imu@v1"]
        end
        subgraph L2L["Leaf Libs (.a · not contracts)"]
            direction LR
            F1["filter_math.a"]
            F2["crc_utils.a"]
        end
    end

    subgraph L1["Level 1 · Core Runtime"]
        direction LR
        CORE(["ccc_host · core_api.h · frozen primitives"])
    end

    SYS --> P1 & P2 & P3
    P1 --> C1 & C3 & F1
    P2 --> C1 & C2 & F1
    P3 --> C3 & F2
    C1 & C2 & C3 --> CORE

    classDef l4 fill:#6366f1,stroke:#4f46e5,color:#ffffff,font-weight:bold
    classDef l3 fill:#0ea5e9,stroke:#0284c7,color:#ffffff,font-weight:bold
    classDef l2c fill:#10b981,stroke:#059669,color:#ffffff,font-weight:bold
    classDef l2l fill:#14b8a6,stroke:#0d9488,color:#ffffff,font-weight:bold
    classDef l1 fill:#f59e0b,stroke:#d97706,color:#111827,font-weight:bold

    class SYS l4
    class P1,P2,P3 l3
    class C1,C2,C3 l2c
    class F1,F2 l2l
    class CORE l1

    style L4 fill:transparent,stroke:#6366f1,stroke-dasharray:4 4
    style L3 fill:transparent,stroke:#0ea5e9,stroke-dasharray:4 4
    style L2 fill:transparent,stroke:#10b981,stroke-dasharray:4 4
    style L2C fill:transparent,stroke:#10b981,stroke-dasharray:2 2
    style L2L fill:transparent,stroke:#14b8a6,stroke-dasharray:2 2
    style L1 fill:transparent,stroke:#f59e0b,stroke-dasharray:4 4
```

| Level | Artifact | Can Depend On | Strictly Forbidden | What Gets Pinned |
|---|---|---|---|---|
| **Level 4** | `system.lua` | Level 3 plugin paths, Level 1 schema | `os`, `io`, `require`, `dofile`, I/O (VM closes before tick 0) | Deployed plugin set, `caps`, `min_version` / `deprecate`, Ed25519 pubkey |
| **Level 3** | Plugins (`.so` / `.o`) | Level 2 (contracts + leaf libs), Level 1 ABI, private static libs | **Plugin → Plugin** linking, public headers, exported symbols other than `plugin_describe` | `core_api_sha256`, contract AST hashes, memory/det/cap tiers baked in `.ccc_meta`; private static libs hidden via `--exclude-libs,ALL` |
| **Level 2** | **Contracts** (`.idl`) & **Leaf Libs** (`.a`) | Contracts: Level 1 frozen primitives only.<br/>Leaf Libs: standard C/math headers only. | **Level 2 → Level 2** (`import` forbidden in IDL; Leaf → Leaf forbidden), `void*`, raw `[]u8`, 3rd-party libs, heap, >256 KB leaf libs | Canonical contract AST SHA-256 in `contracts.lock`; leaf libs verified zero-dep & heap-free by `--verify-leaf` |
| **Level 1** | `ccc_host` | C++20 stdlib, boot-only Lua 5.1, optional OpenSSL | Any Level 3 plugin headers or concrete implementations | Frozen C-ABI (`core_api.h` SHA-256) |

**Coexistence & zero flag-day upgrades:** Because there are no Level 2 → Level 2 or Level 3 → Level 3 edges, `Imu@v1` and `Imu@v2`—or two plugins statically embedding conflicting versions of Eigen/Protobuf—run cleanly on the same thread. Breaking contract changes become `*_v2.idl`, bridged gradually with stateless adapter plugins (`imu_v1_to_v2.so`), warned via `deprecate`, and retired via `min_version`.

---

## Intended CI & Pinning Architecture

`ccc` is designed for **multi-repo teams**: independent repos build against `find_package(ccc)` and a shared `contracts.lock`, publishing sealed `.so` binaries—never headers.

```mermaid
flowchart LR
    A["<b>1. Contract Lock</b><br/><code>ccc_idl --lock</code><br/>Pins AST SHA-256"] -->
    B["<b>2. Build &amp; Verify</b><br/><code>--verify-leaf</code><br/>Hidden symbols + <code>.ccc_meta</code>"] -->
    C["<b>3. Topology CI Gate</b><br/><code>--validate-only</code><br/><code>--sign-plugin</code> (Ed25519)"] -->
    D["<b>4. Target Boot</b><br/><code>--verify-sig-key</code><br/>ELF gate → <code>--seccomp</code>"]
```

| Stage | Pinned Artifact | Mechanical Enforcement |
|---|---|---|
| **1. Contract Lock** | `contracts.lock` (Level 2 AST SHA-256) | `ccc_idl --lock` fails CI on any in-place mutation of a versioned `.idl` |
| **2. Leaf & Plugin Build** | `.a` leaf libs & `.so` `.ccc_meta` | `ccc_add_leaf_lib` (no `DEPS`) + `--verify-leaf` enforce zero-dep, heap-free, ≤256 KB `.a` libs; `ccc_add_plugin` hides all symbols (`--exclude-libs,ALL`) and bakes ABI/contract hashes into `.ccc_meta` |
| **3. Topology CI Gate** | `system.lua` + `.so.sig` | `ccc_host --validate-only --contracts-lock` verifies wiring, `min_version`, ELF `UND` imports (`malloc`/`clock_gettime`/`socket`), and capabilities without executing plugin code; `--sign-plugin` writes detached Ed25519 signatures |
| **4. Target Boot & Runtime** | Pubkey + per-thread policy | `--verify-sig-key` verifies Ed25519 pre-`dlopen`; ELF gatekeeper re-checks hashes & `UND` symbols; `--seccomp` installs per-thread BPF filters (`EPERM` on raw syscalls); `MEM_INIT_ONLY` / `max_host_mb` trap heap violations |

---

## 30-Second Example

### 1. Flat Level 2 Contract (`contracts/sensor_svc.idl`)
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

### 2. Passive Level 3 Plugin (`sim_sensor_svc.cpp`)
No `tick()` loop, no message queues, no public headers:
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

### 3. Level 4 Wiring (`robot_service.lua`)
Same-thread wires are direct C vtables; adding `bridge = "..."` auto-generates the cross-thread lock-free SPSC bridge with zero C++ changes:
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

```mermaid
flowchart LR
    subgraph RT["control_rt (deterministic · no heap)"]
        L["control_loop"] -->|"~1-2 ns vtable"| S["sensor / ctrl / actuator"]
    end
    subgraph BG["telemetry_bg"]
        LOG["telemetry_logger"]
    end
    L ==>|"auto-generated SPSC bridge"| LOG
```

---

## Runtime Capabilities

Because Level 1 owns arenas, clocks, PRNG, and wires, these work with zero plugin boilerplate:

- **Deterministic & Boundary Replay:** Virtual-clock scheduler (`--replay --seed`) runs faster than real time (or paced via `--replay-pace-ms`). Non-deterministic hardware/GPU/ML plugins are isolated via self-describing `.ccclg` logs (`--record-log` / `--replay-log`).
- **Zero-Serialization Save/Load & Rewind:** Tier-1 state lives in a host-owned arena (`--save-at-tick`, `--load-snapshot`, `--rewind`), with optional hooks for Tier-2 heap plugins.
- **Live Hot-Reload:** `--hot-reload <id> <new.so> <tick>` runs the full ELF/ABI/signature gatekeeper and swaps `.so` live while preserving the Tier-1 arena.
- **Crash Flight Recorder:** Async-signal-safe handler writes single-file `.blackbox` bundles (snapshot + input ring + Lua topology + plugin SHA-256s) for `--replay-blackbox`.
- **Fault Tolerance & Wire-Tap:** Per-plugin `deadline` watchdogs switch to `fallback` wires; `fault_inject` drops/freezes packets; `CAP_WIRE_TAP` captures raw packets with zero contract imports.
- **Multi-Language & GPU Plugins:** C, C++, Rust (`cdylib`), and Zig interoperate on the same thread via pure C99 ABI. OpenGL/Vulkan visualizers run on background threads via `overwrite_oldest` bridges without affecting deterministic control loops.
- **Static RTOS Codegen:** `--emit-rtos-c --rtos-target baremetal|freertos|zephyr` emits standalone static C99 + sealed `.o` objects.

---

## Quick Start

```bash
# Build & run test suite
cmake -B build -G Ninja && cmake --build build
ctest --test-dir build --output-on-failure

# Run the robot example in deterministic replay mode + record/decode a .ccclg log
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --replay --ticks 6 --record-log /tmp/run.ccclg
python3 tools/ccclg_decode.py /tmp/run.ccclg

# Emit standalone static FreeRTOS or Zephyr C99 firmware
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --emit-rtos-c /tmp/topology_freertos.c --rtos-target freertos
./build/ccc_host examples/robot_service/robot_service.lua \
    --plugin-dir build/plugins --emit-rtos-c /tmp/topology_zephyr.c --rtos-target zephyr
```

**Install as a standalone SDK** (see [examples/external_pkg/](examples/external_pkg/)):
```bash
cmake --install build --prefix ~/.local/ccc
```
```cmake
find_package(ccc REQUIRED)
ccc_add_contract(ping contracts/ping.idl)
ccc_add_plugin(ping_node SOURCES src/ping_node.cpp CONTRACTS ping)
```

---

## Reference (Expandable)

<details>
<summary><strong>CLI Quick Reference</strong></summary>

| Command / Flag | Purpose |
|---|---|
| `ccc_host <sys.lua> --plugin-dir <dir>` | Validate and run a Level 4 topology in live threaded mode |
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
| `--verify-leaf <lib.a>` | CI gatekeeper for zero-dep, heap-free Level 2 Leaf Libraries |

</details>

<details>
<summary><strong>How <code>ccc</code> Compares (ROS 2 · F Prime · AUTOSAR)</strong></summary>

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

</details>

---

## Documentation

- **[Architecture & Mental Model](docs/architecture.md)** — 4-layer rules, Functional Interfaces vs. Async Ports, compliance tiers, and confinement
- **[IDL, Plugins & Lua Wiring](docs/idl_and_plugins.md)** — Writing Level 2 contracts, Level 3 plugins, and Level 4 tables
- **[Standalone SDK, Hardening & Static RTOS](docs/sdk_and_rtos.md)** — `find_package(ccc)`, Ed25519/seccomp hardening, and FreeRTOS/Zephyr builds
- **[Full Architectural Specification](SPEC.md)** — Complete design & invariants spec
- **[Verified Feature & Test Checklist](TEST_CHECKLIST.md)** — End-to-end verification matrix

## License

MIT — see [LICENSE](LICENSE).
