#include "ccc/plugin_cpp.hpp"
#include "imu_v2.h"

using ImuSample = imu::v2::ImuSample;

struct ImuProdV2 {
    static constexpr const char* kName = "imu_prod_v2";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(ccc::out_port<ImuSample>("imu_out", IMU_V2_CONTRACT_REF));
    }

    ccc::OutPort<ImuSample> out;
    uint32_t seq = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        out = ctx.out_port<ImuSample>("imu_out");
        return out.valid();
    }

    void tick(ccc::Context& ctx) {
        ImuSample s{ctx.now_ns(), ++seq, 0.2f * seq, 0.0f, 9.81f, 36.5f};
        out.publish(s);
    }
};

CCC_REGISTER_PLUGIN(ImuProdV2)
