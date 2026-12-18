-- VIOLATION: attaches MEM_USES_HEAP plugin (logger_sink.so) to allow_heap=false thread

return {
    threads = {
        { id = "safety_rt", priority = 90, hz = 50, allow_heap = false },
    },

    plugins = {
        { id = "bad_logger", plugin = "logger_sink.so", thread = "safety_rt" },
    },
}
