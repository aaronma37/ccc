-- Example: Live Shadow Mode (Ghost Node)
-- Runs candidate v2 in parallel with live v1 on identical sensor inputs:
--   - Isolated arena, hardware/IO capabilities mechanically forbidden by Layer 1
--   - v2's actuator_out stays unplugged; only live v1 drives the actuator
--   - diff node compares v1 vs v2 outputs and flags divergences above threshold

return {
    threads = {
        { id = "control", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor",   plugin = "imu_prod_v1.so",    thread = "control" },
        { id = "ctrl_v1",  plugin = "ctrl_live_v1.so",   thread = "control" },
        { id = "ctrl_v2",  plugin = "ctrl_shadow_v2.so", thread = "control", shadow = true,
          config = { diverge_after_seq = 3, bias = 0.5 } },
        { id = "actuator", plugin = "imu_cons_v1.so",    thread = "control" },
        { id = "diff",     plugin = "shadow_diff.so",    thread = "control",
          config = { threshold = 0.1 } },
    },

    wires = {
        -- Fan-out identical sensor stream to both live v1 and shadow v2
        { "sensor.imu_out",  "ctrl_v1.imu_in",  allow_same_thread = true },
        { "sensor.imu_out",  "ctrl_v2.imu_in" },

        -- Only live v1 drives the actuator (ctrl_v2.actuator_out is unplugged)
        { "ctrl_v1.cmd_out", "actuator.imu_in", allow_same_thread = true },

        -- Diff node compares live v1 vs shadow v2
        { "ctrl_v1.cmd_out", "diff.live_in",    allow_same_thread = true },
        { "ctrl_v2.cmd_out", "diff.shadow_in" },
    },
}
