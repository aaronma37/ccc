#include "ccc/plugin_cpp.hpp"
#include "sensor_svc.h"

#include <cmath>

using namespace sensor_svc::v1;

// Passive functional service plugin (no tick() loop — called directly on caller's thread).
struct SimSensorSvc {
    static constexpr const char* kName = "sim_sensor_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("sensor_api", SENSOR_SVC_V1_CONTRACT_REF)
        );
    }

    uint32_t seq = 0;
    float x = 0.0f;
    float y = 0.0f;

    bool sample(Scan2D* out_scan) {
        if (!out_scan) return false;
        ++seq;
        const float dt = 0.05f;
        const float dx = 5.0f - x;
        const float dy = 2.0f - y;
        const float heading = std::atan2(dy, dx);
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float speed = (dist > 0.1f) ? 1.0f : 0.0f;
        x += speed * std::cos(heading) * dt;
        y += speed * std::sin(heading) * dt;

        out_scan->stamp = static_cast<CccTimestampNs>(seq) * 50000000ULL;
        out_scan->seq = seq;
        out_scan->pos = CccVec3f{x, y, 0.0f};
        out_scan->heading_rad = heading;
        return true;
    }

    bool init(ccc::Context& ctx, ccc::Config&) {
        return ctx.provide<ISensor2D>("sensor_api", this);
    }
};

CCC_REGISTER_PLUGIN(SimSensorSvc)
