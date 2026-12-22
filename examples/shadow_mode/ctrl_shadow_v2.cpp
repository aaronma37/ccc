#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"

using ImuSample = imu::v1::ImuSample;

struct CtrlShadowV2 {
    static constexpr const char* kName = "ctrl_shadow_v2";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(
            ccc::in_port<ImuSample>("imu_in", IMU_V1_CONTRACT_REF),
            ccc::out_port<ImuSample>("cmd_out", IMU_V1_CONTRACT_REF),
            ccc::out_port<ImuSample>("actuator_out", IMU_V1_CONTRACT_REF));
    }

    ccc::InPort<ImuSample> in;
    ccc::OutPort<ImuSample> out;
    ccc::OutPort<ImuSample> actuator_out; // Left unplugged in Live Shadow Mode
    double diverge_after_seq = 3.0;
    double bias = 0.5;

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        in = ctx.in_port<ImuSample>("imu_in");
        out = ctx.out_port<ImuSample>("cmd_out");
        actuator_out = ctx.out_port<ImuSample>("actuator_out");
        diverge_after_seq = cfg.f64("diverge_after_seq", 3.0);
        bias = cfg.f64("bias", 0.5);
        return in.valid() && out.valid();
    }

    void tick(ccc::Context&) {
        ImuSample s{};
        while (in.try_recv(s)) {
            ImuSample cmd = s;
            const float extra = (static_cast<double>(s.seq) > diverge_after_seq)
                                    ? static_cast<float>(bias)
                                    : 0.0f;
            cmd.az = s.ax * 2.0f + extra;
            out.publish(cmd);
            actuator_out.publish(cmd); // Unplugged in shadow mode (zero downstream effect)
        }
    }
};

CCC_REGISTER_PLUGIN(CtrlShadowV2)
