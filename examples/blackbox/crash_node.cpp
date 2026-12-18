#include "ccc/plugin_cpp.hpp"

#include <cstdio>

// Example MEM_STATIC_ONLY plugin that accumulates state in its Tier-1 arena
// and deliberately triggers a SIGSEGV on `crash_at_tick` to demonstrate
// async-signal-safe .blackbox crash bundles and offline deterministic replay.
struct CrashNode {
    static constexpr const char* kName = "crash_node";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    int64_t crash_at_tick = 0;
    int64_t tick_count = 0;
    int64_t acc = 0;

    bool init(ccc::Context&, ccc::Config& cfg) {
        crash_at_tick = cfg.i64("crash_at_tick", 0);
        return true;
    }

    void tick(ccc::Context& ctx) {
        ++tick_count;
        if (crash_at_tick > 0 && tick_count == crash_at_tick) {
            volatile int* volatile null_ptr = nullptr;
            *null_ptr = 42; // Deliberate SIGSEGV to trigger async-signal-safe .blackbox dump
        }
        acc += tick_count * 10;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "tick=%lld acc=%lld",
                      static_cast<long long>(tick_count), static_cast<long long>(acc));
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(CrashNode)
