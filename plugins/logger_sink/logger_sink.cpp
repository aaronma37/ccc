#include "ccc/plugin_cpp.hpp"
#include "point_cloud_v2.h"

#include <string>
#include <vector>

using namespace point_cloud::v2;

// Passive functional consumer (no tick(), no transport queues):
// Implements IPointCloudSink directly — works identically whether wired on the same
// thread or bridged across threads via auto-generated point_cloud_v2_tx -> point_cloud_v2_rx.
struct LoggerSink {
    static constexpr const char* kName = "logger_sink";
    static constexpr CccMemoryTier kTier = CCC_MEM_USES_HEAP;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("cloud_api", POINT_CLOUD_V2_CONTRACT_REF)
        );
    }

    ccc::Context ctx{nullptr};
    std::vector<uint32_t> frame_counts;

    bool on_cloud(PointCloudFrame frame) {
        frame_counts.push_back(frame.count);
        std::string msg = "Received frame #" + std::to_string(frame.frame_id) +
                          " with " + std::to_string(frame.count) + " filtered points";
        ctx.info(msg.c_str());
        return true;
    }

    bool init(ccc::Context& c, ccc::Config&) {
        ctx = c;
        ctx.info("logger_sink initialized as passive IPointCloudSink service (MEM_USES_HEAP)");
        return ctx.provide<IPointCloudSink>("cloud_api", this);
    }

    void shutdown(ccc::Context& c) {
        std::string msg = "logger_sink shutdown (total frames received: " +
                          std::to_string(frame_counts.size()) + ")";
        c.info(msg.c_str());
    }
};

CCC_REGISTER_PLUGIN(LoggerSink)
