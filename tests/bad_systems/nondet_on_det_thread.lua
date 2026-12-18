-- VIOLATION: DET_NON_DETERMINISTIC plugin attached to a deterministic=true thread

return {
    threads = {
        { id = "det_only", hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sensor", plugin = "noisy_sensor.so", thread = "det_only" },
    },
}
