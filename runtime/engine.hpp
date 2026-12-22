#pragma once

#include "blackbox.hpp"
#include "ccc/core_api.h"
#include "spsc_queue.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace ccc {

using ConfigValue = std::variant<int64_t, double, bool, std::string>;

struct ThreadSpec {
    std::string name;
    int priority = 0;
    int cpu = -1;
    double hz = 50.0;
    bool allow_heap = false;
    bool deterministic = false;
};

struct NodeSpec {
    std::string id;          // Unique instance name
    std::string plugin_path; // Path to .so
    std::string thread_name;
    uint32_t granted_caps = CCC_CAP_NONE;
    size_t max_host_mb = 16;
    double max_tick_ms = 0.0; // 0 = no deadline watchdog
    bool shadow = false;      // Live Shadow Mode (Ghost Node): isolated arena, hardware/IO caps forbidden
    std::map<std::string, ConfigValue> config;
};

struct WireSpec {
    std::string src_node;
    std::string src_port;
    std::string dst_node;
    std::string dst_port;
    std::string fallback_node; // Optional atomic fallback source node
    std::string fallback_port; // Optional atomic fallback source port
    size_t queue_depth = 64;
    OverflowPolicy overflow_policy = OverflowPolicy::DropNewest;
    bool allow_same_thread = false; // Opt-in waiver for same-thread CCC_PORT_OUT -> CCC_PORT_IN queue
};

struct VersionPolicySpec {
    std::string contract_name;
    std::string version;
    bool is_min_version = false; // false = deprecate (warn), true = min_version (error)
};

struct FaultInjectSpec {
    std::string src_node;
    std::string src_port;
    int drop_every = 0;   // Drop every N-th published message (e.g. 2 = 50%)
    int freeze_after = 0; // Stop forwarding after N messages (0 = disabled)
};

enum class BreakFieldType { F32, F64, U32, I32, U64, I64, U8, I8, U16, I16 };
enum class BreakCompareOp { Gt, Ge, Lt, Le, Eq, Ne };

struct BreakIfSpec {
    std::string src_node;
    std::string src_port;
    std::string field_name;     // POD field name (resolved from embedded IDL schema when offset/type omitted)
    size_t byte_offset = 0;
    bool has_explicit_offset = false;
    BreakFieldType field_type = BreakFieldType::F32;
    bool has_explicit_type = false;
    BreakCompareOp op = BreakCompareOp::Gt;
    double value = 0.0;
    std::string dump_path;      // Optional frozen arena snapshot output path
};

struct SystemSpec {
    std::vector<ThreadSpec> threads;
    std::vector<NodeSpec> nodes;
    std::vector<WireSpec> wires;
    std::vector<VersionPolicySpec> version_policies;
    std::vector<FaultInjectSpec> fault_injectors;
    std::vector<BreakIfSpec> breakpoints;
};

struct HotReloadSchedule {
    std::string node_id;
    std::string new_so_path;
    int at_tick = 0;
};

struct RunOptions {
    int max_ticks = 0;       // 0 = unlimited (until duration or SIGINT)
    int duration_ms = 0;     // 0 = unlimited
    bool validate_only = false;
    bool deterministic_replay = false; // Virtual clock + single-thread topological stepping
    uint64_t rng_seed = 0x123456789ABCDEF0ull;
    size_t max_plugin_bytes = 4u * 1024u * 1024u;
    std::string record_log_path;   // Record all port traffic to binary POD log
    std::string replay_log_path;   // Replay recorded port traffic (supports Boundary Replay)
    std::string save_snapshot_path;
    int save_at_tick = 0;
    std::string load_snapshot_path;
    int rewind_at_tick = 0;        // Rewind to saved ring-buffer snapshot at this tick
    int rewind_ticks_back = 0;     // How many ticks to rewind
    int replay_pace_ms = 0;        // Optional sleep per tick in --replay mode (e.g. 10ms for visual playback)
    int fast_forward_to_tick = 0;  // Run at max CPU speed until this tick before applying replay_pace_ms
    HotReloadSchedule hot_reload;  // Optional mid-run dlopen hot-reload
    bool enable_seccomp = false;   // Install per-thread seccomp-bpf filter matching granted_caps
    bool enable_rt = false;        // Apply PREEMPT_RT hooks (SCHED_FIFO, affinity, mlockall) with status log
    bool print_metrics = false;    // Print zero-alloc runtime health metrics summary at shutdown
    std::string verify_sig_pubkey; // Optional Ed25519 public key PEM for pre-dlopen verification
    std::vector<std::string> contracts_lock_paths; // Optional external contracts.lock files for standalone SDK repos
    std::string blackbox_out_path; // Optional .blackbox crash/post-mortem bundle output path
    size_t blackbox_window_ticks = 16; // Snapshot/packet rolling window for .blackbox bundles
    int blackbox_at_tick = 0;      // Optional explicit tick to write .blackbox bundle
    std::string lua_topology_source; // Embedded Layer 4 Lua source for .blackbox bundles
    const BlackboxBundle* replay_blackbox = nullptr; // Non-null when replaying an offline .blackbox bundle
};

class Engine {
public:
    Engine() = default;
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Verifies all plugins via ELF gatekeeper, loads with RTLD_LOCAL,
    // checks Layer 2 contract (name, version, sha256) allowlist & immutability,
    // deprecation/min_version policies, thread policies, capabilities,
    // port directions, required ports, and cycle-freedom.
    bool load_and_validate(const SystemSpec& spec,
                           std::vector<std::string>& errors,
                           size_t max_plugin_bytes = 4u * 1024u * 1024u,
                           const std::string& verify_sig_pubkey = "",
                           const std::vector<std::string>& contracts_lock_paths = {});

    // Executes init -> live threaded or deterministic replay tick loops -> shutdown.
    bool run(const RunOptions& opts, std::vector<std::string>& errors);

    // Save/Load full engine state (Tier-1 MEM_STATIC_ONLY arena memcpy + Tier-2 hooks).
    bool save_snapshot(const std::string& path, std::vector<std::string>& errors) const;
    bool load_snapshot(const std::string& path, std::vector<std::string>& errors);

    // Live in-place dlopen hot-reload preserving Tier-1 arena or Tier-2 hook state.
    bool hot_reload_node(const std::string& node_id,
                         const std::string& new_so_path,
                         std::vector<std::string>& errors);

    void unload();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace ccc
