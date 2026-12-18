#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"
#include "leaf_math.h"
#include <cstdio>

using ImuSample = imu::v1::ImuSample;

// 100% deterministic controller using CoreApi->now_ns(), CoreApi->rand_u64(), and Leaf Math
struct DetController {
    static constexpr const char* kName = "det_controller";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(ccc::in_port<ImuSample>("imu_in", IMU_V1_CONTRACT_REF));
    }

    ccc::InPort<ImuSample> in;
    float accum = 0.0f;
    uint64_t ticks = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        in = ctx.in_port<ImuSample>("imu_in");
        return in.valid();
    }

    void tick(ccc::Context& ctx) {
        ImuSample s{};
        while (in.try_recv(s)) {
            ++ticks;
            uint64_t r = ctx.rand_u64() % 1000u;
            accum = leaf_clamp_f32(accum + s.ax + static_cast<float>(r) * 0.001f, -1000.0f, 1000.0f);
            char buf[128];
            std::snprintf(buf, sizeof(buf), "tick=%llu ts=%llu seq=%u accum=%.4f",
                          static_cast<unsigned long long>(ticks),
                          static_cast<unsigned long long>(ctx.now_ns()),
                          s.seq, accum);
            ctx.info(buf);
        }
    }
};

CCC_REGISTER_PLUGIN(DetController)
