-- Example: Conditional Wire Breakpoint (break_if)
-- Freezes the virtual clock when prod.imu_out publishes ax >= 0.35 (tick 4)
-- and dumps the frozen port payload and arena state.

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

    break_if = {
        { "prod.imu_out", field = "ax", op = ">=", value = 0.35 },
    },
}
