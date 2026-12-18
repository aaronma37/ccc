return {
    threads = {
        { id = "main", hz = 10, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "ping", plugin = "ping_node.so", thread = "main" },
    },
}
