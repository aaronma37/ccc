#include "ccc/plugin_cpp.hpp"
#include "robot_state.h"

#include <cstdio>

using namespace robot_state::v1;

// Passive Domain Consumer (no tick(), no transport queues!).
// Implements ITelemetrySink directly — works identically whether wired directly
// on `control_rt` OR bridged across threads via robot_state_tx -> robot_state_rx.
struct TelemetryLoggerSvc {
    static constexpr const char* kName = "telemetry_logger";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("sink_api", ROBOT_STATE_V1_CONTRACT_REF)
        );
    }

    ccc::Context ctx{nullptr};

    bool on_odom(RobotOdom odom) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "odom seq=%u pos=(%.2f, %.2f) v=%.2f",
                      odom.seq, odom.pos.x, odom.pos.y, odom.vel.x);
        ctx.info(buf);
        return true;
    }

    bool init(ccc::Context& c, ccc::Config&) {
        ctx = c;
        return c.provide<ITelemetrySink>("sink_api", this);
    }
};

CCC_REGISTER_PLUGIN(TelemetryLoggerSvc)
