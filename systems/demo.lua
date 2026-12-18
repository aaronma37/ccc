-- Layer 4 Declarative System Wiring (Sandboxed Lua)
-- Notice: os, io, package, require, dofile are stripped by Layer 1.
--
-- Functional-Interface-First Architecture:
--   - `intensity_filter_svc`, `voxel_filter`, and `logger_sink` are PASSIVE functional
--     services with NO tick() loops and NO raw InPort/OutPort polling.
--   - `lidar_sim` calls `voxel_filter` -> `intensity_filter_svc` -> `point_cloud_v2_tx`
--     directly via ~1-2ns C vtables on `sensor_rt` (zero same-thread queue copies).
--   - Crossing from `sensor_rt` to `diagnostics` is handled transparently by the
--     auto-generated `point_cloud_v2_tx` -> private SPSC queue -> `point_cloud_v2_rx` bridge.

return {
    threads = {
        { id = "sensor_rt", priority = 90, hz = 50, allow_heap = false },
        { id = "diagnostics", priority = 10, hz = 50, allow_heap = true },
    },

    plugins = {
        { id = "intensity_filter_svc", plugin = "intensity_filter_svc.so", thread = "sensor_rt", budget = { max_host_mb = 1 } },
        { id = "voxel_filter", plugin = "voxel_filter.so", thread = "sensor_rt", budget = { max_host_mb = 4 }, config = { intensity_threshold = 0.5 } },
        { id = "cloud_tx", plugin = "point_cloud_v2_tx.so", thread = "sensor_rt", budget = { max_host_mb = 1 } },
        { id = "front_lidar", plugin = "lidar_sim.so", thread = "sensor_rt", budget = { max_host_mb = 4 }, config = { points_per_frame = 16 } },
        { id = "cloud_logger", plugin = "logger_sink.so", thread = "diagnostics", budget = { max_host_mb = 32 } },
        { id = "cloud_rx", plugin = "point_cloud_v2_rx.so", thread = "diagnostics", budget = { max_host_mb = 1 } },
    },

    wires = {
        { "intensity_filter_svc.filter_svc", "voxel_filter.filter_algo" },
        { "cloud_tx.sink_in", "voxel_filter.cloud_out" },
        { "voxel_filter.cloud_in", "front_lidar.cloud_sink" },
        { "cloud_tx.wire_out", "cloud_rx.wire_in", queue_depth = 16 },
        { "cloud_logger.cloud_api", "cloud_rx.sink_out" },
    },
}
