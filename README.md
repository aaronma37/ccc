# ccc

**ccc** is a lightweight (~630 KB stripped), strict 4-layer plugin runtime and build-time/boot-time gatekeeper for real-time robotics and embedded systems. It enforces zero-coupling binary isolation across **Linux (`dlopen(RTLD_LOCAL)`)** and **Static MCU RTOS firmware (FreeRTOS `xTaskCreateStatic` / Zephyr `K_THREAD_DEFINE`)** from a single Layer 4 Lua topology.

---

## Core Mental Model: Functional Interfaces First

> **Plugins are NOT standalone threads.**  
> **Prefer direct functional interfaces (`interface`) on a shared thread; reserve message ports (`PORT_OUT -> PORT_IN`) for explicit cross-thread / async boundaries.**

Unlike pub/sub middleware (such as ROS) where every node is treated as an independent message-listening process, ccc is designed around **dependency-injected functional interfaces across isolated binary boundaries**:

1. **Same-thread functional calls are the default:** Plugins declare C-ABI `interface` vtables via `ccc::provides` / `ccc::uses` (`ctx.provide` / `ctx.use`). Most plugins are **passive services** with no `tick()` loop at all — a single orchestrator on a thread invokes `sensor.sample(...)` → `ctrl.compute(...)` → `actuator.apply(...)` via ~1–2 ns vtable calls with zero queue copies and zero polling. Accidental same-thread data queues are rejected by Layer 1 at boot unless explicitly opted in.
2. **Plugins never commit to a transport:** Domain plugins only call or implement functional interfaces — raw SPSC ring-buffer slots live under `ccc::transport::` for auto-generated cross-thread bridges (`ccc_add_async_bridge(...)`) and wire-tap/fault/fallback boundaries, so you can swap between same-thread vtable calls, cross-thread SPSC, or a network/CAN plugin in Layer 4 with **zero plugin code changes**.
3. **Strict 4-Layer Flat Isolation:**
   - **Layer 1 (`ccc_host`):** Lightweight runtime, ELF/ABI/signature gatekeeper, lock-free SPSC queues, deterministic replay, arena snapshots, hot-reload, and static RTOS C99 codegen.
   - **Layer 1.5 (`include/ccc/primitives.h`):** Frozen built-in POD primitives (`TimestampNs`, `Vec3f`, `Quatf`).
   - **Layer 2 (`contracts/*.idl` → `ccc_idl`):** Flat, zero-import C-ABI contracts (`opaque`, `data`, `interface`) hashed by canonical AST SHA-256 and locked in `contracts.lock`.
   - **Layer 3 (Plugins `.so` / sealed `.o`):** Self-contained binary islands exporting *only* `plugin_describe` (no public headers, no plugin-to-plugin linking).
   - **Layer 4 (`*.lua`):** Boot-only sandboxed Lua wiring script that declares threads, nodes, capabilities, budgets, and wires — closed immediately before execution begins.

---

## Quick Start

### Build & Run the Full Test Suite

```bash
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

### Run the Recommended Interface-First Example

See [examples/robot_service/robot_service.lua](examples/robot_service/robot_service.lua): 4 passive functional service plugins (`sim_sensor_svc`, `waypoint_ctrl_svc`, `motor_actuator_svc`, `telemetry_logger`) with **zero `tick()` loops and zero port polling**, orchestrated by `control_loop` on `control_rt`, with an **auto-generated** `robot_state_tx` → `robot_state_rx` SPSC bridge crossing transparently to `telemetry_bg`:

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
cmake --install build --prefix /opt/ccc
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

- [docs/architecture.md](docs/architecture.md) — 4-layer architecture, Functional Interfaces vs. Async Ports, compliance tiers, and confinement
- [docs/idl_and_plugins.md](docs/idl_and_plugins.md) — Writing Layer 2 IDL contracts, Layer 3 plugins, and Layer 4 Lua wiring
- [docs/sdk_and_rtos.md](docs/sdk_and_rtos.md) — Standalone Core SDK (`find_package(ccc)`), Ed25519/seccomp hardening, and FreeRTOS/Zephyr static builds
- [TEST_CHECKLIST.md](TEST_CHECKLIST.md) — Verified feature & test checklist
- [SPEC.md](SPEC.md) — Full architectural specification
# ccc
# ccc
# ccc
