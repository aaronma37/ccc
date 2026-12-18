-- Example: Dual-Mode Symbol Isolation (runs identically via Linux dlopen AND RTOS static C codegen)

return {
    threads = {
        { id = "iso", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "a", plugin = "iso_a.so", thread = "iso" },
        { id = "b", plugin = "iso_b.so", thread = "iso" },
    },
}
