-- Example: Boundary Replay around a DET_NON_DETERMINISTIC sensor

return {
    threads = {
        { id = "sensor", hz = 100, allow_heap = false, deterministic = false },
        { id = "control", hz = 100, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor", plugin = "noisy_sensor.so", thread = "sensor" },
        { id = "ctrl", plugin = "det_controller.so", thread = "control" },
    },

    wires = {
        { "sensor.imu_out", "ctrl.imu_in" },
    },
}
