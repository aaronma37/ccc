-- Example: Imu@v1 and Imu@v2 coexisting on the same thread with zero collision

return {
    threads = {
        { id = "main", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "p1", plugin = "imu_prod_v1.so", thread = "main" },
        { id = "c1", plugin = "imu_cons_v1.so", thread = "main" },
        { id = "p2", plugin = "imu_prod_v2.so", thread = "main" },
        { id = "c2", plugin = "imu_cons_v2.so", thread = "main" },
    },

    wires = {
        { "p1.imu_out", "c1.imu_in", allow_same_thread = true },
        { "p2.imu_out", "c2.imu_in", allow_same_thread = true },
    },
}
