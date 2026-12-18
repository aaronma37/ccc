#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ccc {

struct BlackboxPluginHash {
    std::string node_id;
    std::string plugin_basename;
    uint8_t sha256[32]{};
};

struct BlackboxNodeState {
    std::string id;
    uint32_t tier = 0;
    uint64_t rng_state = 0;
    uint64_t arena_offset = 0;
    std::vector<uint8_t> bytes;
};

struct BlackboxSnapshot {
    uint64_t virtual_clock_ns = 0;
    uint64_t tick = 0;
    std::vector<BlackboxNodeState> nodes;
};

struct BlackboxPacket {
    uint64_t tick = 0;
    uint64_t timestamp_ns = 0;
    std::string src_node;
    std::string src_port;
    std::vector<uint8_t> payload;
};

struct BlackboxBundle {
    uint64_t rng_seed = 0;
    uint64_t trigger_tick = 0;
    int32_t trigger_signal = 0; // 0 = non-signal (watchdog / manual), >0 = POSIX signal (e.g. SIGSEGV=11)
    std::string reason;
    std::string lua_topology;
    std::vector<BlackboxPluginHash> plugins;
    BlackboxSnapshot base_snapshot;
    std::vector<BlackboxPacket> packets;
};

// Computes SHA-256 of a file on disk (zero external dependencies).
bool sha256_file(const std::string& path, uint8_t out_hash[32], std::string& err);

// Serializes a BlackboxBundle into a flat CCCB v1 byte buffer.
void serialize_blackbox(const BlackboxBundle& bundle, std::vector<uint8_t>& out_bytes);

// Writes a BlackboxBundle to disk atomically/directly.
bool write_blackbox_file(const std::string& path,
                         const BlackboxBundle& bundle,
                         std::string& err);

// Reads and validates a CCCB v1 .blackbox file from disk.
bool read_blackbox_file(const std::string& path,
                        BlackboxBundle& out_bundle,
                        std::string& err);

// Async-signal-safe crash handler staging:
// Pre-allocates double-buffered staging slots so SIGSEGV/SIGABRT/SIGFPE/SIGBUS
// can write the latest staged .blackbox bundle using only POSIX open/write/close/_exit.
void install_blackbox_crash_handlers(const std::string& output_path);
void stage_blackbox_for_crash(const BlackboxBundle& bundle);
void uninstall_blackbox_crash_handlers();

} // namespace ccc
