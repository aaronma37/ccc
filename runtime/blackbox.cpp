#include "blackbox.hpp"

#include "../tools/ccc_idl/sha256.hpp"

#include <atomic>
#include <csignal>
#include <cstring>
#include <fstream>

#if defined(__linux__) || defined(__unix__)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace ccc {

namespace {

constexpr uint32_t kBlackboxMagic = 0x42434343u; // "CCCB"
constexpr uint32_t kBlackboxVersion = 1u;
constexpr size_t kHeaderSize = 28; // magic(4) + ver(4) + seed(8) + trigger_tick(8) + signal(4)

template <typename T>
void append_pod(std::vector<uint8_t>& buf, const T& v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

void append_bytes(std::vector<uint8_t>& buf, const void* data, size_t len) {
    if (len == 0) return;
    const auto* p = static_cast<const uint8_t*>(data);
    buf.insert(buf.end(), p, p + len);
}

void append_string(std::vector<uint8_t>& buf, const std::string& s) {
    uint32_t len = static_cast<uint32_t>(s.size());
    append_pod(buf, len);
    append_bytes(buf, s.data(), s.size());
}

struct ByteReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    template <typename T>
    bool read_pod(T& out) {
        if (pos + sizeof(T) > size) return false;
        std::memcpy(&out, data + pos, sizeof(T));
        pos += sizeof(T);
        return true;
    }

    bool read_bytes(void* dst, size_t len) {
        if (pos + len > size) return false;
        if (len > 0) std::memcpy(dst, data + pos, len);
        pos += len;
        return true;
    }

    bool read_string(std::string& out) {
        uint32_t len = 0;
        if (!read_pod(len)) return false;
        if (pos + len > size) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    }
};

// Async-signal-safe double-buffered crash staging state.
struct CrashStagingState {
    std::vector<uint8_t> buffers[2];
    std::atomic<int> active_idx{-1}; // -1 = nothing staged yet
    std::atomic<size_t> active_len{0};
    char out_path[512]{};
    std::atomic<bool> installed{false};
};

CrashStagingState g_crash_state;

#if defined(__linux__) || defined(__unix__)
void write_all_raw(int fd, const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(fd, data + off, len - off);
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
}

void blackbox_crash_signal_handler(int sig) {
    const int idx = g_crash_state.active_idx.load(std::memory_order_acquire);
    const size_t len = g_crash_state.active_len.load(std::memory_order_acquire);
    if (idx >= 0 && idx <= 1 && len >= kHeaderSize && g_crash_state.out_path[0] != '\0') {
        const uint8_t* buf = g_crash_state.buffers[idx].data();
        if (buf && g_crash_state.buffers[idx].size() >= len) {
            int fd = ::open(g_crash_state.out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) {
                // Copy fixed 28-byte header to stack and stamp trigger_signal at offset 24
                uint8_t hdr[kHeaderSize];
                std::memcpy(hdr, buf, kHeaderSize);
                int32_t sig32 = static_cast<int32_t>(sig);
                std::memcpy(hdr + 24, &sig32, sizeof(sig32));
                write_all_raw(fd, hdr, kHeaderSize);
                write_all_raw(fd, buf + kHeaderSize, len - kHeaderSize);
                ::close(fd);

                static const char kMsgPrefix[] = "[BLACKBOX] Async-signal-safe crash bundle written: ";
                static const char kNewline[] = "\n";
                write_all_raw(STDERR_FILENO, reinterpret_cast<const uint8_t*>(kMsgPrefix), sizeof(kMsgPrefix) - 1);
                size_t plen = 0;
                while (plen < sizeof(g_crash_state.out_path) && g_crash_state.out_path[plen] != '\0') ++plen;
                write_all_raw(STDERR_FILENO, reinterpret_cast<const uint8_t*>(g_crash_state.out_path), plen);
                write_all_raw(STDERR_FILENO, reinterpret_cast<const uint8_t*>(kNewline), 1);
            }
        }
    }
    ::_exit(128 + sig);
}
#endif

} // namespace

bool sha256_file(const std::string& path, uint8_t out_hash[32], std::string& err) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        err = "Cannot open file for SHA-256: " + path;
        return false;
    }
    Sha256 hasher;
    uint8_t chunk[8192];
    while (ifs.good()) {
        ifs.read(reinterpret_cast<char*>(chunk), sizeof(chunk));
        std::streamsize n = ifs.gcount();
        if (n > 0) hasher.update(chunk, static_cast<size_t>(n));
    }
    auto d = hasher.digest();
    std::memcpy(out_hash, d.data(), 32);
    return true;
}

