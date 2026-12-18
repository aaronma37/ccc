-- Blackbox Crash Bundle Demo: crashes with SIGSEGV at tick 6

return {
    threads = {
        { id = "main", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "crasher", plugin = "crash_node.so", thread = "main", config = { crash_at_tick = 6 } },
    },
}
