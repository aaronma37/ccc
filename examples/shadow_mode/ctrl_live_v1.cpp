#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"

using ImuSample = imu::v1::ImuSample;

struct CtrlLiveV1 {
    static constexpr const char* kName = "ctrl_live_v1";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(
            ccc::in_port<ImuSample>("imu_in", IMU_V1_CONTRACT_REF),
            ccc::out_port<ImuSample>("cmd_out", IMU_V1_CONTRACT_REF));
    }

    ccc::InPort<ImuSample> in;
    ccc::OutPort<ImuSample> out;

    bool init(ccc::Context& ctx, ccc::Config&) {
        in = ctx.in_port<ImuSample>("imu_in");
        out = ctx.out_port<ImuSample>("cmd_out");
        return in.valid() && out.valid();
    }

    void tick(ccc::Context&) {
        ImuSample s{};
        while (in.try_recv(s)) {
            ImuSample cmd = s;
            cmd.az = s.ax * 2.0f;
            out.publish(cmd);
        }
    }
};

CCC_REGISTER_PLUGIN(CtrlLiveV1)
