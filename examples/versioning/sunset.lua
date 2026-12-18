-- Example: Sunset policy blocking Imu@v1 when min_version is v2

return {
    threads = {
        { id = "main", hz = 50, allow_heap = false },
    },

    plugins = {
        { id = "p1", plugin = "imu_prod_v1.so", thread = "main" },
        { id = "c1", plugin = "imu_cons_v1.so", thread = "main" },
    },

    wires = {
        { "p1.imu_out", "c1.imu_in" },
    },

    min_version = {
        { "Imu", "v2" },
    },
}
