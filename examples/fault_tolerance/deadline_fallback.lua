-- Example: Deadline Watchdog + Atomic Fallback Wire Switching

return {
    threads = {
        { id = "ctrl", hz = 50, allow_heap = false },
    },

    plugins = {
        { id = "primary", plugin = "slow_primary.so", thread = "ctrl", deadline = { max_tick_ms = 5 } },
        { id = "fallback", plugin = "fast_fallback.so", thread = "ctrl" },
        { id = "consumer", plugin = "imu_cons_v1.so", thread = "ctrl" },
    },

    wires = {
        { "primary.imu_out", "consumer.imu_in", fallback = "fallback.imu_out" },
    },
}
