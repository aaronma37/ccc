#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"
#include <cstdlib>

using ImuSample = imu::v1::ImuSample;

// Opt-in DET_NON_DETERMINISTIC sensor mock (uses OS rand(), boundary-replayed in CI)
struct NoisySensor {
    static constexpr const char* kName = "noisy_sensor";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;
    static constexpr CccDeterminismTier kDeterminism = CCC_DET_NON_DETERMINISTIC;

    static constexpr auto ports() {
        return ccc::ports(ccc::out_port<ImuSample>("imu_out", IMU_V1_CONTRACT_REF));
    }

    ccc::OutPort<ImuSample> out;
    uint32_t seq = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        out = ctx.out_port<ImuSample>("imu_out");
        return out.valid();
    }

    void tick(ccc::Context& ctx) {
        int r = std::rand() % 100;
        ImuSample s{ctx.now_ns(), ++seq, static_cast<float>(r) * 0.01f, 0.0f, 9.81f};
        out.publish(s);
    }
};

CCC_REGISTER_PLUGIN(NoisySensor)
