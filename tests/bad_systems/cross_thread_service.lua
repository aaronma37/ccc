-- VIOLATION: wires synchronous PORT_SERVICE_PROV -> PORT_SERVICE_REQ across two different threads

return {
    threads = {
        { id = "t1", hz = 50, allow_heap = false },
        { id = "t2", hz = 50, allow_heap = false },
    },

    plugins = {
        { id = "lidar", plugin = "lidar_sim.so", thread = "t1" },
        { id = "svc", plugin = "intensity_filter_svc.so", thread = "t1" },
        { id = "filter", plugin = "voxel_filter.so", thread = "t2" },
    },

    wires = {
        { "svc.filter_svc", "filter.filter_algo" },
        { "lidar.raw_points", "filter.in_points" },
    },
}
