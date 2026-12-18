#include "ccc/plugin_cpp.hpp"
#include "actuator_svc.h"
#include "controller_svc.h"
#include "robot_state.h"
#include "sensor_svc.h"

#include <cmath>

// Single-Thread Control Orchestrator:
// Uses 100% functional C-ABI interfaces (ISensor2D, IWaypointController, IMotorActuator, ITelemetrySink).
// Has ZERO transport queue code — whether telemetry runs on this thread or crosses to a
// background thread via robot_state_tx/robot_state_rx is purely a Layer 4 wiring decision.
struct ControlLoop {
    static constexpr const char* kName = "control_loop";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::uses("sensor",    SENSOR_SVC_V1_CONTRACT_REF),
            ccc::uses("ctrl",      CONTROLLER_SVC_V1_CONTRACT_REF),
            ccc::uses("actuator",  ACTUATOR_SVC_V1_CONTRACT_REF),
            ccc::uses("telemetry", ROBOT_STATE_V1_CONTRACT_REF)
        );
    }

    sensor_svc::v1::ISensor2DClient sensor;
    controller_svc::v1::IWaypointControllerClient ctrl;
    actuator_svc::v1::IMotorActuatorClient actuator;
    robot_state::v1::ITelemetrySinkClient telemetry;

    bool init(ccc::Context& ctx, ccc::Config&) {
        sensor    = ctx.use<sensor_svc::v1::ISensor2DClient>("sensor");
        ctrl      = ctx.use<controller_svc::v1::IWaypointControllerClient>("ctrl");
        actuator  = ctx.use<actuator_svc::v1::IMotorActuatorClient>("actuator");
        telemetry = ctx.use<robot_state::v1::ITelemetrySinkClient>("telemetry");
        return sensor && ctrl && actuator && telemetry;
    }

    void tick(ccc::Context& ctx) {
        sensor_svc::v1::Scan2D scan{};
        if (!sensor.sample(&scan)) return;

        controller_svc::v1::Pose2D pose{scan.pos, scan.heading_rad};
        controller_svc::v1::DriveCmd drive{};
        if (!ctrl.compute(pose, &drive)) return;

        actuator_svc::v1::MotorCmd mcmd{drive.linear_mps, drive.angular_rps, 0.05f};
        actuator_svc::v1::ActuatorState st{};
        if (!actuator.apply(mcmd, &st)) return;

        robot_state::v1::RobotOdom odom{};
        odom.stamp = ctx.now_ns();
        odom.seq = scan.seq;
        odom.pos = st.pos;
        float half_yaw = 0.5f * st.yaw_rad;
        odom.orient = CccQuatf{std::cos(half_yaw), 0.0f, 0.0f, std::sin(half_yaw)};
        odom.vel = CccVec3f{drive.linear_mps, 0.0f, 0.0f};
        telemetry.on_odom(odom);
    }
};

CCC_REGISTER_PLUGIN(ControlLoop)
