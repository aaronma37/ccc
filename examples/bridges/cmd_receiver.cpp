#include "ccc/plugin_cpp.hpp"
#include "robot_cmd.h"

#include <cstdio>

using namespace robot_cmd::v1;

struct CmdReceiver {
    static constexpr const char* kName = "cmd_receiver";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(ccc::provides("cmd", ROBOT_CMD_V1_CONTRACT_REF));
    }

    ccc::Context ctx{nullptr};

    bool init(ccc::Context& c, ccc::Config&) {
        ctx = c;
        return c.provide<IRobotCmd>("cmd", this);
    }

    bool set_velocity(VelocityCmd v) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "set_velocity seq=%u lin=%.2f ang=%.2f",
                      v.seq, v.linear_mps, v.angular_rps);
        ctx.info(buf);
        return true;
    }

    bool set_led(LedCmd l) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "set_led seq=%u rgb=(%u,%u,%u)",
                      l.seq, l.r, l.g, l.b);
        ctx.info(buf);
        return true;
    }
};

CCC_REGISTER_PLUGIN(CmdReceiver)
