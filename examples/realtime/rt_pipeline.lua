-- Multi-thread Real-Time Pipeline: PREEMPT_RT hooks, lock-free RT logging,
-- drift-free clock_nanosleep, and deterministic wave-ordered safe shutdown.

return {
    threads = {
        { id = "prod_rt", priority = 80, cpu = 0, hz = 100, allow_heap = false, deterministic = true },
        { id = "cons_bg", priority = 10, cpu = 0, hz = 100, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "pub", plugin = "burst_pub.so", thread = "prod_rt", deadline = { max_tick_ms = 50 }, config = { burst_size = 1 } },
        { id = "sub", plugin = "burst_sub.so", thread = "cons_bg", deadline = { max_tick_ms = 50 } },
    },

    wires = {
        { "pub.imu_out", "sub.imu_in", queue_depth = 16, overflow = "drop_newest" },
    },
}
