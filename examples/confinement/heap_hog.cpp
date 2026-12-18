#include "ccc/plugin_cpp.hpp"

#include <cstdlib>
#include <vector>

// Demonstrates per-plugin max_host_mb soft (80%) and hard (100%) accounting.
struct HeapHogPlugin {
    static constexpr const char* kName = "heap_hog";
    static constexpr CccMemoryTier kTier = CCC_MEM_USES_HEAP;

    std::vector<void*> chunks;

    void tick(ccc::Context&) {
        // Allocate 300 KB per tick; with max_host_mb=1 (1024 KB):
        // tick 1: ~300 KB, tick 2: ~600 KB, tick 3: ~900 KB (>=80% soft warn), tick 4: >1024 KB (hard limit!)
        void* p = std::malloc(300u * 1024u);
        if (p) chunks.push_back(p);
    }

    void shutdown(ccc::Context&) {
        for (void* p : chunks) std::free(p);
        chunks.clear();
    }
};

CCC_REGISTER_PLUGIN(HeapHogPlugin)
