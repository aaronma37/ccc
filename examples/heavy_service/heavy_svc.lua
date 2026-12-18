-- Example: Isolated heavy service plugin granted explicit CAP_LARGE_BINARY waiver

return {
    threads = {
        { id = "svc", hz = 50, allow_heap = false },
    },

    plugins = {
        { id = "heavy", plugin = "heavy_svc.so", thread = "svc", caps = { "CAP_LARGE_BINARY" } },
    },
}
