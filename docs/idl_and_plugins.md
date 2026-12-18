# Writing Layer 2 Contracts & Layer 3 Plugins

## 1. Layer 2 IDL Contracts (`ccc_idl`)

Layer 2 contracts describe **functional interfaces** (`interface`) and the fixed-layout **POD types** (`data`) and **opaque handles** (`opaque`) passed to those functions.

### Example Functional Contract (`contracts/controller_svc.idl`)

```idl
contract ControllerSvc @ v1 {
    opaque ControllerHandle;

    data Pose2D {
        pos: Vec3f;          // Layer 1.5 built-in primitive
        heading_rad: f32;
    }

    data DriveCmd {
        linear_mps: f32;
        angular_rps: f32;
    }

    interface IWaypointController {
        fn compute(self: ControllerHandle, pose: Pose2D, out_cmd: mut DriveCmd) -> bool;
    }
}
```

### Allowed & Forbidden IDL Constructs
- **Scalars:** `i8..i64`, `u8..u64`, `f32`, `f64`, `bool`
- **Layer 1.5 Frozen Primitives:** `TimestampNs` (`uint64_t`), `Vec3f` (`{x,y,z}`), `Quatf` (`{w,x,y,z}`)
- **Fixed Arrays (in `data`):** `points: Point3D[32];`
- **Interface Parameters:**
  - By value: `pose: Pose2D`
  - Single-value mutable out-parameter: `out_cmd: mut DriveCmd` (generates `DriveCmd_v1* out_cmd`)
  - Typed slices (batch operations): `input: []const Point3D`, `output: []Point3D` (generates pointer + `size_t len`)
- **Forbidden (enforced by `ccc_idl`):** `import`, raw pointers (`*`), `void*`, `any`, `string`, `bytes`, raw byte slices (`[]u8`), and function bodies.

### Immutability & Versioning (`contracts.lock`)
- Every contract is hashed by its canonical AST SHA-256 and locked in `contracts/contracts.lock`.
- Editing a locked `v1` contract in place fails compilation immediately; bump to `@ v2` instead.
- Both `v1` and `v2` can coexist in the same translation unit without ODR collisions (`controller_svc::v1::*` vs `controller_svc::v2::*`), enabling tiny stateless adapter plugins (see `examples/versioning/`).

---

## 2. Layer 3 Plugins (`include/ccc/plugin_cpp.hpp`)

### Pattern A: Passive Functional Service Plugin (Recommended Default)

Notice there is **no `tick()` method** — the plugin does not own a thread or poll queues:

```cpp
#include "ccc/plugin_cpp.hpp"
#include "controller_svc.h"

using namespace controller_svc::v1;

struct WaypointCtrlSvc {
    static constexpr const char* kName = "waypoint_ctrl_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("ctrl_api", CONTROLLER_SVC_V1_CONTRACT_REF)
        );
    }

    float goal_x = 5.0f;

    bool compute(Pose2D pose, DriveCmd* out_cmd) {
        out_cmd->linear_mps = (goal_x - pose.pos.x) * 0.8f;
        out_cmd->angular_rps = 0.0f;
        return true;
    }

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        goal_x = static_cast<float>(cfg.f64("goal_x", 5.0));
        return ctx.provide<IWaypointController>("ctrl_api", this);
    }
};

CCC_REGISTER_PLUGIN(WaypointCtrlSvc)
```

### Pattern B: Single-Thread Orchestrator Calling Functional Services

One orchestrator plugin on the thread binds all required interfaces via `ccc::uses(...)` + `ctx.use<Vtable, Handle>(...)` in `init()` and calls them directly in `tick()`, with **zero `ccc::transport::` queue code** (see [examples/robot_service/control_loop.cpp](../examples/robot_service/control_loop.cpp) and [plugins/lidar_sim/lidar_sim.cpp](../plugins/lidar_sim/lidar_sim.cpp)).

### Pattern C: Auto-Generated Cross-Thread Functional Bridge (`ccc_add_async_bridge`)

Domain plugins should **never** hand-write queue/slot boilerplate or commit to whether a call is local or queued. For any push-style functional contract (e.g., `fn on_odom(self: TelemetryHandle, odom: RobotOdom) -> bool;`), add one line in `CMakeLists.txt`:

```cmake
# Single-interface contract
ccc_add_async_bridge(robot_state contracts/robot_state.idl RTOS_SEALED)

# Multi-interface contract (select the push interface explicitly)
ccc_add_async_bridge(point_cloud_v2 contracts/point_cloud_v2.idl INTERFACE IPointCloudSink)
```

`ccc_idl` automatically generates `*_tx.so` and `*_rx.so` (plus sealed RTOS `.o` objects when `RTOS_SEALED` is specified) using `ccc::transport::Sender::push()` / `Receiver::try_pop()`:
- `robot_state_tx` provides `ITelemetrySink` (`sink_in`) on the producer's thread and pushes to a private lock-free SPSC `wire_out` slot.
- `robot_state_rx` drains `wire_in` on the consumer's thread and invokes `ITelemetrySink::on_odom()` on the downstream passive consumer ([telemetry_logger.cpp](../examples/robot_service/telemetry_logger.cpp)).
- Neither `control_loop` nor `telemetry_logger` ever knows a queue exists — you can switch between same-thread direct calls, cross-thread SPSC, or a custom network/CAN plugin purely in Layer 4 Lua.

---

## 3. Layer 4 Lua Wiring

Layer 4 is a pure declarative Lua table (`return { threads = ..., plugins = ..., wires = ... }`) evaluated inside a stripped, zero-global sandbox at boot and closed immediately before execution begins:

```lua
return {
    threads = {
        { id = "control_rt",   priority = 90, hz = 20, allow_heap = false, deterministic = true },
        { id = "telemetry_bg", priority = 10, hz = 20, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor",   plugin = "sim_sensor_svc.so",     thread = "control_rt" },
        { id = "ctrl",     plugin = "waypoint_ctrl_svc.so",  thread = "control_rt", config = { goal_x = 5.0 } },
        { id = "actuator", plugin = "motor_actuator_svc.so", thread = "control_rt" },
        { id = "tx",       plugin = "robot_state_tx.so",     thread = "control_rt" },
        { id = "loop",     plugin = "control_loop.so",       thread = "control_rt" },
        { id = "logger",   plugin = "telemetry_logger.so",   thread = "telemetry_bg" },
        { id = "rx",       plugin = "robot_state_rx.so",     thread = "telemetry_bg" },
    },

    wires = {
        -- Same-thread functional interface wiring (zero queue overhead)
        { "sensor.sensor_api",     "loop.sensor" },
        { "ctrl.ctrl_api",         "loop.ctrl" },
        { "actuator.actuator_api", "loop.actuator" },
        { "tx.sink_in",            "loop.telemetry" },

        -- Private cross-thread SPSC queue owned strictly by the auto-generated tx/rx bridge pair
        { "tx.wire_out", "rx.wire_in", queue_depth = 16 },

        -- Consumer-side functional interface wiring (consumer never touches ccc::transport!)
        { "logger.sink_api", "rx.sink_out" },
    },
}
```

> **Same-thread queue guardrail:** Wiring a `ccc::transport::` data slot between two plugins on the *same* thread is rejected by Layer 1 at boot unless justified by `fallback`, `fault_inject`, `CAP_WIRE_TAP`, or an explicit `allow_same_thread = true` option.
