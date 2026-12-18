#include "ccc/plugin_cpp.hpp"
#include "controller_svc.h"

#include <cmath>

using namespace controller_svc::v1;

// Passive functional service plugin (no tick() loop — called directly via vtable).
struct WaypointCtrlSvc {
    static constexpr const char* kName = "waypoint_ctrl_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("ctrl_api", CONTROLLER_SVC_V1_CONTRACT_REF)
        );
    }

    float goal_x = 5.0f;
    float goal_y = 2.0f;
    float kp_lin = 0.8f;
    float kp_ang = 2.0f;

    bool compute(Pose2D pose, DriveCmd* out_cmd) {
        if (!out_cmd) return false;
        const float dx = goal_x - pose.pos.x;
        const float dy = goal_y - pose.pos.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float desired_yaw = std::atan2(dy, dx);
        const float yaw_err = desired_yaw - pose.heading_rad;

        float v = kp_lin * dist;
        if (v > 1.5f) v = 1.5f;
        float w = kp_ang * yaw_err;
        if (w > 2.0f) w = 2.0f;
        if (w < -2.0f) w = -2.0f;

        out_cmd->linear_mps = v;
        out_cmd->angular_rps = w;
        return true;
    }

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        goal_x = static_cast<float>(cfg.f64("goal_x", 5.0));
        goal_y = static_cast<float>(cfg.f64("goal_y", 2.0));
        kp_lin = static_cast<float>(cfg.f64("kp_lin", 0.8));
        kp_ang = static_cast<float>(cfg.f64("kp_ang", 2.0));
        return ctx.provide<IWaypointController>("ctrl_api", this);
    }
};

CCC_REGISTER_PLUGIN(WaypointCtrlSvc)
