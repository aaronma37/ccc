-- Recommended Functional-Interface-First Architecture (Same-Thread & Cross-Thread)
--
-- 1. All domain plugins (sensor, ctrl, actuator, logger) are PASSIVE functional services
--    with NO tick() loops and NO message-port polling.
-- 2. `control_loop` calls ISensor2D, IWaypointController, IMotorActuator, and ITelemetrySink
--    directly via ~1-2ns C vtables.
-- 3. Crossing from `control_rt` to `telemetry_bg` is handled transparently by a dedicated
--    tx/rx bridge pair (`telemetry_tx` -> private SPSC queue -> `telemetry_rx`) so neither
--    `control_loop` nor `telemetry_logger` ever touches raw message ports.

return {
    threads = {
        { id = "control_rt", priority = 90, hz = 20, allow_heap = false, deterministic = true },
        { id = "telemetry_bg", priority = 10, hz = 20, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor", plugin = "sim_sensor_svc.so", thread = "control_rt" },
        { id = "ctrl", plugin = "waypoint_ctrl_svc.so", thread = "control_rt", config = { goal_x = 5, goal_y = 2 } },
        { id = "actuator", plugin = "motor_actuator_svc.so", thread = "control_rt" },
        { id = "tx", plugin = "robot_state_tx.so", thread = "control_rt" },
        { id = "loop", plugin = "control_loop.so", thread = "control_rt" },
        { id = "logger", plugin = "telemetry_logger.so", thread = "telemetry_bg" },
        { id = "rx", plugin = "robot_state_rx.so", thread = "telemetry_bg" },
    },

    wires = {
        { "sensor.sensor_api", "loop.sensor" },
        { "ctrl.ctrl_api", "loop.ctrl" },
        { "actuator.actuator_api", "loop.actuator" },
        { "tx.sink_in", "loop.telemetry" },
        { "tx.wire_out", "rx.wire_in", queue_depth = 16 },
        { "logger.sink_api", "rx.sink_out" },
    },
}
