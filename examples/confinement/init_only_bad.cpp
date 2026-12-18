#include "ccc/plugin_cpp.hpp"

#include <cstdlib>

// Demonstrates MEM_INIT_ONLY runtime tick-time allocation trap.
struct InitOnlyBadPlugin {
    static constexpr const char* kName = "init_only_bad";
    static constexpr CccMemoryTier kTier = CCC_MEM_INIT_ONLY;

    void* init_buf = nullptr;

    bool init(ccc::Context& ctx, ccc::Config&) {
        init_buf = std::malloc(1024); // Allowed during init()
        if (!init_buf) return false;
        ctx.info("init_only_bad allocated 1024B in init() cleanly");
        return true;
    }

    void tick(ccc::Context&) {
        // Forbidden during tick() under MEM_INIT_ONLY!
        void* p = std::malloc(128);
        if (p) std::free(p);
    }

    void shutdown(ccc::Context&) {
        std::free(init_buf);
        init_buf = nullptr;
    }
};

CCC_REGISTER_PLUGIN(InitOnlyBadPlugin)
