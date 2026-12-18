#include "ccc/plugin_cpp.hpp"
#include "point_cloud_v2.h"

using namespace point_cloud::v2;

// Active sensor producer on `sensor_rt`: invokes downstream IPointCloudSink directly
// via zero-overhead C vtable (no same-thread queue).
struct LidarSim {
    static constexpr const char* kName = "lidar_sim";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::uses("cloud_sink", POINT_CLOUD_V2_CONTRACT_REF)
        );
    }

    IPointCloudSinkClient cloud_sink;
    uint32_t frame_id = 0;
    int64_t points_per_frame = 16;

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        cloud_sink = ctx.use<IPointCloudSinkClient>("cloud_sink");
        points_per_frame = cfg.i64("points_per_frame", 16);
        if (points_per_frame > 32) points_per_frame = 32;
        if (points_per_frame < 1) points_per_frame = 1;
        ctx.info("lidar_sim initialized with IPointCloudSink (C++ MEM_STATIC_ONLY)");
        return cloud_sink.valid();
    }

    void tick(ccc::Context& ctx) {
        PointCloudFrame frame{};
        frame.timestamp_ns = ctx.now_ns();
        frame.frame_id = ++frame_id;
        frame.count = static_cast<uint32_t>(points_per_frame);
        for (uint32_t i = 0; i < frame.count; ++i) {
            frame.points[i] = {
                static_cast<float>(i) * 0.5f,
                static_cast<float>(frame_id % 10) * 0.1f,
                1.0f,
                (i % 2 == 0) ? 0.9f : 0.2f,
            };
        }
        cloud_sink.on_cloud(frame);
    }

    void shutdown(ccc::Context& ctx) { ctx.info("lidar_sim shutdown"); }
};

CCC_REGISTER_PLUGIN(LidarSim)
