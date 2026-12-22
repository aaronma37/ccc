# ccc Ergonomics & Architecture TODOs

Actionable improvements identified while building the 6-repo multi-agent 3D perception & navigation stack (`ccc_examples`).

> **Status:** All 5 items below have been implemented and verified in `tests/run_tests.sh`.

---

## 1. [x] Fixed-Size POD Arrays in `ccc_idl` Data Structs (`[T; N]`)
- **Motivation:** `ccc_idl` currently rejects arrays/slices inside flat `data` structs (`Slices are only allowed in interface parameters, not inside fixed-layout data structs`). Passing batch robotics payloads (LiDAR ray bundles, perceived obstacle maps, trajectory rollouts) therefore requires `begin/push/end` calls or tagged packet streams, which makes splitting `perception_rt` and `nav_rt` onto separate async-bridged threads harder without manual framing.
- **Proposal:**
  - Support fixed-capacity compile-time POD arrays inside `data` structs (e.g., `rays: [RaySample; 64]`, `count: u32`) while continuing to reject unbounded/dynamic slices.
  - Ensure `sizeof` / layout remains strictly flat, deterministic, and `CCC_MEM_STATIC_ONLY` compatible so `ccc_add_async_bridge` can transport an entire scan/map atomically in a single SPSC slot.
- **Acceptance:** `ccc_idl` compiles fixed-size `[T; N]` fields to C/C++ `T field[N];` and generates working `*_tx` / `*_rx` async bridges for them.

---

## 2. [x] Worker-Thread Lifecycle Hook (`on_thread_start`)
- **Motivation:** `init()` runs on the main thread while `tick()` runs on the plugin's assigned worker thread. Plugins with thread-affine resources (OpenGL/SDL2 contexts, GPU queues, thread-local state) silently fail or render blank windows in live multi-threaded mode if initialized in `init()`, while appearing to work in single-threaded `--replay` mode.
- **Proposal:**
  - Add an optional `on_thread_start(ccc::Context&)` (and matching `on_thread_stop(ccc::Context&)`) hook in `plugin_cpp.hpp` / `CccPluginVtable` that `ccc_host` invokes on the plugin's assigned worker thread before the first `tick()` (and before thread exit).
  - Document the `init()` (main thread) vs. `on_thread_start()` (worker thread) contract in `plugin_cpp.hpp`.
- **Acceptance:** OpenGL/SDL2 visualizer plugins can create and destroy their GL context cleanly in `on_thread_start` / `on_thread_stop` without lazy-init flags inside `tick()`.

---

## 3. [x] Memory Budget Attribution Across `provides` Boundaries
- **Motivation:** When an auto-generated async bridge receiver (`__async_<contract>_rx`) invokes a target plugin's `provides` callback (e.g., `viz.on_packet()`), heap allocations inside the target plugin are charged to the calling bridge node's default `max_host_mb = 16 MB` budget rather than the target plugin's configured `budget = { max_host_mb = 256 }`.
- **Proposal:**
  - Switch the active thread-local memory-accounting owner to the callee plugin when crossing a `provides` interface boundary (or wrap generated `*_rx` dispatch calls with a scoped budget-owner switch to the target plugin).
  - Optionally allow specifying `budget = { max_host_mb = ... }` on async wire declarations in Lua as well.
- **Acceptance:** Heap allocations inside a `CCC_MEM_USES_HEAP` sink's `on_*` callback are accounted against the sink plugin's own `budget.max_host_mb`.

---

## 4. [x] Optional `uses` Ports (`ccc::uses_optional`)
- **Motivation:** Reusable plugins such as visualizers, loggers, and telemetry tools often support optional back-channels (e.g., `opengl_robotics_viz.so` using `SimControl@v1` when wired to an interactive sim, but still working as a read-only viewer when dropped into a playback-only stack).
- **Proposal:**
  - Add `ccc::uses_optional("port_name", CONTRACT_REF)` in `plugin_cpp.hpp` and mark the port optional in `CccPortDesc`.
  - Allow `ccc_host` to start cleanly when an optional `uses` port is unwired; `ctx.use<Client>("port_name").valid()` returns `false`.
- **Acceptance:** A plugin declaring `ccc::uses_optional(...)` loads and runs cleanly both with and without a Lua wire connected to that port.

---

## 5. [x] `ccc_idl` Lockfile Authoring Helper (`--update-lock` / `--print-hash`)
- **Motivation:** Creating or updating `contracts/contracts.lock` currently requires manually extracting the 64-hex SHA256 digest from generated headers.
- **Proposal:**
  - Add `ccc_idl --update-lock <contracts.lock> <c1.idl> ...` (and/or `--print-hash <c.idl>`) so authors can explicitly lock or bump contract versions via a single CLI command while keeping strict `--lock` verification during CMake builds.
- **Acceptance:** `ccc_idl --update-lock contracts/contracts.lock contracts/*.idl` writes/updates the lockfile in the exact format expected by `--lock` and `ccc_host --contracts-lock`.
