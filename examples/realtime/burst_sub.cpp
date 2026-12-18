#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"

#include <cstdio>

using ImuSample = imu::v1::ImuSample;

struct BurstSub {
    static constexpr const char* kName = "burst_sub";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(ccc::transport::in_slot<ImuSample>("imu_in", IMU_V1_CONTRACT_REF));
    }

    ccc::transport::Receiver<ImuSample> in;
    uint32_t received = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        in = ctx.receiver<ImuSample>("imu_in");
        return in.valid();
    }

    void tick(ccc::Context& ctx) {
        ImuSample s{};
        while (in.try_pop(s)) {
            ++received;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "recv seq=%u ax=%.0f", s.seq, s.ax);
            ctx.info(buf);
        }
    }

    void shutdown(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "shutdown_order: burst_sub total_recv=%u", received);
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(BurstSub)
