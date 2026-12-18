# ccc Architecture & Mental Model

## 1. Functional Interfaces vs. Message Ports

A common mistake when coming from pub/sub frameworks (like ROS) is to turn every component into an independent message-listening node connected by queues. **ccc explicitly discourages that pattern inside a thread.**

| Pattern | Mechanism | Cost | When to Use |
|---|---|---|---|
| **Functional Interface (Recommended Default)** | `interface` in IDL → `ccc::provides` ↔ `ccc::uses` (C vtable) | ~1–2 ns C vtable call, zero copies, synchronous | **All same-thread collaboration:** sensors, localizers, controllers, actuators, filters, planners, drivers, mocks/adapters |
| **Transport Slot (`ccc::transport::`)** | `data` in IDL → `out_slot` → `in_slot` (lock-free SPSC ring buffer) | `memcpy` + atomic head/tail | **Explicit cross-thread bridges & wire-tap/fault/fallback boundaries only** (auto-generated via `ccc_add_async_bridge`) |

### Key Design Principles
- **Plugins are not standalone threads.** Threads are declared in Layer 4 (`threads = { ... }`), and multiple plugins share a thread.
- **Most plugins should be passive services.** A sensor driver, controller, or actuator plugin doesn't need a `tick()` loop at all — it simply registers its `interface` vtable in `init()`. A single orchestrator plugin on that thread runs `tick()` and invokes each service in a deterministic, readable call chain.
- **Transport-agnostic domain plugins & auto-generated cross-thread bridges:** Neither the producer (`control_loop`) nor the domain consumer (`telemetry_logger`) should touch raw message ports or rigidly commit to going over a messaging system. Instead, domain plugins only depend on functional interfaces (`ITelemetrySink`). When crossing threads, `ccc_add_async_bridge(robot_state contracts/robot_state.idl)` uses `ccc_idl --emit-bridge-tx/--emit-bridge-rx` to **auto-generate** `robot_state_tx` (providing `ITelemetrySink` on the producer's thread → private SPSC `PORT_OUT`) and `robot_state_rx` (draining `PORT_IN` on the consumer's thread → invoking `ITelemetrySink::on_odom()`).
  - **Same thread:** wire `logger.sink_api` directly to `control_loop.telemetry` (no bridge, ~1–2 ns vtable call).
  - **Cross thread:** wire through the auto-generated `robot_state_tx` → `robot_state_rx` pair in Layer 4 Lua.
  - **Network / CAN / Custom IPC:** swap `robot_state_tx`/`robot_state_rx` for a custom transport plugin implementing the exact same `ITelemetrySink` interface — with **zero changes to domain plugins**.
- **Enforced in both directions at boot:**
  - **Cross-thread service wires are rejected:** Layer 1 enforces that `provides -> uses` (`CCC_PORT_SERVICE_PROV -> CCC_PORT_SERVICE_REQ`) wires stay on the same thread.
  - **Accidental same-thread data queues are rejected:** Layer 1 rejects same-thread `out_slot -> in_slot` (`CCC_PORT_OUT -> CCC_PORT_IN`) queues unless justified by `fallback`, `fault_inject`, `CAP_WIRE_TAP`, or an explicit `{ allow_same_thread = true }` opt-in. This prevents accidentally building a ROS-style same-thread message bus.

---

## 2. The 4-Layer Boundary Rules

```
Layer 4: System Wiring (.lua)      — Boot-only sandbox; declares threads, plugins, caps, budgets, wires
Layer 3: Plugins (.so / sealed .o) — Binary islands exporting ONLY `plugin_describe`; zero public headers
Layer 2: Flat Contracts (.idl)     — Zero-import functional interfaces + POD data; SHA-256 locked
Layer 1.5: Built-in Primitives     — Frozen POD value types: TimestampNs, Vec3f, Quatf
Layer 1: Core Host & Gatekeeper    — ELF/ABI/sig verifier, SPSC queues, replay, snapshots, RTOS codegen
```

