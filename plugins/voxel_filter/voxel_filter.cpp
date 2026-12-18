#include "ccc/plugin_cpp.hpp"
#include "point_cloud_v2.h"

using namespace point_cloud::v2;

// Passive functional service (no tick(), no transport queues):
// Receives PointCloudFrames via IPointCloudSink, filters via IPointFilter,
// and forwards downstream via IPointCloudSink (same-thread vtable or auto-generated tx bridge).
struct VoxelFilter {
    static constexpr const char* kName = "voxel_filter";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("cloud_in", POINT_CLOUD_V2_CONTRACT_REF),
            ccc::uses("filter_algo", POINT_CLOUD_V2_CONTRACT_REF),
            ccc::uses("cloud_out", POINT_CLOUD_V2_CONTRACT_REF)
        );
    }

    IPointFilterClient filter_algo;
    IPointCloudSinkClient cloud_out;
    float threshold = 0.5f;

    bool on_cloud(PointCloudFrame in_frame) {
        PointCloudFrame out_frame{};
        out_frame.timestamp_ns = in_frame.timestamp_ns;
        out_frame.frame_id = in_frame.frame_id;
        const size_t in_count = (in_frame.count <= 32) ? in_frame.count : 32;
        out_frame.count = filter_algo.filter(in_frame.points, in_count, out_frame.points, 32, threshold);
        return cloud_out.on_cloud(out_frame);
    }

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        filter_algo = ctx.use<IPointFilterClient>("filter_algo");
        cloud_out = ctx.use<IPointCloudSinkClient>("cloud_out");
        threshold = static_cast<float>(cfg.f64("intensity_threshold", 0.5));
        ctx.info("voxel_filter initialized as passive IPointCloudSink service (C++ MEM_STATIC_ONLY)");
        return filter_algo && cloud_out && ctx.provide<IPointCloudSink>("cloud_in", this);
    }

    void shutdown(ccc::Context& ctx) { ctx.info("voxel_filter shutdown"); }
};

CCC_REGISTER_PLUGIN(VoxelFilter)
