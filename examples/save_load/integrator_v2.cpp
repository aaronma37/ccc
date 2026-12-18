#include "ccc/plugin_cpp.hpp"
#include <cstdio>

// Hot-reload replacement for IntegratorV1 (identical arena layout, gain = 10)
struct IntegratorV2 {
    static constexpr const char* kName = "integrator_v2";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    int64_t total = 0;
    int64_t step_count = 0;

    void tick(ccc::Context& ctx) {
        ++step_count;
        total += 10;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "step=%lld total=%lld (gain=10)",
                      static_cast<long long>(step_count),
                      static_cast<long long>(total));
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(IntegratorV2)
