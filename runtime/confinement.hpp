#pragma once

#include "ccc/core_api.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ccc {

struct PluginAllocTracker {
    const char* node_id = "";
    CccMemoryTier tier = CCC_MEM_STATIC_ONLY;
    size_t hard_limit_bytes = 0;
    size_t soft_limit_bytes = 0;
    std::atomic<size_t> live_bytes{0};
    std::atomic<bool> soft_warned{false};
    std::atomic<bool> hard_tripped{false};
    std::atomic<bool> init_only_tripped{false};
};

// Activates per-plugin heap accounting & MEM_INIT_ONLY tick-time allocation trap
// on the current thread for the lifetime of this guard.
class PluginAllocGuard {
public:
    PluginAllocGuard(PluginAllocTracker* tracker, bool in_tick);
    ~PluginAllocGuard();

    PluginAllocGuard(const PluginAllocGuard&) = delete;
    PluginAllocGuard& operator=(const PluginAllocGuard&) = delete;

private:
    PluginAllocTracker* prev_tracker_ = nullptr;
    bool prev_in_tick_ = false;
};

// Temporarily pauses plugin allocation attribution while executing Layer 1 host callbacks
// (e.g., cb_log, cb_port_publish recording) called from inside a plugin.
class HostAllocPauseGuard {
public:
    HostAllocPauseGuard();
    ~HostAllocPauseGuard();

    HostAllocPauseGuard(const HostAllocPauseGuard&) = delete;
    HostAllocPauseGuard& operator=(const HostAllocPauseGuard&) = delete;

private:
    PluginAllocTracker* prev_tracker_ = nullptr;
    bool prev_in_tick_ = false;
};

// Swaps the thread-local active PluginAllocTracker and returns the previous one
// (preserving tl_in_tick so MEM_INIT_ONLY traps remain enforced on the callee).
PluginAllocTracker* swap_thread_alloc_tracker(PluginAllocTracker* next_tracker);

// Installs a per-thread Linux seccomp-bpf syscall filter matching the union of
// Layer 4 granted_caps for all nodes assigned to this worker thread.
// Blocked syscalls return EPERM cleanly.
bool install_thread_seccomp_bpf(uint32_t granted_caps,
                                const std::string& thread_name,
                                std::string& err);

// Optional Ed25519 CI plugin signing & pre-dlopen verification.
// Detached signature is stored as 64 raw bytes at "<so_path>.sig".
bool sign_plugin_ed25519(const std::string& privkey_pem_path,
                         const std::string& so_path,
                         std::string& err);

bool verify_plugin_ed25519(const std::string& pubkey_pem_path,
                           const std::string& so_path,
                           std::string& err);

} // namespace ccc
