-- Example: Privileged CAP_WIRE_TAP universal recorder (imports zero Layer 2 contracts)

return {
    threads = {
        { id = "sim", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "prod", plugin = "imu_prod_v1.so", thread = "sim" },
        { id = "cons", plugin = "imu_cons_v1.so", thread = "sim" },
        { id = "tap", plugin = "wire_tap_rec.so", thread = "sim", caps = { "CAP_WIRE_TAP" } },
    },

    wires = {
        { "prod.imu_out", "cons.imu_in" },
    },
}
