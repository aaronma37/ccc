-- Example: Tier-2 MEM_USES_HEAP save/load via explicit save_state/load_state hooks

return {
    threads = {
        { id = "bg", hz = 50, allow_heap = true },
    },

    plugins = {
        { id = "hc", plugin = "heap_counter.so", thread = "bg" },
    },
}