- **No sideways or upward dependencies:**
  - **Layer 2 → Layer 2 is forbidden:** Contracts cannot `import` other contracts (nor use `void*` or raw `[]u8` byte tunneling). Each contract is flat, self-contained, and versioned (`contract Foo @ v1`).
  - **Layer 3 → Layer 3 is forbidden:** Plugins are CMake `MODULE` targets with zero public headers and cannot link against other plugins. All static dependencies are hidden (`--exclude-libs,ALL`).
  - **Leaf → Leaf is forbidden:** Depth-1 Leaf Libraries (`ccc_add_leaf_lib`) accept no `DEPS` argument and are CI-verified via `ccc_host --verify-leaf` to have zero external dependencies, zero heap, and ≤256 KB footprint.
- **Pre-`dlopen` ELF Gatekeeper:** Before `dlopen(RTLD_LOCAL)` is ever called, Layer 1 inspects `.ccc_meta`, `core_api_sha256`, `.text + .rodata` size caps, `.dynsym` exports (only `plugin_describe`), `DT_NEEDED` allowlists, and `UND` imports against declared memory/determinism tiers and capabilities.
- **Implications — Independent Pinning, Coexistence & Explicit Versioning:**
  - **Layer 2, 3, and 4 each pin independently:** Layer 2 pins immutable contract AST SHA-256 hashes in `contracts.lock`; Layer 3 pins private static libraries (symbol-hidden) plus `core_api_sha256`; Layer 4 pins the deployed plugin set and version policies.
  - **Side-by-side coexistence:** Multiple contract versions (`Imu@v1` + `Imu@v2`) and conflicting private static library versions can run simultaneously on the same thread without symbol or header collisions.
  - **Explicit lifecycle without flag-day rewrites:** In-place edits to locked contracts fail `ccc_idl --lock` in CI. Breaking changes must bump the version (`v2`), migrate incrementally via stateless adapter plugins, warn via `deprecate`, and enforce cutoffs via `min_version`.

---

## 3. Compliance Tiers & Runtime Confinement

### Memory Tiers (`CccMemoryTier`)
- **`CCC_MEM_STATIC_ONLY` (Default):** Zero dynamic heap (`malloc`/`new` banned in ELF `UND`). State lives in a Layer 1-owned arena (`arena_alloc`), enabling zero-serialization snapshots, instant rewind, in-place hot-reload, and Static RTOS mode.
- **`CCC_MEM_INIT_ONLY`:** Heap permitted only during `init()`. Any heap allocation during `tick()` triggers a runtime `[MEM TRAP]` and aborts the run.
- **`CCC_MEM_USES_HEAP`:** Heap permitted with per-plugin `max_host_mb` accounting (80% `[MEM SOFT WARN]`, 100% `[MEM HARD LIMIT]`) and optional `save_state`/`load_state` hooks.

### Determinism Tiers (`CccDeterminismTier`)
- **`CCC_DET_DETERMINISTIC` (Default):** OS clocks and RNG (`clock_gettime`, `rand`, etc.) are banned in ELF `UND`; plugins use `ctx.now_ns()` and `ctx.rand_u64()`. Eligible for bit-for-bit `--replay`.
- **`CCC_DET_NON_DETERMINISTIC`:** Opt-in for hardware/GPU/ML plugins; isolated via Boundary Replay (`--record-log` / `--replay-log`) and rejected on `deterministic = true` threads.

### Capabilities & Syscall Confinement
- Undeclared `socket`/`open`/`ioctl` imports fail the ELF gatekeeper pre-`dlopen`.
- Passing `--seccomp` installs a per-thread Linux `seccomp-bpf` filter matching the thread's granted capabilities, blocking even raw `syscall(SYS_socket, ...)` attempts with `EPERM`.
- Passing `--verify-sig-key <pub.pem>` enforces Ed25519 signature verification on every `.so` pre-`dlopen`.
