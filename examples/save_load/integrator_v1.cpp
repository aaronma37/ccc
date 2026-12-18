#include "ccc/plugin_cpp.hpp"
#include <cstdio>

// Tier-1 MEM_STATIC_ONLY stateful integrator (gain = 1)
// State lives 100% in Layer 1 contiguous arena -> zero-serialization save/load & hot-reload!
struct IntegratorV1 {
    static constexpr const char* kName = "integrator_v1";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    int64_t total = 0;
    int64_t step_count = 0;

    void tick(ccc::Context& ctx) {
        ++step_count;
        total += 1;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "step=%lld total=%lld (gain=1)",
                      static_cast<long long>(step_count),
                      static_cast<long long>(total));
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(IntegratorV1)
