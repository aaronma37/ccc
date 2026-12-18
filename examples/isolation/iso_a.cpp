#include "ccc/plugin_cpp.hpp"
#include <cstdio>

extern "C" int conflicting_magic_value(void);

struct IsoA {
    static constexpr const char* kName = "iso_a";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    uint32_t ticks = 0;

    void tick(ccc::Context& ctx) {
        ++ticks;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "tick=%u magic=%d", ticks, conflicting_magic_value());
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(IsoA)
