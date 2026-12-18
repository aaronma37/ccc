-- Queue Overflow Policy: drop_newest (default)

return {
    threads = {
        { id = "main", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "pub", plugin = "burst_pub.so", thread = "main", config = { burst_size = 4 } },
        { id = "sub", plugin = "burst_sub.so", thread = "main" },
    },

    wires = {
        { "pub.imu_out", "sub.imu_in", queue_depth = 2, overflow = "drop_newest", allow_same_thread = true },
    },
}