void serialize_blackbox(const BlackboxBundle& bundle, std::vector<uint8_t>& out_bytes) {
    out_bytes.clear();
    out_bytes.reserve(4096 + bundle.lua_topology.size() + bundle.packets.size() * 64);

    // Fixed 28-byte header
    append_pod(out_bytes, kBlackboxMagic);
    append_pod(out_bytes, kBlackboxVersion);
    append_pod(out_bytes, bundle.rng_seed);
    append_pod(out_bytes, bundle.trigger_tick);
    append_pod(out_bytes, bundle.trigger_signal);

    // Reason & embedded Layer 4 Lua topology
    append_string(out_bytes, bundle.reason);
    append_string(out_bytes, bundle.lua_topology);

    // Plugin SHA-256 manifest
    uint32_t pcount = static_cast<uint32_t>(bundle.plugins.size());
    append_pod(out_bytes, pcount);
    for (const auto& p : bundle.plugins) {
        append_string(out_bytes, p.node_id);
        append_string(out_bytes, p.plugin_basename);
        append_bytes(out_bytes, p.sha256, 32);
    }

    // Base save-state snapshot (t - N)
    append_pod(out_bytes, bundle.base_snapshot.virtual_clock_ns);
    append_pod(out_bytes, bundle.base_snapshot.tick);
    uint64_t ncount = bundle.base_snapshot.nodes.size();
    append_pod(out_bytes, ncount);
    for (const auto& ns : bundle.base_snapshot.nodes) {
        append_string(out_bytes, ns.id);
        append_pod(out_bytes, ns.tier);
        append_pod(out_bytes, ns.rng_state);
        append_pod(out_bytes, ns.arena_offset);
        uint64_t blen = ns.bytes.size();
        append_pod(out_bytes, blen);
        append_bytes(out_bytes, ns.bytes.data(), ns.bytes.size());
    }

    // Recorded port inputs [base_tick + 1 .. trigger_tick]
    uint64_t pkt_count = bundle.packets.size();
    append_pod(out_bytes, pkt_count);
    for (const auto& pkt : bundle.packets) {
        append_pod(out_bytes, pkt.tick);
        append_pod(out_bytes, pkt.timestamp_ns);
        append_string(out_bytes, pkt.src_node);
        append_string(out_bytes, pkt.src_port);
        uint32_t plen = static_cast<uint32_t>(pkt.payload.size());
        append_pod(out_bytes, plen);
        append_bytes(out_bytes, pkt.payload.data(), pkt.payload.size());
    }
}

bool write_blackbox_file(const std::string& path,
                         const BlackboxBundle& bundle,
                         std::string& err) {
    std::vector<uint8_t> bytes;
    serialize_blackbox(bundle, bytes);
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) {
        err = "Cannot open .blackbox file for writing: " + path;
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!ofs.good()) {
        err = "Failed writing .blackbox file: " + path;
        return false;
    }
    return true;
}

