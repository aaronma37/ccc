#include "ccc/plugin_cpp.hpp"
#include "imu_v1.h"
#include <cstdio>

using ImuSample = imu::v1::ImuSample;

struct ImuConsV1 {
    static constexpr const char* kName = "imu_cons_v1";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(ccc::in_port<ImuSample>("imu_in", IMU_V1_CONTRACT_REF));
    }

    ccc::InPort<ImuSample> in;

    bool init(ccc::Context& ctx, ccc::Config&) {
        in = ctx.in_port<ImuSample>("imu_in");
        return in.valid();
    }

    void tick(ccc::Context& ctx) {
        ImuSample s{};
        while (in.try_recv(s)) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "v1 seq=%u az=%.2f", s.seq, s.az);
            ctx.info(buf);
        }
    }
};

CCC_REGISTER_PLUGIN(ImuConsV1)
