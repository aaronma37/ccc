-- Example: Stateless Adapter bridging Imu@v1 producer -> Imu@v2 consumer

return {
    threads = {
        { id = "main", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "p1", plugin = "imu_prod_v1.so", thread = "main" },
        { id = "adapter", plugin = "imu_v1_to_v2.so", thread = "main" },
        { id = "c2", plugin = "imu_cons_v2.so", thread = "main" },
    },

    wires = {
        { "p1.imu_out", "adapter.in_v1", allow_same_thread = true },
        { "adapter.out_v2", "c2.imu_in", allow_same_thread = true },
    },

    deprecate = {
        { "Imu", "v1" },
    },
}
