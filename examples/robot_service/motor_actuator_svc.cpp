#include "ccc/plugin_cpp.hpp"
#include "actuator_svc.h"

#include <cmath>

using namespace actuator_svc::v1;

// Passive functional service plugin (no tick() loop — called directly via vtable).
struct MotorActuatorSvc {
    static constexpr const char* kName = "motor_actuator_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("actuator_api", ACTUATOR_SVC_V1_CONTRACT_REF)
        );
    }

    float x = 0.0f;
    float y = 0.0f;
    float yaw = 0.0f;

    bool apply(MotorCmd cmd, ActuatorState* out_state) {
        if (!out_state) return false;
        yaw += cmd.angular_rps * cmd.dt_sec;
        x += cmd.linear_mps * std::cos(yaw) * cmd.dt_sec;
        y += cmd.linear_mps * std::sin(yaw) * cmd.dt_sec;

        out_state->pos = CccVec3f{x, y, 0.0f};
        out_state->yaw_rad = yaw;
        return true;
    }

    bool init(ccc::Context& ctx, ccc::Config&) {
        return ctx.provide<IMotorActuator>("actuator_api", this);
    }
};

CCC_REGISTER_PLUGIN(MotorActuatorSvc)
