-- Negative test: Ghost/shadow nodes cannot be granted hardware/IO capabilities

return {
    threads = {
        { id = "control", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor",  plugin = "imu_prod_v1.so",    thread = "control" },
        { id = "ctrl_v2", plugin = "ctrl_shadow_v2.so", thread = "control",
          shadow = true, caps = { "CAP_DEVICE_IO" } },
    },

    wires = {
        { "sensor.imu_out", "ctrl_v2.imu_in" },
    },
}
