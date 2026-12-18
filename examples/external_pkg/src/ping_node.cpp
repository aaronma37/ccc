#include "ccc/plugin_cpp.hpp"
#include "ping.h"

#include <cstdio>

using namespace ping::v1;

struct PingNode {
    static constexpr const char* kName = "ping_node";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(
            ccc::out_port<PingMsg>("ping_out", PING_V1_CONTRACT_REF)
        );
    }

    ccc::OutPort<PingMsg> out;
    uint32_t seq = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        out = ctx.out_port<PingMsg>("ping_out");
        return out.valid();
    }

    void tick(ccc::Context& ctx) {
        ++seq;
        PingMsg m{};
        m.stamp = ctx.now_ns();
        m.seq = seq;
        m.pos = CccVec3f{static_cast<float>(seq), 0.0f, 0.0f};
        out.publish(m);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "external_pkg ping seq=%u", seq);
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(PingNode)
