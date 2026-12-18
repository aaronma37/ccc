#include "ccc/plugin_cpp.hpp"
#include "robot_cmd.h"

using namespace robot_cmd::v1;

struct CmdSender {
    static constexpr const char* kName = "cmd_sender";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(ccc::uses("cmd", ROBOT_CMD_V1_CONTRACT_REF));
    }

    IRobotCmdClient cmd;
    uint32_t seq = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        cmd = ctx.use<IRobotCmdClient>("cmd");
        return cmd.valid();
    }

    void tick(ccc::Context&) {
        ++seq;
        VelocityCmd v{seq, 1.5f * static_cast<float>(seq), 0.25f};
        LedCmd l{seq, static_cast<uint8_t>(seq * 10), 200, 50};
        (void)cmd.set_velocity(v);
        (void)cmd.set_led(l);
    }
};

CCC_REGISTER_PLUGIN(CmdSender)
