-- Multi-method Push Async Bridge + Layer 4 `wire_async(...)` Sugar

return {
    threads = {
        { id = "planner_rt", priority = 80, hz = 50, allow_heap = false, deterministic = true },
        { id = "actuator_bg", priority = 40, hz = 50, allow_heap = false, deterministic = true },
    },

    plugins = {
        { id = "sender", plugin = "cmd_sender.so", thread = "planner_rt" },
        { id = "receiver", plugin = "cmd_receiver.so", thread = "actuator_bg" },
    },

    wires = {
        { "receiver.cmd", "sender.cmd", bridge = "robot_cmd", queue_depth = 16 },
    },
}
