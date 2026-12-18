#include "ccc/plugin_cpp.hpp"
// Stateless Adapter Plugin: includes BOTH v1 and v2 in the same TU with zero ODR conflict!
#include "imu_v1.h"
#include "imu_v2.h"

struct ImuV1ToV2Adapter {
    static constexpr const char* kName = "imu_v1_to_v2";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto ports() {
        return ccc::ports(
            ccc::in_port<imu::v1::ImuSample>("in_v1", IMU_V1_CONTRACT_REF),
            ccc::out_port<imu::v2::ImuSample>("out_v2", IMU_V2_CONTRACT_REF)
        );
    }

    ccc::InPort<imu::v1::ImuSample> in_v1;
    ccc::OutPort<imu::v2::ImuSample> out_v2;

    bool init(ccc::Context& ctx, ccc::Config&) {
        in_v1 = ctx.in_port<imu::v1::ImuSample>("in_v1");
        out_v2 = ctx.out_port<imu::v2::ImuSample>("out_v2");
        return in_v1.valid() && out_v2.valid();
    }

    void tick(ccc::Context&) {
        imu::v1::ImuSample s1{};
        while (in_v1.try_recv(s1)) {
            imu::v2::ImuSample s2{};
            s2.timestamp_ns = s1.timestamp_ns;
            s2.seq = s1.seq;
            s2.ax = s1.ax;
            s2.ay = s1.ay;
            s2.az = s1.az;
            s2.temperature_c = 25.0f; // Default fill during rolling migration
            out_v2.publish(s2);
        }
    }
};

CCC_REGISTER_PLUGIN(ImuV1ToV2Adapter)
