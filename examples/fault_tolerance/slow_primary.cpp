#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"
#include <unistd.h>

using ImuSample = imu::v1::ImuSample;

// Primary sensor that stalls on tick 3 (exceeding deadline max_tick_ms)
struct SlowPrimary {
    static constexpr const char* kName = "slow_primary";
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
        if (seq == 3) {
            usleep(15000); // 15ms stall -> trips 5ms deadline watchdog
        }
        ImuSample s{ctx.now_ns(), seq, 1.0f, 0.0f, 1.0f}; // az=1.0 -> primary
        out.publish(s);
    }
};

CCC_REGISTER_PLUGIN(SlowPrimary)
