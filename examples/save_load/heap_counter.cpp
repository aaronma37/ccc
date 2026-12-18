#include "ccc/plugin_cpp.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

// Tier-2 MEM_USES_HEAP plugin implementing explicit save_state / load_state hooks
struct HeapCounter {
    static constexpr const char* kName = "heap_counter";
    static constexpr CccMemoryTier kTier = CCC_MEM_USES_HEAP;

    std::vector<int64_t> history;

    void tick(ccc::Context& ctx) {
        int64_t next = history.empty() ? 1 : (history.back() + 2);
        history.push_back(next);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "heap_len=%zu last=%lld",
                      history.size(), static_cast<long long>(next));
        ctx.info(buf);
    }

    bool save_state(CccWriteBuffer* out) {
        uint64_t n = history.size();
        size_t need = sizeof(n) + n * sizeof(int64_t);
        if (need > out->capacity) return false;
        std::memcpy(out->data, &n, sizeof(n));
        if (n > 0) std::memcpy(out->data + sizeof(n), history.data(), n * sizeof(int64_t));
        out->size = need;
        return true;
    }

    bool load_state(CccReadBuffer* in) {
        uint64_t n = 0;
        if (in->size < sizeof(n)) return false;
        std::memcpy(&n, in->data, sizeof(n));
        if (in->size < sizeof(n) + n * sizeof(int64_t)) return false;
        history.resize(static_cast<size_t>(n));
        if (n > 0) std::memcpy(history.data(), in->data + sizeof(n), n * sizeof(int64_t));
        return true;
    }
};

CCC_REGISTER_PLUGIN(HeapCounter)
