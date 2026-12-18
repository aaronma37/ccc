-- Example: 100% deterministic closed-loop simulation using virtual clock + seeded RNG

return {
    threads = {
        { id = "sim", hz = 100, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "imu", plugin = "imu_prod_v1.so", thread = "sim" },
        { id = "ctrl", plugin = "det_controller.so", thread = "sim" },
    },

    wires = {
        { "imu.imu_out", "ctrl.imu_in", allow_same_thread = true },
    },
}
