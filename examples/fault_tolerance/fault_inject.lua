-- Example: Wire-Level Fault Injection (drop every 2nd packet with zero Layer 3 code changes)

return {
    threads = {
        { id = "sim", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "prod", plugin = "imu_prod_v1.so", thread = "sim" },
        { id = "cons", plugin = "imu_cons_v1.so", thread = "sim" },
    },

    wires = {
        { "prod.imu_out", "cons.imu_in" },
    },

    fault_inject = {
        { "prod.imu_out", drop_every = 2 },
    },
}
