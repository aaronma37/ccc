#include "ccc/plugin_cpp.hpp"
#include "point_cloud_v2.h"

using namespace point_cloud::v2;

struct IntensityFilterSvc {
    static constexpr const char* kName = "intensity_filter_svc";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("filter_svc", POINT_CLOUD_V2_CONTRACT_REF)
        );
    }

    uint64_t total_calls = 0;

    uint32_t filter(const Point3D* in_data, size_t in_len,
                    Point3D* out_data, size_t out_len,
                    float threshold) {
        ++total_calls;
        uint32_t out_n = 0;
        for (size_t i = 0; i < in_len && out_n < out_len; ++i) {
            if (in_data[i].intensity >= threshold) out_data[out_n++] = in_data[i];
        }
        return out_n;
    }

    bool init(ccc::Context& ctx, ccc::Config&) {
        ctx.info("intensity_filter_svc registered IPointFilter (C++ MEM_STATIC_ONLY)");
        return ctx.provide<IPointFilter>("filter_svc", this);
    }

    void shutdown(ccc::Context& ctx) { ctx.info("intensity_filter_svc shutdown"); }
};

CCC_REGISTER_PLUGIN(IntensityFilterSvc)
