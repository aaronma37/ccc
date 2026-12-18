#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"

using ImuSample = imu::v1::ImuSample;

// Lightweight fallback plugin (az = 99.0 identifies fallback data)
struct FastFallback {
    static constexpr const char* kName = "fast_fallback";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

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
        ++seq;
        ImuSample s{ctx.now_ns(), seq, 0.0f, 0.0f, 99.0f}; // az=99.0 -> fallback
        out.publish(s);
    }
};

CCC_REGISTER_PLUGIN(FastFallback)
