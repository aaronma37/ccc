-- Latest-Snapshot Pull Async Bridge (`mut` out-param) + Layer 4 `wire_async(..., { mode = "pull" })`
-- Runs `sim_sensor_svc` on a separate background sensor thread feeding `control_loop` on `control_rt`
-- with ZERO code changes to either domain plugin!

return {
    threads = {
        { id = "sensor_bg", priority = 30, hz = 50, allow_heap = false, deterministic = true },
        { id = "control_rt", priority = 90, hz = 50, allow_heap = false, deterministic = true },
        { id = "telemetry_bg", priority = 10, hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor", plugin = "sim_sensor_svc.so", thread = "sensor_bg" },
        { id = "planner", plugin = "waypoint_ctrl_svc.so", thread = "control_rt", config = { goal_x = 5, goal_y = 2 } },
        { id = "motor", plugin = "motor_actuator_svc.so", thread = "control_rt" },
        { id = "ctrl", plugin = "control_loop.so", thread = "control_rt" },
        { id = "logger", plugin = "telemetry_logger.so", thread = "telemetry_bg" },
    },

    wires = {
        { "sensor.sensor_api", "ctrl.sensor", bridge = "sensor_svc", mode = "pull", queue_depth = 4 },
        { "planner.ctrl_api", "ctrl.ctrl" },
        { "motor.actuator_api", "ctrl.actuator" },
        { "logger.sink_api", "ctrl.telemetry", bridge = "robot_state", queue_depth = 16 },
    },
}
