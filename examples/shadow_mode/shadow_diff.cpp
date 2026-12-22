#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"
#include <cmath>
#include <cstdio>

using ImuSample = imu::v1::ImuSample;

struct ShadowDiff {
    static constexpr const char* kName = "shadow_diff";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(
            ccc::in_port<ImuSample>("live_in", IMU_V1_CONTRACT_REF),
            ccc::in_port<ImuSample>("shadow_in", IMU_V1_CONTRACT_REF));
    }

    ccc::InPort<ImuSample> live_in;
    ccc::InPort<ImuSample> shadow_in;
    double threshold = 0.1;

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        live_in = ctx.in_port<ImuSample>("live_in");
        shadow_in = ctx.in_port<ImuSample>("shadow_in");
        threshold = cfg.f64("threshold", 0.1);
        return live_in.valid() && shadow_in.valid();
    }

    void tick(ccc::Context& ctx) {
        ImuSample live{};
        ImuSample shadow{};
        while (live_in.try_recv(live) && shadow_in.try_recv(shadow)) {
            const float delta = std::fabs(live.az - shadow.az);
            char buf[160];
            if (static_cast<double>(delta) > threshold) {
                std::snprintf(buf, sizeof(buf),
                              "SHADOW_DIFF seq=%u live=%.2f shadow=%.2f delta=%.2f EXCEEDED",
                              live.seq, live.az, shadow.az, delta);
            } else {
                std::snprintf(buf, sizeof(buf),
                              "SHADOW_DIFF seq=%u live=%.2f shadow=%.2f delta=%.2f OK",
                              live.seq, live.az, shadow.az, delta);
            }
            ctx.info(buf);
        }
    }
};

CCC_REGISTER_PLUGIN(ShadowDiff)
