-- Example: Tier-1 MEM_STATIC_ONLY arena save/load, instant rewind & hot-reload

return {
    threads = {
        { id = "ctrl", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "integ", plugin = "integrator_v1.so", thread = "ctrl" },
    },
}