bool read_blackbox_file(const std::string& path,
                        BlackboxBundle& out_bundle,
                        std::string& err) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        err = "Cannot open .blackbox file for reading: " + path;
        return false;
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ByteReader rd{raw.data(), raw.size(), 0};

    uint32_t magic = 0;
    uint32_t ver = 0;
    if (!rd.read_pod(magic) || !rd.read_pod(ver) || magic != kBlackboxMagic || ver != kBlackboxVersion) {
        err = "Invalid .blackbox header magic or version: " + path;
        return false;
    }
    if (!rd.read_pod(out_bundle.rng_seed) ||
        !rd.read_pod(out_bundle.trigger_tick) ||
        !rd.read_pod(out_bundle.trigger_signal) ||
        !rd.read_string(out_bundle.reason) ||
        !rd.read_string(out_bundle.lua_topology)) {
        err = "Truncated .blackbox metadata: " + path;
        return false;
    }

    uint32_t pcount = 0;
    if (!rd.read_pod(pcount)) { err = "Truncated .blackbox plugin table"; return false; }
    out_bundle.plugins.clear();
    out_bundle.plugins.reserve(pcount);
    for (uint32_t i = 0; i < pcount; ++i) {
        BlackboxPluginHash ph;
        if (!rd.read_string(ph.node_id) ||
            !rd.read_string(ph.plugin_basename) ||
            !rd.read_bytes(ph.sha256, 32)) {
            err = "Truncated .blackbox plugin entry";
            return false;
        }
        out_bundle.plugins.push_back(std::move(ph));
    }

    uint64_t ncount = 0;
    if (!rd.read_pod(out_bundle.base_snapshot.virtual_clock_ns) ||
        !rd.read_pod(out_bundle.base_snapshot.tick) ||
        !rd.read_pod(ncount)) {
        err = "Truncated .blackbox snapshot header";
        return false;
    }
    out_bundle.base_snapshot.nodes.clear();
    out_bundle.base_snapshot.nodes.reserve(static_cast<size_t>(ncount));
    for (uint64_t i = 0; i < ncount; ++i) {
        BlackboxNodeState ns;
        uint64_t blen = 0;
        if (!rd.read_string(ns.id) ||
            !rd.read_pod(ns.tier) ||
            !rd.read_pod(ns.rng_state) ||
            !rd.read_pod(ns.arena_offset) ||
            !rd.read_pod(blen)) {
            err = "Truncated .blackbox node state";
            return false;
        }
        ns.bytes.resize(static_cast<size_t>(blen));
        if (!rd.read_bytes(ns.bytes.data(), ns.bytes.size())) {
            err = "Truncated .blackbox node arena bytes";
            return false;
        }
        out_bundle.base_snapshot.nodes.push_back(std::move(ns));
    }

    uint64_t pkt_count = 0;
    if (!rd.read_pod(pkt_count)) { err = "Truncated .blackbox packet count"; return false; }
    out_bundle.packets.clear();
    out_bundle.packets.reserve(static_cast<size_t>(pkt_count));
    for (uint64_t i = 0; i < pkt_count; ++i) {
        BlackboxPacket pkt;
        uint32_t plen = 0;
        if (!rd.read_pod(pkt.tick) ||
            !rd.read_pod(pkt.timestamp_ns) ||
            !rd.read_string(pkt.src_node) ||
            !rd.read_string(pkt.src_port) ||
            !rd.read_pod(plen)) {
            err = "Truncated .blackbox packet header";
            return false;
        }
        pkt.payload.resize(plen);
        if (!rd.read_bytes(pkt.payload.data(), pkt.payload.size())) {
            err = "Truncated .blackbox packet payload";
            return false;
        }
        out_bundle.packets.push_back(std::move(pkt));
    }

    return true;
}

void install_blackbox_crash_handlers(const std::string& output_path) {
    g_crash_state.active_idx.store(-1, std::memory_order_release);
    g_crash_state.active_len.store(0, std::memory_order_release);
    std::memset(g_crash_state.out_path, 0, sizeof(g_crash_state.out_path));
    std::strncpy(g_crash_state.out_path, output_path.c_str(), sizeof(g_crash_state.out_path) - 1);

#if defined(__linux__) || defined(__unix__)
    struct sigaction sa{};
    sa.sa_handler = blackbox_crash_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
#endif
    g_crash_state.installed.store(true, std::memory_order_release);
}

void stage_blackbox_for_crash(const BlackboxBundle& bundle) {
    if (!g_crash_state.installed.load(std::memory_order_acquire)) return;
    const int cur = g_crash_state.active_idx.load(std::memory_order_relaxed);
    const int next = (cur == 0) ? 1 : 0;
    serialize_blackbox(bundle, g_crash_state.buffers[next]);
    g_crash_state.active_len.store(g_crash_state.buffers[next].size(), std::memory_order_release);
    g_crash_state.active_idx.store(next, std::memory_order_release);
}

void uninstall_blackbox_crash_handlers() {
    if (!g_crash_state.installed.exchange(false, std::memory_order_acq_rel)) return;
#if defined(__linux__) || defined(__unix__)
    std::signal(SIGSEGV, SIG_DFL);
    std::signal(SIGABRT, SIG_DFL);
    std::signal(SIGFPE, SIG_DFL);
    std::signal(SIGBUS, SIG_DFL);
#endif
    g_crash_state.active_idx.store(-1, std::memory_order_release);
}

} // namespace ccc
