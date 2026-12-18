#include "ccc/plugin_cpp.hpp"
#include <cstdio>

// Example isolated heavy service plugin declaring CAP_LARGE_BINARY
static const uint8_t kHeavyLut[64 * 1024] = { 42, 43, 44 };

struct HeavySvc {
    static constexpr const char* kName = "heavy_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;
    static constexpr uint32_t kCaps = CCC_CAP_LARGE_BINARY;

    void tick(ccc::Context& ctx) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "heavy_svc lut[0]=%u", kHeavyLut[0]);
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(HeavySvc)
