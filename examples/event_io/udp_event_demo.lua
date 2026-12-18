-- Event-Driven Blocking I/O Thread (`hz = 0`) -> Async Bridge -> Real-Time Actuator Thread

return {
    threads = {
        { id = "udp_io", hz = 0, allow_heap = false, deterministic = false },
        { id = "actuator_rt", priority = 80, hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "udp_rx", plugin = "udp_rx_driver.so", thread = "udp_io", caps = { "CAP_NETWORK" }, config = { udp_port = 19876 } },
        { id = "receiver", plugin = "cmd_receiver.so", thread = "actuator_rt" },
    },

    wires = {
        { "receiver.cmd", "udp_rx.cmd", bridge = "robot_cmd", queue_depth = 16 },
    },
}
