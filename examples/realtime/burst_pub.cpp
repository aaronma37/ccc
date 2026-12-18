#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"

#include <cstdio>

using ImuSample = imu::v1::ImuSample;

struct BurstPub {
    static constexpr const char* kName = "burst_pub";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(ccc::transport::out_slot<ImuSample>("imu_out", IMU_V1_CONTRACT_REF));
    }

    ccc::transport::Sender<ImuSample> out;
    int64_t burst_size = 1;
    uint32_t seq = 0;

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        out = ctx.sender<ImuSample>("imu_out");
        burst_size = cfg.i64("burst_size", 1);
        return out.valid();
    }

    void tick(ccc::Context& ctx) {
        for (int64_t i = 0; i < burst_size; ++i) {
            ++seq;
            ImuSample s{ctx.now_ns(), seq, static_cast<float>(seq), 0.0f, 0.0f};
            out.push(s);
        }
        char buf[96];
        std::snprintf(buf, sizeof(buf), "published up to seq=%u", seq);
        ctx.info(buf);
    }

    void shutdown(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "shutdown_order: burst_pub total_sent=%u", seq);
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(BurstPub)
