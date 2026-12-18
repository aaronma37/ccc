-- VIOLATION: wires a CCC_PORT_OUT -> CCC_PORT_IN data queue on the SAME thread without explicit opt-in

return {
    threads = {
        { id = "main", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "prod", plugin = "imu_prod_v1.so", thread = "main" },
        { id = "cons", plugin = "imu_cons_v1.so", thread = "main" },
    },

    wires = {
        { "prod.imu_out", "cons.imu_in" },
    },
}
