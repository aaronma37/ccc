#include "ccc/plugin_cpp.hpp"
#include <cstdio>

// Privileged CAP_WIRE_TAP plugin: records ALL traffic without importing ANY Layer 2 contract!
struct WireTapRec {
    static constexpr const char* kName = "wire_tap_rec";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;
    static constexpr uint32_t kCaps = CCC_CAP_WIRE_TAP;

    uint64_t tapped_count = 0;
    const CccCoreApi* saved_core = nullptr;

    static void on_tap(void* user_ctx, const CccWireTapRecord* rec) {
        auto* self = static_cast<WireTapRec*>(user_ctx);
        ++self->tapped_count;
        char buf[160];
        std::snprintf(buf, sizeof(buf), "tapped #%llu %s.%s (%s@%s, %zu bytes)",
                      static_cast<unsigned long long>(self->tapped_count),
                      rec->src_node, rec->src_port,
                      rec->contract_name, rec->contract_version, rec->byte_len);
        self->saved_core->log(self->saved_core->host_ctx, CCC_LOG_INFO, buf);
    }

    bool init(ccc::Context& ctx, ccc::Config&) {
        // Keep raw core pointer via a tiny trick? Even cleaner: just log summary in tick/shutdown!
        return ctx.register_wire_tap(&on_tap_quiet, this);
    }

    static void on_tap_quiet(void* user_ctx, const CccWireTapRecord* rec) {
        auto* self = static_cast<WireTapRec*>(user_ctx);
        ++self->tapped_count;
        (void)rec;
    }

    void shutdown(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "wire_tap_rec captured %llu packets (zero Layer 2 imports)",
                      static_cast<unsigned long long>(tapped_count));
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(WireTapRec)
