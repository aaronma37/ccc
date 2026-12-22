#include "engine.hpp"

#include "approved_contracts.h"
#include "confinement.hpp"
#include "elf_verifier.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

struct CccConfigView {
    const std::map<std::string, ccc::ConfigValue>* values = nullptr;
};

namespace ccc {

namespace {

std::atomic<bool> g_stop_requested{false};

void signal_handler(int) {
    g_stop_requested.store(true);
}

std::string hash_to_hex(const uint8_t h[32]) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (int i = 0; i < 32; ++i) oss << std::setw(2) << static_cast<int>(h[i]);
    return oss.str();
}

int parse_version_num(const char* v) {
    if (!v || v[0] != 'v') return -1;
    return std::atoi(v + 1);
}

struct ExternalContract {
    std::string name;
    std::string version;
    uint8_t sha256[32]{};
};

bool hex_to_hash32(const std::string& hex, uint8_t out[32]) {
    if (hex.size() != 64) return false;
    for (size_t i = 0; i < 32; ++i) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        int hi = nibble(hex[2 * i]);
        int lo = nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool load_external_contracts_lock(const std::string& path,
                                  std::vector<ExternalContract>& out,
                                  std::vector<std::string>& errors) {
    std::ifstream ifs(path);
    if (!ifs) {
        errors.push_back("Cannot open --contracts-lock file: " + path);
        return false;
    }
    std::string line;
    int lineno = 0;
    while (std::getline(ifs, line)) {
        ++lineno;
        auto hash_pos = line.find('#');
        if (hash_pos != std::string::npos) line = line.substr(0, hash_pos);
        std::istringstream iss(line);
        std::string name, ver, hex;
        if (!(iss >> name)) continue;
        if (!(iss >> ver >> hex)) {
            errors.push_back("Malformed contracts.lock at line " + std::to_string(lineno));
            return false;
        }
        ExternalContract ec;
        ec.name = name;
        ec.version = ver;
        if (!hex_to_hash32(hex, ec.sha256)) {
            errors.push_back("Invalid SHA-256 hex in contracts.lock at line " + std::to_string(lineno));
            return false;
        }
        out.push_back(std::move(ec));
    }
    return true;
}

const CccApprovedContract* find_approved_contract(const uint8_t h[32]) {
    for (size_t i = 0; i < CCC_APPROVED_CONTRACT_COUNT; ++i) {
        if (std::memcmp(CCC_APPROVED_CONTRACTS[i].sha256, h, 32) == 0) {
            return &CCC_APPROVED_CONTRACTS[i];
        }
    }
    return nullptr;
}

const char* log_level_str(CccLogLevel lvl) {
    switch (lvl) {
        case CCC_LOG_DEBUG: return "DEBUG";
        case CCC_LOG_INFO:  return "INFO";
        case CCC_LOG_WARN:  return "WARN";
        case CCC_LOG_ERROR: return "ERROR";
    }
    return "INFO";
}

uint64_t splitmix64_next(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

uint64_t fnv1a_64(const std::string& s) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

// ============================================================================
// Lock-Free RT Logging (Zero-Alloc, Zero-Mutex on RT Worker Threads)
// ============================================================================
struct RtLogEntry {
    uint64_t timestamp_ns = 0;
    char prefix[32]{};
    char tag[48]{};
    char msg[256]{};
};

class RtLogRing {
public:
    static constexpr size_t kCapacity = 256;
    static constexpr size_t kMask = kCapacity - 1;

    RtLogRing() : slots_(kCapacity) {}

    bool push(uint64_t ts_ns, const char* prefix, const char* tag, const char* msg) {
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        const uint64_t head = head_.load(std::memory_order_acquire);
        if ((tail - head) >= kCapacity) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        RtLogEntry& e = slots_[static_cast<size_t>(tail & kMask)];
        e.timestamp_ns = ts_ns;
        std::snprintf(e.prefix, sizeof(e.prefix), "%s", prefix ? prefix : "INFO");
        std::snprintf(e.tag, sizeof(e.tag), "%s", tag ? tag : "");
        std::snprintf(e.msg, sizeof(e.msg), "%s", msg ? msg : "");
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool try_pop(RtLogEntry& out) {
        const uint64_t head = head_.load(std::memory_order_relaxed);
        const uint64_t tail = tail_.load(std::memory_order_acquire);
        if (head == tail) return false;
        out = slots_[static_cast<size_t>(head & kMask)];
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    uint64_t dropped_count() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::vector<RtLogEntry> slots_;
    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};
    alignas(64) std::atomic<uint64_t> dropped_{0};
};

thread_local RtLogRing* tl_rt_log_ring = nullptr;
thread_local int tl_worker_stop_fd = -1;

int cb_get_stop_fd(void* /*host_ctx*/) {
    return tl_worker_stop_fd;
}

class RtLogWriter {
public:
    void register_ring(RtLogRing* ring) {
        rings_.push_back(ring);
    }

    void start() {
        stop_.store(false, std::memory_order_relaxed);
        writer_ = std::thread([this]() {
            RtLogEntry entry;
            while (!stop_.load(std::memory_order_acquire)) {
                if (!drain_once(entry)) {
                    std::this_thread::sleep_for(std::chrono::microseconds(500));
                }
            }
            // Final complete drain after all producers have joined
            while (drain_once(entry)) {}
            std::cout.flush();
        });
    }

    void stop_and_drain() {
        stop_.store(true, std::memory_order_release);
        if (writer_.joinable()) writer_.join();
    }

    uint64_t total_dropped() const {
        uint64_t d = 0;
        for (const RtLogRing* r : rings_) d += r->dropped_count();
        return d;
    }

private:
    bool drain_once(RtLogEntry& entry) {
        bool any = false;
        for (RtLogRing* r : rings_) {
            while (r->try_pop(entry)) {
                any = true;
                if (entry.tag[0] != '\0') {
                    std::cout << "[" << entry.prefix << "] [" << entry.tag << "] "
                              << entry.msg << "\n";
                } else {
                    std::cout << "[" << entry.prefix << "] " << entry.msg << "\n";
                }
            }
        }
        return any;
    }

    std::vector<RtLogRing*> rings_;
    std::atomic<bool> stop_{false};
    std::thread writer_;
};

void emit_rt_or_sync_log(const char* prefix, const char* tag, const char* msg) {
    if (tl_rt_log_ring != nullptr) {
        tl_rt_log_ring->push(0, prefix, tag, msg);
        return;
    }
    if (tag && tag[0] != '\0') {
        std::cout << "[" << prefix << "] [" << tag << "] " << (msg ? msg : "") << "\n";
    } else {
        std::cout << "[" << prefix << "] " << (msg ? msg : "") << "\n";
    }
}

// ============================================================================
// Zero-Alloc Runtime Health Metrics (Per-Node WCET/Jitter + Per-Thread Overruns)
// ============================================================================
struct NodeMetrics {
    static constexpr size_t kSampleCap = 1024;
    std::atomic<uint64_t> ticks{0};
    std::atomic<uint64_t> total_tick_ns{0};
    std::atomic<uint64_t> min_tick_ns{UINT64_MAX};
    std::atomic<uint64_t> max_tick_ns{0};
    std::atomic<uint64_t> deadline_misses{0};
    std::array<uint64_t, kSampleCap> samples{};
    std::atomic<uint64_t> sample_count{0};

    void record_tick(uint64_t elapsed_ns) {
        const uint64_t idx = ticks.fetch_add(1, std::memory_order_relaxed);
        total_tick_ns.fetch_add(elapsed_ns, std::memory_order_relaxed);
        uint64_t cur_min = min_tick_ns.load(std::memory_order_relaxed);
        while (elapsed_ns < cur_min &&
               !min_tick_ns.compare_exchange_weak(cur_min, elapsed_ns, std::memory_order_relaxed)) {}
        uint64_t cur_max = max_tick_ns.load(std::memory_order_relaxed);
        while (elapsed_ns > cur_max &&
               !max_tick_ns.compare_exchange_weak(cur_max, elapsed_ns, std::memory_order_relaxed)) {}
        samples[static_cast<size_t>(idx % kSampleCap)] = elapsed_ns;
        const uint64_t sc = sample_count.load(std::memory_order_relaxed);
        if (sc < kSampleCap) sample_count.store(sc + 1, std::memory_order_relaxed);
    }

    uint64_t compute_p99_ns() const {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(
            sample_count.load(std::memory_order_relaxed), kSampleCap));
        if (n == 0) return 0;
        std::vector<uint64_t> sorted(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(n));
        std::sort(sorted.begin(), sorted.end());
        size_t p99_idx = (n * 99) / 100;
        if (p99_idx >= n) p99_idx = n - 1;
        return sorted[p99_idx];
    }
};

struct ThreadMetrics {
    std::atomic<uint64_t> ticks{0};
    std::atomic<uint64_t> overruns{0};
};

struct WireMetricRecord {
    std::string src_node;
    std::string src_port;
    std::string dst_node;
    std::string dst_port;
    std::shared_ptr<SpscRingQueue> queue;
};

#if defined(__linux__)
inline uint64_t timespec_to_ns(const struct timespec& ts) {
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

inline void timespec_add_ns(struct timespec& ts, uint64_t ns) {
    ts.tv_sec += static_cast<time_t>(ns / 1000000000ull);
    ts.tv_nsec += static_cast<long>(ns % 1000000000ull);
    if (ts.tv_nsec >= 1000000000l) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000l;
    }
}

void apply_process_mlockall(bool verbose) {
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == 0) {
        if (verbose) {
            std::cout << "[RT] mlockall(MCL_CURRENT | MCL_FUTURE) locked process memory.\n";
        }
    } else if (verbose) {
        std::cout << "[RT] mlockall fallback (unprivileged: " << std::strerror(errno) << ").\n";
    }
}

void apply_thread_rt_policy(const ThreadSpec& tspec, bool verbose) {
    if (tspec.cpu >= 0) {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(tspec.cpu, &cpuset);
        int rc = pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
        if (verbose) {
            char msg[192];
            if (rc == 0) {
                std::snprintf(msg, sizeof(msg), "Thread '%s' pinned to CPU %d.", tspec.name.c_str(), tspec.cpu);
            } else {
                std::snprintf(msg, sizeof(msg), "Thread '%s' CPU %d affinity fallback (%s).",
                              tspec.name.c_str(), tspec.cpu, std::strerror(rc));
            }
            emit_rt_or_sync_log("RT", "", msg);
        }
    }
    if (tspec.priority > 0) {
        const int pmin = sched_get_priority_min(SCHED_FIFO);
        const int pmax = sched_get_priority_max(SCHED_FIFO);
        int clamped = std::clamp(tspec.priority, pmin, pmax);
        struct sched_param sp{};
        sp.sched_priority = clamped;
        int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        if (verbose) {
            char msg[192];
            if (rc == 0) {
                std::snprintf(msg, sizeof(msg), "Thread '%s' set to SCHED_FIFO priority %d.",
                              tspec.name.c_str(), clamped);
            } else {
                std::snprintf(msg, sizeof(msg), "Thread '%s' SCHED_FIFO(%d) fallback (unprivileged: %s).",
                              tspec.name.c_str(), clamped, std::strerror(rc));
            }
            emit_rt_or_sync_log("RT", "", msg);
        }
    }
}
#endif

struct WireTapSub {
    CccWireTapCallback cb = nullptr;
    void* user_ctx = nullptr;
};

struct RecordedPacket {
    uint64_t tick = 0;
    uint64_t timestamp_ns = 0;
    std::string src_node;
    std::string src_port;
    std::vector<uint8_t> payload;
};

struct RuntimeShared {
    bool replay_mode = false;
    std::atomic<uint64_t> virtual_clock_ns{0};
    std::atomic<uint64_t> current_tick{0};

    std::mutex tap_mu;
    std::vector<WireTapSub> wire_taps;

    std::mutex rec_mu;
    bool recording = false;
    std::vector<RecordedPacket> recorded_packets;

    // Conditional wire breakpoint (break_if) frozen state
    std::atomic<bool> breakpoint_hit{false};
    std::mutex bp_mu;
    uint64_t bp_tick = 0;
    uint64_t bp_timestamp_ns = 0;
    std::string bp_src_node;
    std::string bp_src_port;
    std::string bp_summary;
    std::string bp_dump_path;
    std::vector<uint8_t> bp_payload;
};

struct ActiveBreakpoint {
    std::string field_name;
    size_t byte_offset = 0;
    BreakFieldType field_type = BreakFieldType::F32;
    BreakCompareOp op = BreakCompareOp::Gt;
    double value = 0.0;
    std::string dump_path;
};

size_t break_field_size(BreakFieldType t) {
    switch (t) {
        case BreakFieldType::U8:
        case BreakFieldType::I8:  return 1;
        case BreakFieldType::U16:
        case BreakFieldType::I16: return 2;
        case BreakFieldType::U32:
        case BreakFieldType::I32:
        case BreakFieldType::F32: return 4;
        case BreakFieldType::U64:
        case BreakFieldType::I64:
        case BreakFieldType::F64: return 8;
    }
    return 4;
}

const char* break_op_str(BreakCompareOp op) {
    switch (op) {
        case BreakCompareOp::Gt: return ">";
        case BreakCompareOp::Ge: return ">=";
        case BreakCompareOp::Lt: return "<";
        case BreakCompareOp::Le: return "<=";
        case BreakCompareOp::Eq: return "==";
        case BreakCompareOp::Ne: return "!=";
    }
    return ">";
}

bool parse_primitive_layout(const std::string& type_str,
                            size_t& out_size,
                            size_t& out_align,
                            bool& out_is_scalar,
                            BreakFieldType& out_bft) {
    out_is_scalar = true;
    if (type_str == "u8" || type_str == "bool") { out_size = 1; out_align = 1; out_bft = BreakFieldType::U8; return true; }
    if (type_str == "i8")  { out_size = 1; out_align = 1; out_bft = BreakFieldType::I8;  return true; }
    if (type_str == "u16") { out_size = 2; out_align = 2; out_bft = BreakFieldType::U16; return true; }
    if (type_str == "i16") { out_size = 2; out_align = 2; out_bft = BreakFieldType::I16; return true; }
    if (type_str == "u32") { out_size = 4; out_align = 4; out_bft = BreakFieldType::U32; return true; }
    if (type_str == "i32") { out_size = 4; out_align = 4; out_bft = BreakFieldType::I32; return true; }
    if (type_str == "f32") { out_size = 4; out_align = 4; out_bft = BreakFieldType::F32; return true; }
    if (type_str == "u64" || type_str == "TimestampNs") { out_size = 8; out_align = 8; out_bft = BreakFieldType::U64; return true; }
    if (type_str == "i64") { out_size = 8; out_align = 8; out_bft = BreakFieldType::I64; return true; }
    if (type_str == "f64") { out_size = 8; out_align = 8; out_bft = BreakFieldType::F64; return true; }
    out_is_scalar = false;
    if (type_str == "Vec3f") { out_size = 12; out_align = 4; return true; }
    if (type_str == "Quatf") { out_size = 16; out_align = 4; return true; }
    return false;
}

bool resolve_schema_field(const char* canonical_schema,
                          size_t element_size,
                          const std::string& field_name,
                          size_t& out_offset,
                          BreakFieldType& out_type) {
    if (!canonical_schema) return false;
    std::istringstream iss(canonical_schema);
    std::string line;
    struct StructInfo {
        size_t size = 0;
        size_t align = 1;
        bool has_field = false;
        size_t field_offset = 0;
        BreakFieldType field_type = BreakFieldType::F32;
    };
    std::map<std::string, StructInfo> structs;
    StructInfo fallback_match;
    bool have_fallback = false;

    while (std::getline(iss, line)) {
        if (line.rfind("data:", 0) != 0) continue;
        auto lbrace = line.find('{');
        auto rbrace = line.find('}');
        if (lbrace == std::string::npos || rbrace == std::string::npos || rbrace <= lbrace) continue;
        std::string sname = line.substr(5, lbrace - 5);
        std::string body = line.substr(lbrace + 1, rbrace - lbrace - 1);

        StructInfo si;
        size_t cur = 0;
        size_t max_align = 1;
        size_t pos = 0;
        while (pos < body.size()) {
            auto semi = body.find(';', pos);
            if (semi == std::string::npos) break;
            std::string entry = body.substr(pos, semi - pos);
            pos = semi + 1;
            auto colon = entry.find(':');
            if (colon == std::string::npos) continue;
            std::string fname = entry.substr(0, colon);
            std::string ftype = entry.substr(colon + 1);

            size_t arr_count = 1;
            auto lbr = ftype.find('[');
            auto rbr = ftype.find(']');
            if (lbr != std::string::npos && rbr != std::string::npos && rbr > lbr) {
                arr_count = static_cast<size_t>(std::strtoull(ftype.substr(lbr + 1, rbr - lbr - 1).c_str(), nullptr, 10));
                ftype = ftype.substr(0, lbr);
            }

            size_t fsize = 0, falign = 1;
            bool is_scalar = false;
            BreakFieldType bft = BreakFieldType::F32;
            if (!parse_primitive_layout(ftype, fsize, falign, is_scalar, bft)) {
                auto sit = structs.find(ftype);
                if (sit != structs.end()) {
                    fsize = sit->second.size;
                    falign = sit->second.align;
                } else {
                    break;
                }
            }
            if (falign > 1) cur = (cur + falign - 1) & ~(falign - 1);
            if (falign > max_align) max_align = falign;
            if (fname == field_name && is_scalar && arr_count == 1) {
                si.has_field = true;
                si.field_offset = cur;
                si.field_type = bft;
            }
            cur += fsize * arr_count;
        }
        if (max_align > 1) cur = (cur + max_align - 1) & ~(max_align - 1);
        si.size = cur;
        si.align = max_align;
        structs[sname] = si;
        if (si.has_field) {
            if (si.size == element_size) {
                out_offset = si.field_offset;
                out_type = si.field_type;
                return true;
            }
            fallback_match = si;
            have_fallback = true;
        }
    }
    if (have_fallback) {
        out_offset = fallback_match.field_offset;
        out_type = fallback_match.field_type;
        return true;
    }
    return false;
}

bool evaluate_breakpoint(const ActiveBreakpoint& bp, const void* data, size_t bytes, double& out_actual) {
    const size_t fsz = break_field_size(bp.field_type);
    if (bp.byte_offset + fsz > bytes) return false;
    const auto* p = static_cast<const uint8_t*>(data) + bp.byte_offset;
    double val = 0.0;
    switch (bp.field_type) {
        case BreakFieldType::F32: { float v;    std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::F64: { double v;   std::memcpy(&v, p, sizeof(v)); val = v; break; }
        case BreakFieldType::U32: { uint32_t v; std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::I32: { int32_t v;  std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::U64: { uint64_t v; std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::I64: { int64_t v;  std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::U8:  { uint8_t v;  std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::I8:  { int8_t v;   std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::U16: { uint16_t v; std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
        case BreakFieldType::I16: { int16_t v;  std::memcpy(&v, p, sizeof(v)); val = static_cast<double>(v); break; }
    }
    out_actual = val;
    switch (bp.op) {
        case BreakCompareOp::Gt: return val >  bp.value;
        case BreakCompareOp::Ge: return val >= bp.value;
        case BreakCompareOp::Lt: return val <  bp.value;
        case BreakCompareOp::Le: return val <= bp.value;
        case BreakCompareOp::Eq: return val == bp.value;
        case BreakCompareOp::Ne: return val != bp.value;
    }
    return false;
}

struct OutEdge {
    std::shared_ptr<SpscRingQueue> queue;
    std::shared_ptr<std::atomic<bool>> gate; // If non-null, edge only forwards when *gate == expected_state
    bool active_when = true;
};

struct LoadedNode;

struct PortEndpointImpl {
    std::string owner_node;
    LoadedNode* owner_ptr = nullptr;
    std::string name;
    CccPortDir dir = CCC_PORT_IN;
    std::string contract_name;
    std::string contract_version;
    uint8_t contract_sha256[32]{};
    size_t element_size = 0;

    // Fault injection state
    int drop_every = 0;
    int freeze_after = 0;
    int publish_count = 0;

    // Conditional wire breakpoints (break_if)
    std::vector<ActiveBreakpoint> breakpoints;

    // For PORT_OUT: fan-out list of downstream SPSC queues (with optional fallback gate)
    std::vector<OutEdge> out_edges;
    // For PORT_IN: dedicated primary SPSC queue + optional fallback SPSC queue (strict SPSC)
    std::shared_ptr<SpscRingQueue> in_queue;
    std::shared_ptr<SpscRingQueue> fallback_in_queue;
    std::shared_ptr<std::atomic<bool>> in_fallback_gate;
    // For PORT_SERVICE_PROV: registered vtable + opaque self handle
    const void* svc_vtable = nullptr;
    void* svc_self = nullptr;
    // For PORT_SERVICE_REQ: bound provider endpoint
    PortEndpointImpl* svc_provider = nullptr;
};

struct LoadedNode {
    NodeSpec spec;
    void* dl_handle = nullptr;
    const CccPluginDescriptor* desc = nullptr;
    CccPluginHandle instance = nullptr;
    RuntimeShared* shared = nullptr;

    std::vector<uint8_t> state_arena;
    size_t arena_offset = 0;
    uint64_t rng_state = 0;

    // Fallback gates controlled by this node's deadline watchdog
    std::vector<std::shared_ptr<std::atomic<bool>>> fallback_gates;
    bool deadline_tripped = false;

    PluginAllocTracker alloc_tracker;
    NodeMetrics metrics;

    std::map<std::string, std::unique_ptr<PortEndpointImpl>> ports;
    CccConfigView cfg_view{};
    CccCoreApi core_api{};
};

// C-ABI callbacks bound to each LoadedNode
void* cb_arena_alloc(void* host_ctx, size_t bytes, size_t alignment) {
    auto* node = static_cast<LoadedNode*>(host_ctx);
    if (alignment == 0) alignment = 8;
    size_t aligned = (node->arena_offset + alignment - 1) & ~(alignment - 1);
    if (aligned + bytes > node->state_arena.size()) {
        return nullptr;
    }
    void* ptr = node->state_arena.data() + aligned;
    node->arena_offset = aligned + bytes;
    std::memset(ptr, 0, bytes);
    return ptr;
}

CccPortHandle cb_get_port(void* host_ctx, const char* port_name) {
    auto* node = static_cast<LoadedNode*>(host_ctx);
    auto it = node->ports.find(port_name);
    if (it == node->ports.end()) return nullptr;
    return reinterpret_cast<CccPortHandle>(it->second.get());
}

uint64_t cb_now_ns(void* host_ctx) {
    auto* node = static_cast<LoadedNode*>(host_ctx);
    if (node && node->shared && node->shared->replay_mode) {
        return node->shared->virtual_clock_ns.load(std::memory_order_relaxed);
    }
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

uint64_t cb_rand_u64(void* host_ctx) {
    auto* node = static_cast<LoadedNode*>(host_ctx);
    return splitmix64_next(node->rng_state);
}

bool cb_port_publish(void* host_ctx, CccPortHandle port, const void* data, size_t bytes) {
    HostAllocPauseGuard host_pause;
    if (!port || !data) return false;
    auto* node = static_cast<LoadedNode*>(host_ctx);
    auto* ep = reinterpret_cast<PortEndpointImpl*>(port);
    if (ep->dir != CCC_PORT_OUT) return false;

    ++ep->publish_count;
    if (ep->freeze_after > 0 && ep->publish_count > ep->freeze_after) {
        return true; // Fault injection: stream frozen
    }
    if (ep->drop_every > 0 && (ep->publish_count % ep->drop_every) == 0) {
        return true; // Fault injection: packet dropped
    }

    const uint64_t ts = cb_now_ns(host_ctx);

    if (node && node->shared) {
        // Record to binary POD log if enabled
        if (node->shared->recording) {
            std::lock_guard<std::mutex> lk(node->shared->rec_mu);
            RecordedPacket pkt;
            pkt.tick = node->shared->current_tick.load(std::memory_order_relaxed);
            pkt.timestamp_ns = ts;
            pkt.src_node = ep->owner_node;
            pkt.src_port = ep->name;
            pkt.payload.resize(bytes);
            std::memcpy(pkt.payload.data(), data, bytes);
            node->shared->recorded_packets.push_back(std::move(pkt));
        }

        // Notify privileged CAP_WIRE_TAP subscribers
        std::vector<WireTapSub> taps;
        {
            std::lock_guard<std::mutex> lk(node->shared->tap_mu);
            taps = node->shared->wire_taps;
        }
        if (!taps.empty()) {
            CccWireTapRecord rec{};
            rec.src_node = ep->owner_node.c_str();
            rec.src_port = ep->name.c_str();
            rec.timestamp_ns = ts;
            rec.contract_name = ep->contract_name.c_str();
            rec.contract_version = ep->contract_version.c_str();
            std::memcpy(rec.contract_sha256, ep->contract_sha256, 32);
            rec.raw_bytes = data;
            rec.byte_len = bytes;
            for (const auto& t : taps) {
                t.cb(t.user_ctx, &rec);
            }
        }
        // Evaluate conditional wire breakpoints (break_if)
        for (const auto& bp : ep->breakpoints) {
            double actual = 0.0;
            if (evaluate_breakpoint(bp, data, bytes, actual)) {
                if (!node->shared->breakpoint_hit.exchange(true, std::memory_order_acq_rel)) {
                    std::lock_guard<std::mutex> lk(node->shared->bp_mu);
                    node->shared->bp_tick = node->shared->current_tick.load(std::memory_order_relaxed);
                    node->shared->bp_timestamp_ns = ts;
                    node->shared->bp_src_node = ep->owner_node;
                    node->shared->bp_src_port = ep->name;
                    node->shared->bp_dump_path = bp.dump_path;
                    node->shared->bp_payload.resize(bytes);
                    std::memcpy(node->shared->bp_payload.data(), data, bytes);
                    char sbuf[160];
                    const std::string label = bp.field_name.empty()
                        ? ("offset+" + std::to_string(bp.byte_offset))
                        : bp.field_name;
                    std::snprintf(sbuf, sizeof(sbuf), "%s=%.4f %s %.4f",
                                  label.c_str(), actual, break_op_str(bp.op), bp.value);
                    node->shared->bp_summary = sbuf;
                }
                break;
            }
        }
    }

    bool ok = true;
    for (auto& edge : ep->out_edges) {
        if (edge.gate && edge.gate->load(std::memory_order_acquire) != edge.active_when) {
            continue; // Gated off by atomic fallback switch
        }
        if (!edge.queue->push(data, bytes)) ok = false;
    }
    return ok;
}

bool cb_port_try_recv(void* /*host_ctx*/, CccPortHandle port, void* out_buf, size_t buf_bytes, size_t* out_len) {
    if (!port || !out_buf) return false;
    auto* ep = reinterpret_cast<PortEndpointImpl*>(port);
    if (ep->dir != CCC_PORT_IN || !ep->in_queue) return false;
    if (ep->in_fallback_gate && !ep->in_fallback_gate->load(std::memory_order_acquire) && ep->fallback_in_queue) {
        return ep->fallback_in_queue->try_pop(out_buf, buf_bytes, out_len);
    }
    return ep->in_queue->try_pop(out_buf, buf_bytes, out_len);
}

bool cb_register_service(void* host_ctx, const char* port_name, const void* vtable, void* self) {
    if (!host_ctx || !port_name || !vtable) return false;
    auto* node = static_cast<LoadedNode*>(host_ctx);
    auto it = node->ports.find(port_name);
    if (it == node->ports.end() || it->second->dir != CCC_PORT_SERVICE_PROV) return false;
    it->second->svc_vtable = vtable;
    it->second->svc_self = self;
    return true;
}

bool cb_get_service(void* host_ctx, const char* port_name, CccServiceBinding* out_binding) {
    if (!host_ctx || !port_name || !out_binding) return false;
    auto* node = static_cast<LoadedNode*>(host_ctx);
    auto it = node->ports.find(port_name);
    if (it == node->ports.end() || it->second->dir != CCC_PORT_SERVICE_REQ) return false;
    PortEndpointImpl* prov = it->second->svc_provider;
    if (!prov || !prov->svc_vtable) return false;
    out_binding->vtable = prov->svc_vtable;
    out_binding->self = prov->svc_self;
    out_binding->owner = prov->owner_ptr ? static_cast<void*>(&prov->owner_ptr->alloc_tracker) : nullptr;
    return true;
}

void* cb_enter_service_scope(void* /*host_ctx*/, void* callee_owner) {
    return static_cast<void*>(swap_thread_alloc_tracker(static_cast<PluginAllocTracker*>(callee_owner)));
}

void cb_leave_service_scope(void* /*host_ctx*/, void* prev_scope) {
    (void)swap_thread_alloc_tracker(static_cast<PluginAllocTracker*>(prev_scope));
}

bool cb_cfg_get_i64(CccConfigHandle cfg, const char* key, int64_t* out_val) {
    if (!cfg || !cfg->values || !key || !out_val) return false;
    auto it = cfg->values->find(key);
    if (it == cfg->values->end()) return false;
    if (auto* p = std::get_if<int64_t>(&it->second)) { *out_val = *p; return true; }
    if (auto* p = std::get_if<double>(&it->second)) { *out_val = static_cast<int64_t>(*p); return true; }
    return false;
}

bool cb_cfg_get_f64(CccConfigHandle cfg, const char* key, double* out_val) {
    if (!cfg || !cfg->values || !key || !out_val) return false;
    auto it = cfg->values->find(key);
    if (it == cfg->values->end()) return false;
    if (auto* p = std::get_if<double>(&it->second)) { *out_val = *p; return true; }
    if (auto* p = std::get_if<int64_t>(&it->second)) { *out_val = static_cast<double>(*p); return true; }
    return false;
}

bool cb_cfg_get_bool(CccConfigHandle cfg, const char* key, bool* out_val) {
    if (!cfg || !cfg->values || !key || !out_val) return false;
    auto it = cfg->values->find(key);
    if (it == cfg->values->end()) return false;
    if (auto* p = std::get_if<bool>(&it->second)) { *out_val = *p; return true; }
    return false;
}

bool cb_cfg_get_str(CccConfigHandle cfg, const char* key, const char** out_val) {
    if (!cfg || !cfg->values || !key || !out_val) return false;
    auto it = cfg->values->find(key);
    if (it == cfg->values->end()) return false;
    if (auto* p = std::get_if<std::string>(&it->second)) { *out_val = p->c_str(); return true; }
    return false;
}

void cb_log(void* host_ctx, CccLogLevel level, const char* msg) {
    HostAllocPauseGuard host_pause;
    auto* node = static_cast<LoadedNode*>(host_ctx);
    emit_rt_or_sync_log(log_level_str(level), node ? node->spec.id.c_str() : "", msg ? msg : "");
}

bool cb_register_wire_tap(void* host_ctx, CccWireTapCallback cb, void* user_ctx) {
    HostAllocPauseGuard host_pause;
    auto* node = static_cast<LoadedNode*>(host_ctx);
    if (!node || !node->shared || !cb) return false;
    if ((node->spec.granted_caps & CCC_CAP_WIRE_TAP) == 0) {
        cb_log(host_ctx, CCC_LOG_ERROR, "Wire-tap registration denied: CCC_CAP_WIRE_TAP not granted.");
        return false;
    }
    std::lock_guard<std::mutex> lk(node->shared->tap_mu);
    node->shared->wire_taps.push_back({cb, user_ctx});
    return true;
}

struct LogSchemaEntry {
    std::string name;
    std::string version;
    uint8_t sha256[32]{};
    std::string canonical_schema;
};

struct LogStreamEntry {
    std::string src_node;
    std::string src_port;
    uint32_t schema_index = 0;
    uint32_t element_size = 0;
};

// Self-describing Binary POD log I/O (v2):
// Writes canonical IDL schema text + contract_sha256 ONCE in the header (zero POD overhead
// on the runtime hot path), followed by pure raw memcpy POD packet records.
bool write_pod_log(const std::string& path,
                   const std::vector<LogSchemaEntry>& schemas,
                   const std::vector<LogStreamEntry>& streams,
                   const std::vector<RecordedPacket>& pkts) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    const uint32_t magic = 0x4C434343u; // "CCCL"
    const uint32_t version = 2u;
    const uint32_t schema_count = static_cast<uint32_t>(schemas.size());
    ofs.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    ofs.write(reinterpret_cast<const char*>(&version), sizeof(version));
    ofs.write(reinterpret_cast<const char*>(&schema_count), sizeof(schema_count));
    for (const auto& s : schemas) {
        uint32_t nlen = static_cast<uint32_t>(s.name.size());
        uint32_t vlen = static_cast<uint32_t>(s.version.size());
        uint32_t slen = static_cast<uint32_t>(s.canonical_schema.size());
        ofs.write(reinterpret_cast<const char*>(&nlen), sizeof(nlen));
        ofs.write(s.name.data(), nlen);
        ofs.write(reinterpret_cast<const char*>(&vlen), sizeof(vlen));
        ofs.write(s.version.data(), vlen);
        ofs.write(reinterpret_cast<const char*>(s.sha256), 32);
        ofs.write(reinterpret_cast<const char*>(&slen), sizeof(slen));
        ofs.write(s.canonical_schema.data(), slen);
    }

    const uint32_t stream_count = static_cast<uint32_t>(streams.size());
    ofs.write(reinterpret_cast<const char*>(&stream_count), sizeof(stream_count));
    for (const auto& st : streams) {
        uint32_t nlen = static_cast<uint32_t>(st.src_node.size());
        uint32_t plen = static_cast<uint32_t>(st.src_port.size());
        ofs.write(reinterpret_cast<const char*>(&nlen), sizeof(nlen));
        ofs.write(st.src_node.data(), nlen);
        ofs.write(reinterpret_cast<const char*>(&plen), sizeof(plen));
        ofs.write(st.src_port.data(), plen);
        ofs.write(reinterpret_cast<const char*>(&st.schema_index), sizeof(st.schema_index));
        ofs.write(reinterpret_cast<const char*>(&st.element_size), sizeof(st.element_size));
    }

    const uint64_t count = pkts.size();
    ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
    for (const auto& p : pkts) {
        ofs.write(reinterpret_cast<const char*>(&p.tick), sizeof(p.tick));
        ofs.write(reinterpret_cast<const char*>(&p.timestamp_ns), sizeof(p.timestamp_ns));
        uint32_t nlen = static_cast<uint32_t>(p.src_node.size());
        uint32_t plen = static_cast<uint32_t>(p.src_port.size());
        uint32_t dlen = static_cast<uint32_t>(p.payload.size());
        ofs.write(reinterpret_cast<const char*>(&nlen), sizeof(nlen));
        ofs.write(p.src_node.data(), nlen);
        ofs.write(reinterpret_cast<const char*>(&plen), sizeof(plen));
        ofs.write(p.src_port.data(), plen);
        ofs.write(reinterpret_cast<const char*>(&dlen), sizeof(dlen));
        ofs.write(reinterpret_cast<const char*>(p.payload.data()), dlen);
    }
    return ofs.good();
}

bool read_pod_log(const std::string& path, std::vector<RecordedPacket>& out_pkts) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    uint32_t magic = 0;
    uint32_t version = 0;
    ifs.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    ifs.read(reinterpret_cast<char*>(&version), sizeof(version));
    if (!ifs || magic != 0x4C434343u || version != 2u) return false;

    uint32_t schema_count = 0;
    ifs.read(reinterpret_cast<char*>(&schema_count), sizeof(schema_count));
    for (uint32_t i = 0; i < schema_count; ++i) {
        uint32_t nlen = 0, vlen = 0, slen = 0;
        ifs.read(reinterpret_cast<char*>(&nlen), sizeof(nlen));
        ifs.seekg(nlen, std::ios::cur);
        ifs.read(reinterpret_cast<char*>(&vlen), sizeof(vlen));
        ifs.seekg(vlen, std::ios::cur);
        ifs.seekg(32, std::ios::cur); // sha256
        ifs.read(reinterpret_cast<char*>(&slen), sizeof(slen));
        ifs.seekg(slen, std::ios::cur);
        if (!ifs) return false;
    }

    uint32_t stream_count = 0;
    ifs.read(reinterpret_cast<char*>(&stream_count), sizeof(stream_count));
    for (uint32_t i = 0; i < stream_count; ++i) {
        uint32_t nlen = 0, plen = 0;
        ifs.read(reinterpret_cast<char*>(&nlen), sizeof(nlen));
        ifs.seekg(nlen, std::ios::cur);
        ifs.read(reinterpret_cast<char*>(&plen), sizeof(plen));
        ifs.seekg(plen, std::ios::cur);
        ifs.seekg(sizeof(uint32_t) * 2, std::ios::cur); // schema_index + element_size
        if (!ifs) return false;
    }

    uint64_t count = 0;
    ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
    if (!ifs) return false;
    out_pkts.clear();
    out_pkts.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
        RecordedPacket p;
        uint32_t nlen = 0, plen = 0, dlen = 0;
        ifs.read(reinterpret_cast<char*>(&p.tick), sizeof(p.tick));
        ifs.read(reinterpret_cast<char*>(&p.timestamp_ns), sizeof(p.timestamp_ns));
        ifs.read(reinterpret_cast<char*>(&nlen), sizeof(nlen));
        p.src_node.resize(nlen);
        ifs.read(p.src_node.data(), nlen);
        ifs.read(reinterpret_cast<char*>(&plen), sizeof(plen));
        p.src_port.resize(plen);
        ifs.read(p.src_port.data(), plen);
        ifs.read(reinterpret_cast<char*>(&dlen), sizeof(dlen));
        p.payload.resize(dlen);
        ifs.read(reinterpret_cast<char*>(p.payload.data()), dlen);
        if (!ifs) return false;
        out_pkts.push_back(std::move(p));
    }
    return true;
}

struct NodeStateSnap {
    std::string id;
    uint32_t tier = 0;
    uint64_t rng_state = 0;
    size_t arena_offset = 0;
    std::vector<uint8_t> bytes;
};

struct EngineSnapshot {
    uint64_t virtual_clock_ns = 0;
    uint64_t tick = 0;
    std::vector<NodeStateSnap> nodes;
};

} // namespace

struct Engine::Impl {
    SystemSpec spec;
    size_t max_plugin_bytes = kDefaultMaxPluginBytes;
    std::string verify_sig_pubkey;
    std::vector<ExternalContract> extra_approved;
    RuntimeShared shared;
    std::map<std::string, ThreadSpec> threads;
    std::map<std::string, std::unique_ptr<ThreadMetrics>> thread_metrics;
    std::map<std::string, std::unique_ptr<LoadedNode>> nodes;
    std::vector<std::string> node_order;
    std::vector<WireMetricRecord> wire_records;
    std::deque<EngineSnapshot> ring_snapshots;

    bool capture_snapshot(EngineSnapshot& out, std::vector<std::string>& errors) const {
        out.virtual_clock_ns = shared.virtual_clock_ns.load(std::memory_order_relaxed);
        out.tick = shared.current_tick.load(std::memory_order_relaxed);
        out.nodes.clear();
        for (const auto& id : node_order) {
            const auto& node = nodes.at(id);
            NodeStateSnap ns;
            ns.id = id;
            ns.tier = static_cast<uint32_t>(node->desc->memory_tier);
            ns.rng_state = node->rng_state;
            ns.arena_offset = node->arena_offset;
            if (node->desc->memory_tier == CCC_MEM_STATIC_ONLY) {
                ns.bytes = node->state_arena;
            } else if (node->desc->save_state && node->instance) {
                std::vector<uint8_t> tmp(64 * 1024, 0);
                CccWriteBuffer wb{tmp.data(), tmp.size(), 0};
                if (!node->desc->save_state(node->instance, &wb)) {
                    errors.push_back("Tier-2 save_state() failed for node '" + id + "'");
                    return false;
                }
                ns.bytes.assign(tmp.data(), tmp.data() + wb.size);
            } else {
                // Non-snapshotable heap node (explicitly skipped, empty bytes)
            }
            out.nodes.push_back(std::move(ns));
        }
        return true;
    }

    bool restore_snapshot(const EngineSnapshot& snap, std::vector<std::string>& errors) {
        shared.virtual_clock_ns.store(snap.virtual_clock_ns, std::memory_order_relaxed);
        shared.current_tick.store(snap.tick, std::memory_order_relaxed);
        size_t restored_count = 0;
        for (const auto& ns : snap.nodes) {
            auto it = nodes.find(ns.id);
            if (it == nodes.end()) {
                std::cerr << "[SNAPSHOT WARN] Skipping node '" << ns.id
                          << "' not present in current topology.\n";
                continue;
            }
            ++restored_count;
            auto& node = it->second;
            node->rng_state = ns.rng_state;
            // Clear pending queues on restore for clean deterministic continuation
            for (auto& [pname, ep] : node->ports) {
                if (ep->in_queue) ep->in_queue->clear();
                if (ep->fallback_in_queue) ep->fallback_in_queue->clear();
            }
            if (node->desc->memory_tier == CCC_MEM_STATIC_ONLY) {
                if (ns.bytes.size() != node->state_arena.size()) {
                    errors.push_back("Arena size mismatch restoring node '" + ns.id + "'");
                    return false;
                }
                // Preserve live host handle pointers (CoreApi*, PortEndpointImpl*, service vtable/self)
                // initialized by this process's init() so cross-process snapshot/.blackbox restores
                // work cleanly under ASLR without stale pointers.
                std::set<uintptr_t> live_host_ptrs;
                live_host_ptrs.insert(reinterpret_cast<uintptr_t>(&node->core_api));
                for (const auto& [pname, ep] : node->ports) {
                    live_host_ptrs.insert(reinterpret_cast<uintptr_t>(ep.get()));
                    if (ep->svc_provider) {
                        if (ep->svc_provider->svc_vtable) {
                            live_host_ptrs.insert(reinterpret_cast<uintptr_t>(ep->svc_provider->svc_vtable));
                        }
                        if (ep->svc_provider->svc_self) {
                            live_host_ptrs.insert(reinterpret_cast<uintptr_t>(ep->svc_provider->svc_self));
                        }
                    }
                }
                std::vector<std::pair<size_t, uintptr_t>> saved_ptrs;
                for (size_t off = 0; off + sizeof(uintptr_t) <= node->state_arena.size(); off += sizeof(uintptr_t)) {
                    uintptr_t word = 0;
                    std::memcpy(&word, node->state_arena.data() + off, sizeof(uintptr_t));
                    if (live_host_ptrs.count(word)) {
                        saved_ptrs.push_back({off, word});
                    }
                }
                std::memcpy(node->state_arena.data(), ns.bytes.data(), ns.bytes.size());
                for (const auto& [off, ptr_val] : saved_ptrs) {
                    std::memcpy(node->state_arena.data() + off, &ptr_val, sizeof(uintptr_t));
                }
                node->arena_offset = ns.arena_offset;
            } else if (node->desc->load_state && node->instance && !ns.bytes.empty()) {
                CccReadBuffer rb{ns.bytes.data(), ns.bytes.size(), 0};
                if (!node->desc->load_state(node->instance, &rb)) {
                    errors.push_back("Tier-2 load_state() failed for node '" + ns.id + "'");
                    return false;
                }
            }
        }
        if (restored_count == 0 && !snap.nodes.empty()) {
            errors.push_back("Snapshot matched zero nodes in current topology.");
            return false;
        }
        return true;
    }
};

Engine::~Engine() {
    unload();
}

void Engine::unload() {
    if (!impl_) return;
    for (auto& [id, node] : impl_->nodes) {
        if (node->instance && node->desc && node->desc->shutdown) {
            node->desc->shutdown(node->instance, &node->core_api);
            node->instance = nullptr;
        }
        if (node->dl_handle) {
            dlclose(node->dl_handle);
            node->dl_handle = nullptr;
        }
    }
    delete impl_;
    impl_ = nullptr;
}

bool Engine::load_and_validate(const SystemSpec& spec,
                               std::vector<std::string>& errors,
                               size_t max_plugin_bytes,
                               const std::string& verify_sig_pubkey,
                               const std::vector<std::string>& contracts_lock_paths) {
    unload();
    impl_ = new Impl();
    impl_->spec = spec;
    impl_->max_plugin_bytes = max_plugin_bytes;
    impl_->verify_sig_pubkey = verify_sig_pubkey;

    for (const auto& lock_path : contracts_lock_paths) {
        if (lock_path.empty()) continue;
        if (!load_external_contracts_lock(lock_path, impl_->extra_approved, errors)) {
            unload();
            return false;
        }
    }

    // 1. Register threads
    for (const auto& t : spec.threads) {
        if (impl_->threads.count(t.name)) {
            errors.push_back("Duplicate thread declaration: '" + t.name + "'");
        } else {
            impl_->threads[t.name] = t;
        }
    }

    // Track (contract_name, contract_version) -> sha256 across all plugins to catch silent mutations
    std::map<std::pair<std::string, std::string>, std::string> seen_contract_hashes;

    // 2. Verify & load every Layer 3 plugin via ELF gatekeeper BEFORE dlopen()
    for (const auto& nspec : spec.nodes) {
        if (impl_->nodes.count(nspec.id)) {
            errors.push_back("Duplicate node id: '" + nspec.id + "'");
            continue;
        }
        auto thr_it = impl_->threads.find(nspec.thread_name);
        if (thr_it == impl_->threads.end()) {
            errors.push_back("Node '" + nspec.id + "' references undeclared thread '" + nspec.thread_name + "'");
            continue;
        }

        // Optional Ed25519 CI signature verification BEFORE dlopen()
        if (!verify_sig_pubkey.empty()) {
            std::string sig_err;
            if (!verify_plugin_ed25519(verify_sig_pubkey, nspec.plugin_path, sig_err)) {
                errors.push_back("Signature Gatekeeper rejected '" + nspec.id + "': " + sig_err);
                continue;
            }
        }

        // Pre-dlopen ELF inspection
        ElfVerifyResult elf = verify_plugin_elf(nspec.plugin_path, max_plugin_bytes);
        if (!elf.ok) {
            for (const auto& e : elf.errors) {
                errors.push_back("ELF Gatekeeper rejected '" + nspec.id + "' (" + nspec.plugin_path + "): " + e);
            }
            continue;
        }

        // Load with RTLD_LOCAL so symbols stay isolated
        void* handle = dlopen(nspec.plugin_path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            errors.push_back("dlopen failed for '" + nspec.plugin_path + "': " + dlerror());
            continue;
        }

        auto describe_fn = reinterpret_cast<CccPluginDescribeFn>(dlsym(handle, "plugin_describe"));
        if (!describe_fn) {
            errors.push_back("dlsym('plugin_describe') failed for '" + nspec.plugin_path + "'");
            dlclose(handle);
            continue;
        }

        const CccPluginDescriptor* desc = describe_fn();
        if (!desc) {
            errors.push_back("plugin_describe() returned null for '" + nspec.plugin_path + "'");
            dlclose(handle);
            continue;
        }

        // Cross-check descriptor against pre-dlopen ELF metadata (prevent spoofing)
        if (desc->abi_version != elf.meta.abi_version ||
            static_cast<uint32_t>(desc->memory_tier) != elf.meta.memory_tier ||
            static_cast<uint32_t>(desc->determinism_tier) != elf.meta.determinism_tier ||
            desc->capabilities != elf.meta.capabilities) {
            errors.push_back("Metadata mismatch between .ccc_meta and plugin_describe() in '" +
                             nspec.plugin_path + "'");
            dlclose(handle);
            continue;
        }

        // Thread compliance policy: forbid heap-using plugins on allow_heap=false threads
        if (!thr_it->second.allow_heap && desc->memory_tier != CCC_MEM_STATIC_ONLY) {
            errors.push_back("Thread policy violation: node '" + nspec.id +
                             "' uses heap (tier=" + std::to_string(desc->memory_tier) +
                             ") but thread '" + nspec.thread_name + "' has allow_heap=false.");
            dlclose(handle);
            continue;
        }

        // Thread determinism policy: forbid NON_DETERMINISTIC plugins on deterministic=true threads
        if (thr_it->second.deterministic && desc->determinism_tier != CCC_DET_DETERMINISTIC) {
            errors.push_back("Thread determinism violation: node '" + nspec.id +
                             "' is DET_NON_DETERMINISTIC but thread '" + nspec.thread_name +
                             "' has deterministic=true.");
            dlclose(handle);
            continue;
        }

        // Capability grant check
        uint32_t missing_caps = desc->capabilities & ~nspec.granted_caps;
        if (missing_caps != 0) {
            errors.push_back("Capability violation: node '" + nspec.id +
                             "' requires capability bitmask 0x" +
                             ([&]{ std::ostringstream o; o << std::hex << missing_caps; return o.str(); })() +
                             " not granted in Layer 4.");
            dlclose(handle);
            continue;
        }

        // Live Shadow Mode (Ghost Node) safety enforcement: forbid hardware/side-effect capabilities
        if (nspec.shadow) {
            constexpr uint32_t kForbiddenShadowCaps =
                CCC_CAP_DEVICE_IO | CCC_CAP_NETWORK | CCC_CAP_FILESYSTEM;
            if (((nspec.granted_caps | desc->capabilities) & kForbiddenShadowCaps) != 0) {
                errors.push_back("Shadow mode violation: ghost node '" + nspec.id +
                                 "' cannot hold hardware/IO capabilities (CAP_DEVICE_IO, CAP_NETWORK, CAP_FILESYSTEM).");
                dlclose(handle);
                continue;
            }
            std::cout << "[SHADOW] Ghost node '" << nspec.id
                      << "' active (isolated arena, hardware/IO caps forbidden)\n";
        }

        auto node = std::make_unique<LoadedNode>();
        node->spec = nspec;
        node->dl_handle = handle;
        node->desc = desc;
        node->shared = &impl_->shared;

        size_t arena_bytes = std::max<size_t>(desc->state_arena_bytes, 4096);
        size_t budget_bytes = nspec.max_host_mb * 1024u * 1024u;
        if (arena_bytes > budget_bytes) {
            errors.push_back("Budget violation: node '" + nspec.id + "' requests " +
                             std::to_string(arena_bytes) + "B arena exceeding Layer 4 max_host_mb=" +
                             std::to_string(nspec.max_host_mb));
            dlclose(handle);
            continue;
        }
        node->state_arena.resize(arena_bytes, 0);
        node->alloc_tracker.node_id = node->spec.id.c_str();
        node->alloc_tracker.tier = desc->memory_tier;
        node->alloc_tracker.hard_limit_bytes = budget_bytes;
        node->alloc_tracker.soft_limit_bytes = (budget_bytes * 80u) / 100u;
        node->alloc_tracker.live_bytes.store(arena_bytes, std::memory_order_relaxed);

        bool ports_ok = true;
        for (size_t i = 0; i < desc->port_count; ++i) {
            const auto& p = desc->ports[i];
            std::string cname = p.contract_name ? p.contract_name : "";
            std::string cver  = p.contract_version ? p.contract_version : "v1";
            std::string chex  = hash_to_hex(p.contract_sha256);

            // Cross-plugin immutability check
            auto key = std::make_pair(cname, cver);
            if (!cname.empty()) {
                if (seen_contract_hashes.count(key) && seen_contract_hashes[key] != chex) {
                    errors.push_back("Contract immutability violation: '" + cname + "@" + cver +
                                     "' has conflicting SHA-256 hashes across plugins (modified without version bump).");
                    ports_ok = false;
                    continue;
                }
                seen_contract_hashes[key] = chex;
            }

            // Approved Layer 2 contract allowlist check (compiled-in + optional --contracts-lock)
            std::string approved_name;
            std::string approved_ver;
            const CccApprovedContract* approved = find_approved_contract(p.contract_sha256);
            if (approved) {
                approved_name = approved->name;
                approved_ver  = approved->version;
            } else {
                for (const auto& ec : impl_->extra_approved) {
                    if (std::memcmp(ec.sha256, p.contract_sha256, 32) == 0) {
                        approved_name = ec.name;
                        approved_ver  = ec.version;
                        break;
                    }
                }
            }
            if (approved_name.empty()) {
                errors.push_back("Unapproved Layer 2 contract hash on node '" + nspec.id +
                                 "' port '" + p.name + "' (" + cname + "@" + cver + "): " + chex);
                ports_ok = false;
                continue;
            }
            if (!cname.empty() && (cname != approved_name || cver != approved_ver)) {
                errors.push_back("Contract metadata mismatch on node '" + nspec.id + "' port '" +
                                 p.name + "': plugin claims " + cname + "@" + cver +
                                 " but hash belongs to " + approved_name + "@" + approved_ver);
                ports_ok = false;
                continue;
            }

            // Evaluate Layer 4 version deprecation / min_version policies
            for (const auto& vp : spec.version_policies) {
                if (vp.contract_name != approved_name) continue;
                int actual_v = parse_version_num(approved_ver.c_str());
                int policy_v = parse_version_num(vp.version.c_str());
                if (vp.is_min_version) {
                    if (actual_v >= 0 && policy_v >= 0 && actual_v < policy_v) {
                        errors.push_back("Version sunset violation: node '" + nspec.id + "' port '" +
                                         p.name + "' uses " + approved_name + "@" + approved_ver +
                                         " but Layer 4 requires min_version " + vp.version + ".");
                        ports_ok = false;
                    }
                } else if (vp.version == approved_ver) {
                    std::cerr << "[DEPRECATION WARN] Node '" << nspec.id << "' port '" << p.name
                              << "' uses deprecated contract " << approved_name << "@"
                              << approved_ver << "\n";
                }
            }

            auto ep = std::make_unique<PortEndpointImpl>();
            ep->owner_node = nspec.id;
            ep->owner_ptr = node.get();
            ep->name = p.name;
            ep->dir = p.dir;
            ep->contract_name = approved_name;
            ep->contract_version = approved_ver;
            std::memcpy(ep->contract_sha256, p.contract_sha256, 32);
            ep->element_size = p.element_size;
            node->ports[p.name] = std::move(ep);
        }
        if (!ports_ok) {
            dlclose(handle);
            continue;
        }

        node->cfg_view.values = &node->spec.config;
        node->core_api = CccCoreApi{
            &cb_arena_alloc,
            &cb_get_port,
            &cb_port_publish,
            &cb_port_try_recv,
            &cb_register_service,
            &cb_get_service,
            &cb_cfg_get_i64,
            &cb_cfg_get_f64,
            &cb_cfg_get_bool,
            &cb_cfg_get_str,
            &cb_log,
            &cb_now_ns,
            &cb_rand_u64,
            &cb_register_wire_tap,
            &cb_get_stop_fd,
            &cb_enter_service_scope,
            &cb_leave_service_scope,
            node.get(),
        };

        impl_->node_order.push_back(nspec.id);
        impl_->nodes[nspec.id] = std::move(node);
    }

    if (!errors.empty()) {
        unload();
        return false;
    }

    // 3. Apply wire-level fault injectors
    for (const auto& fi : spec.fault_injectors) {
        auto it = impl_->nodes.find(fi.src_node);
        if (it == impl_->nodes.end() || !it->second->ports.count(fi.src_port)) {
            errors.push_back("fault_inject references unknown port '" + fi.src_node + "." + fi.src_port + "'");
            continue;
        }
        auto& ep = it->second->ports[fi.src_port];
        ep->drop_every = fi.drop_every;
        ep->freeze_after = fi.freeze_after;
    }

    // 3b. Attach conditional wire breakpoints (break_if)
    for (const auto& bp : spec.breakpoints) {
        auto it = impl_->nodes.find(bp.src_node);
        if (it == impl_->nodes.end() || !it->second->ports.count(bp.src_port)) {
            errors.push_back("break_if references unknown port '" + bp.src_node + "." + bp.src_port + "'");
            continue;
        }
        auto& ep = it->second->ports[bp.src_port];
        if (ep->dir != CCC_PORT_OUT) {
            errors.push_back("break_if target '" + bp.src_node + "." + bp.src_port + "' must be an output port");
            continue;
        }
        ActiveBreakpoint abp;
        abp.field_name = bp.field_name;
        abp.op = bp.op;
        abp.value = bp.value;
        abp.dump_path = bp.dump_path;

        if (bp.has_explicit_offset && bp.has_explicit_type) {
            abp.byte_offset = bp.byte_offset;
            abp.field_type = bp.field_type;
        } else {
            const CccApprovedContract* approved = find_approved_contract(ep->contract_sha256);
            if (!approved || !approved->canonical_schema ||
                !resolve_schema_field(approved->canonical_schema, ep->element_size,
                                      bp.field_name, abp.byte_offset, abp.field_type)) {
                errors.push_back("break_if could not resolve field '" + bp.field_name +
                                 "' on port '" + bp.src_node + "." + bp.src_port +
                                 "' (provide explicit offset and type if using external contract)");
                continue;
            }
        }
        if (abp.byte_offset + break_field_size(abp.field_type) > ep->element_size) {
            errors.push_back("break_if field '" + bp.field_name + "' exceeds element_size (" +
                             std::to_string(ep->element_size) + "B) on port '" +
                             bp.src_node + "." + bp.src_port + "'");
            continue;
        }
        ep->breakpoints.push_back(std::move(abp));
    }

    // 4. Validate & materialize wires (including optional atomic fallback wires)
    std::map<std::string, std::set<std::string>> adj;
    std::map<std::string, int> indegree;
    for (const auto& id : impl_->node_order) indegree[id] = 0;

    std::set<std::pair<std::string, std::string>> wired_inputs;

    for (const auto& w : spec.wires) {
        auto src_it = impl_->nodes.find(w.src_node);
        auto dst_it = impl_->nodes.find(w.dst_node);
        if (src_it == impl_->nodes.end()) {
            errors.push_back("Wire references unknown source node '" + w.src_node + "'");
            continue;
        }
        if (dst_it == impl_->nodes.end()) {
            errors.push_back("Wire references unknown destination node '" + w.dst_node + "'");
            continue;
        }
        const CccPortDescriptor* src_pd = nullptr;
        const CccPortDescriptor* dst_pd = nullptr;
        for (size_t i = 0; i < src_it->second->desc->port_count; ++i) {
            if (w.src_port == src_it->second->desc->ports[i].name) src_pd = &src_it->second->desc->ports[i];
        }
        for (size_t i = 0; i < dst_it->second->desc->port_count; ++i) {
            if (w.dst_port == dst_it->second->desc->ports[i].name) dst_pd = &dst_it->second->desc->ports[i];
        }
        if (!src_pd) {
            errors.push_back("Unknown source port '" + w.src_node + "." + w.src_port + "'");
            continue;
        }
        if (!dst_pd) {
            errors.push_back("Unknown destination port '" + w.dst_node + "." + w.dst_port + "'");
            continue;
        }
        const bool is_data_wire = (src_pd->dir == CCC_PORT_OUT && dst_pd->dir == CCC_PORT_IN);
        const bool is_svc_wire  = (src_pd->dir == CCC_PORT_SERVICE_PROV && dst_pd->dir == CCC_PORT_SERVICE_REQ);

        if (!is_data_wire && !is_svc_wire) {
            errors.push_back("Invalid wire direction from '" + w.src_node + "." + w.src_port +
                             "' to '" + w.dst_node + "." + w.dst_port + "'");
            continue;
        }
        if (std::memcmp(src_pd->contract_sha256, dst_pd->contract_sha256, 32) != 0) {
            errors.push_back("Contract hash mismatch on wire '" + w.src_node + "." + w.src_port +
                             "' -> '" + w.dst_node + "." + w.dst_port + "'");
            continue;
        }
        if (wired_inputs.count({w.dst_node, w.dst_port})) {
            errors.push_back("Destination port '" + w.dst_node + "." + w.dst_port + "' already wired");
            continue;
        }

        if (is_data_wire) {
            if (src_it->second->spec.thread_name == dst_it->second->spec.thread_name) {
                bool justified = w.allow_same_thread || !w.fallback_node.empty() ||
                                 src_it->second->spec.shadow || dst_it->second->spec.shadow;
                if (!justified) {
                    for (const auto& fi : spec.fault_injectors) {
                        if (fi.src_node == w.src_node && fi.src_port == w.src_port) {
                            justified = true;
                            break;
                        }
                    }
                }
                if (!justified) {
                    for (const auto& bp : spec.breakpoints) {
                        if (bp.src_node == w.src_node && bp.src_port == w.src_port) {
                            justified = true;
                            break;
                        }
                    }
                }
                if (!justified) {
                    for (const auto& ns : spec.nodes) {
                        if ((ns.granted_caps & CCC_CAP_WIRE_TAP) != 0) {
                            justified = true;
                            break;
                        }
                    }
                }
                if (!justified) {
                    errors.push_back(
                        "Same-thread data queue wire forbidden: '" + w.src_node + "." + w.src_port +
                        "' -> '" + w.dst_node + "." + w.dst_port + "' (both on thread '" +
                        src_it->second->spec.thread_name +
                        "'). Prefer direct functional interfaces (ccc::provides / ccc::uses) on a shared "
                        "thread, or pass { allow_same_thread = true } if a Layer 1 queue is intentionally required.");
                    continue;
                }
            }
            if (src_pd->element_size != dst_pd->element_size) {
                errors.push_back("Element size mismatch on data wire '" + w.src_node + "." + w.src_port +
                                 "' -> '" + w.dst_node + "." + w.dst_port + "'");
                continue;
            }
            wired_inputs.insert({w.dst_node, w.dst_port});
            auto q = std::make_shared<SpscRingQueue>(w.queue_depth, src_pd->element_size, w.overflow_policy);
            impl_->wire_records.push_back({w.src_node, w.src_port, w.dst_node, w.dst_port, q});

            std::shared_ptr<std::atomic<bool>> gate;
            std::shared_ptr<SpscRingQueue> fb_q;
            if (!w.fallback_node.empty()) {
                auto fb_it = impl_->nodes.find(w.fallback_node);
                if (fb_it == impl_->nodes.end() || !fb_it->second->ports.count(w.fallback_port)) {
                    errors.push_back("Fallback references unknown port '" + w.fallback_node + "." + w.fallback_port + "'");
                    continue;
                }
                gate = std::make_shared<std::atomic<bool>>(true); // true = primary active, false = fallback active
                fb_q = std::make_shared<SpscRingQueue>(w.queue_depth, src_pd->element_size, w.overflow_policy);
                impl_->wire_records.push_back({w.fallback_node, w.fallback_port, w.dst_node, w.dst_port, fb_q});
                src_it->second->fallback_gates.push_back(gate);
                fb_it->second->ports[w.fallback_port]->out_edges.push_back({fb_q, gate, false});
                if (adj[w.fallback_node].insert(w.dst_node).second) {
                    indegree[w.dst_node]++;
                }
            }

            src_it->second->ports[w.src_port]->out_edges.push_back({q, gate, true});
            dst_it->second->ports[w.dst_port]->in_queue = q;
            dst_it->second->ports[w.dst_port]->fallback_in_queue = fb_q;
            dst_it->second->ports[w.dst_port]->in_fallback_gate = gate;
        } else {
            if (src_it->second->spec.thread_name != dst_it->second->spec.thread_name) {
                errors.push_back("Cross-thread service wire forbidden: '" + w.src_node + "." + w.src_port +
                                 "' (thread '" + src_it->second->spec.thread_name + "') -> '" +
                                 w.dst_node + "." + w.dst_port + "' (thread '" +
                                 dst_it->second->spec.thread_name +
                                 "'). Attach both plugins to the same thread or use PORT_OUT->PORT_IN.");
                continue;
            }
            wired_inputs.insert({w.dst_node, w.dst_port});
            dst_it->second->ports[w.dst_port]->svc_provider = src_it->second->ports[w.src_port].get();
        }

        if (adj[w.src_node].insert(w.dst_node).second) {
            indegree[w.dst_node]++;
        }
    }

    // 5. Check all non-optional PORT_IN and PORT_SERVICE_REQ ports are wired
    for (const auto& [id, node] : impl_->nodes) {
        for (size_t i = 0; i < node->desc->port_count; ++i) {
            const auto& p = node->desc->ports[i];
            if ((p.dir == CCC_PORT_IN || p.dir == CCC_PORT_SERVICE_REQ) &&
                !p.optional && !wired_inputs.count({id, p.name})) {
                errors.push_back("Unsatisfied required port '" + id + "." + p.name + "'");
            }
        }
    }

    // 6. Cycle detection & topological sort (Kahn's algorithm)
    std::vector<std::string> ready;
    for (const auto& id : impl_->node_order) {
        if (indegree[id] == 0) ready.push_back(id);
    }
    std::vector<std::string> topo_order;
    while (!ready.empty()) {
        std::string u = ready.front();
        ready.erase(ready.begin());
        topo_order.push_back(u);
        for (const auto& v : adj[u]) {
            if (--indegree[v] == 0) ready.push_back(v);
        }
    }
    if (topo_order.size() != impl_->nodes.size()) {
        errors.push_back("Topology cycle detected in Layer 4 wiring graph.");
    } else {
        impl_->node_order = std::move(topo_order);
    }

    if (!errors.empty()) {
        unload();
        return false;
    }

    return true;
}

bool Engine::save_snapshot(const std::string& path, std::vector<std::string>& errors) const {
    if (!impl_) { errors.push_back("Engine not loaded."); return false; }
    EngineSnapshot snap;
    if (!impl_->capture_snapshot(snap, errors)) return false;

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) { errors.push_back("Cannot open snapshot file for writing: " + path); return false; }
    const uint32_t magic = 0x53434343u; // "CCCS"
    const uint64_t ncount = snap.nodes.size();
    ofs.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    ofs.write(reinterpret_cast<const char*>(&snap.virtual_clock_ns), sizeof(snap.virtual_clock_ns));
    ofs.write(reinterpret_cast<const char*>(&snap.tick), sizeof(snap.tick));
    ofs.write(reinterpret_cast<const char*>(&ncount), sizeof(ncount));
    for (const auto& ns : snap.nodes) {
        uint32_t idlen = static_cast<uint32_t>(ns.id.size());
        uint64_t blen = ns.bytes.size();
        uint64_t aoff = ns.arena_offset;
        ofs.write(reinterpret_cast<const char*>(&idlen), sizeof(idlen));
        ofs.write(ns.id.data(), idlen);
        ofs.write(reinterpret_cast<const char*>(&ns.tier), sizeof(ns.tier));
        ofs.write(reinterpret_cast<const char*>(&ns.rng_state), sizeof(ns.rng_state));
        ofs.write(reinterpret_cast<const char*>(&aoff), sizeof(aoff));
        ofs.write(reinterpret_cast<const char*>(&blen), sizeof(blen));
        if (blen > 0) ofs.write(reinterpret_cast<const char*>(ns.bytes.data()), static_cast<std::streamsize>(blen));
    }
    return ofs.good();
}

bool Engine::load_snapshot(const std::string& path, std::vector<std::string>& errors) {
    if (!impl_) { errors.push_back("Engine not loaded."); return false; }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) { errors.push_back("Cannot open snapshot file: " + path); return false; }
    uint32_t magic = 0;
    uint64_t ncount = 0;
    EngineSnapshot snap;
    ifs.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    ifs.read(reinterpret_cast<char*>(&snap.virtual_clock_ns), sizeof(snap.virtual_clock_ns));
    ifs.read(reinterpret_cast<char*>(&snap.tick), sizeof(snap.tick));
    ifs.read(reinterpret_cast<char*>(&ncount), sizeof(ncount));
    if (!ifs || magic != 0x53434343u) {
        errors.push_back("Invalid snapshot file magic: " + path);
        return false;
    }
    for (uint64_t i = 0; i < ncount; ++i) {
        NodeStateSnap ns;
        uint32_t idlen = 0;
        uint64_t blen = 0, aoff = 0;
        ifs.read(reinterpret_cast<char*>(&idlen), sizeof(idlen));
        ns.id.resize(idlen);
        ifs.read(ns.id.data(), idlen);
        ifs.read(reinterpret_cast<char*>(&ns.tier), sizeof(ns.tier));
        ifs.read(reinterpret_cast<char*>(&ns.rng_state), sizeof(ns.rng_state));
        ifs.read(reinterpret_cast<char*>(&aoff), sizeof(aoff));
        ifs.read(reinterpret_cast<char*>(&blen), sizeof(blen));
        ns.arena_offset = static_cast<size_t>(aoff);
        ns.bytes.resize(static_cast<size_t>(blen));
        if (blen > 0) ifs.read(reinterpret_cast<char*>(ns.bytes.data()), static_cast<std::streamsize>(blen));
        if (!ifs) { errors.push_back("Truncated snapshot file: " + path); return false; }
        snap.nodes.push_back(std::move(ns));
    }
    return impl_->restore_snapshot(snap, errors);
}

bool Engine::hot_reload_node(const std::string& node_id,
                             const std::string& new_so_path,
                             std::vector<std::string>& errors) {
    if (!impl_) { errors.push_back("Engine not loaded."); return false; }
    auto it = impl_->nodes.find(node_id);
    if (it == impl_->nodes.end()) {
        errors.push_back("hot_reload_node: unknown node '" + node_id + "'");
        return false;
    }
    auto& node = it->second;

    if (!impl_->verify_sig_pubkey.empty()) {
        std::string sig_err;
        if (!verify_plugin_ed25519(impl_->verify_sig_pubkey, new_so_path, sig_err)) {
            errors.push_back("Hot-reload signature gatekeeper rejected: " + sig_err);
            return false;
        }
    }

    ElfVerifyResult elf = verify_plugin_elf(new_so_path, impl_->max_plugin_bytes);
    if (!elf.ok) {
        for (const auto& e : elf.errors) errors.push_back("Hot-reload ELF gatekeeper rejected: " + e);
        return false;
    }

    // Tier-2 save state before closing old plugin
    std::vector<uint8_t> tier2_saved;
    bool has_tier2_state = false;
    if (node->desc->memory_tier != CCC_MEM_STATIC_ONLY && node->desc->save_state && node->instance) {
        tier2_saved.resize(64 * 1024, 0);
        CccWriteBuffer wb{tier2_saved.data(), tier2_saved.size(), 0};
        if (!node->desc->save_state(node->instance, &wb)) {
            errors.push_back("Hot-reload save_state() failed for '" + node_id + "'");
            return false;
        }
        tier2_saved.resize(wb.size);
        has_tier2_state = true;
    }

    const bool is_tier1 = (node->desc->memory_tier == CCC_MEM_STATIC_ONLY);
    if (!is_tier1 && node->instance && node->desc->shutdown) {
        node->desc->shutdown(node->instance, &node->core_api);
        node->instance = nullptr;
    }
    if (node->dl_handle) {
        dlclose(node->dl_handle);
        node->dl_handle = nullptr;
    }

    void* new_handle = dlopen(new_so_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!new_handle) {
        errors.push_back("Hot-reload dlopen failed: " + std::string(dlerror()));
        return false;
    }
    auto describe_fn = reinterpret_cast<CccPluginDescribeFn>(dlsym(new_handle, "plugin_describe"));
    const CccPluginDescriptor* new_desc = describe_fn ? describe_fn() : nullptr;
    if (!new_desc) {
        dlclose(new_handle);
        errors.push_back("Hot-reload plugin_describe() failed for '" + new_so_path + "'");
        return false;
    }

    node->dl_handle = new_handle;
    node->desc = new_desc;
    node->spec.plugin_path = new_so_path;

    if (is_tier1) {
        // Tier-1 zero-serialization hot-reload: pass identical state_arena pointer!
        // (instance already points into node->state_arena.data())
        std::cout << "[HOT-RELOAD] Node '" << node_id << "' swapped in-place (Tier-1 arena preserved)\n";
    } else {
        if (new_desc->init && !new_desc->init(&node->instance, &node->core_api, &node->cfg_view)) {
            errors.push_back("Hot-reload init() failed for '" + node_id + "'");
            return false;
        }
        if (has_tier2_state && new_desc->load_state) {
            CccReadBuffer rb{tier2_saved.data(), tier2_saved.size(), 0};
            if (!new_desc->load_state(node->instance, &rb)) {
                errors.push_back("Hot-reload load_state() failed for '" + node_id + "'");
                return false;
            }
        }
        std::cout << "[HOT-RELOAD] Node '" << node_id << "' swapped (Tier-2 state restored)\n";
    }
    return true;
}

bool Engine::run(const RunOptions& opts, std::vector<std::string>& errors) {
    if (!impl_) {
        errors.push_back("Engine not loaded.");
        return false;
    }
    if (opts.validate_only) return true;

    g_stop_requested.store(false);
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    impl_->shared.replay_mode = opts.deterministic_replay ||
                                !opts.replay_log_path.empty() ||
                                (opts.replay_blackbox != nullptr);
    impl_->shared.virtual_clock_ns.store(0, std::memory_order_relaxed);
    impl_->shared.current_tick.store(0, std::memory_order_relaxed);
    impl_->shared.recording = !opts.record_log_path.empty() || !opts.blackbox_out_path.empty();
    impl_->shared.recorded_packets.clear();
    impl_->ring_snapshots.clear();

    // Precompute plugin SHA-256 manifest if .blackbox recording is enabled
    std::vector<BlackboxPluginHash> bb_plugin_hashes;
    bool blackbox_written = false;
    if (!opts.blackbox_out_path.empty()) {
        for (const auto& id : impl_->node_order) {
            const auto& node = impl_->nodes[id];
            BlackboxPluginHash ph;
            ph.node_id = id;
            ph.plugin_basename = std::filesystem::path(node->spec.plugin_path).filename().string();
            std::string herr;
            if (!sha256_file(node->spec.plugin_path, ph.sha256, herr)) {
                errors.push_back("Blackbox plugin hash failed: " + herr);
                return false;
            }
            bb_plugin_hashes.push_back(std::move(ph));
        }
    }

    auto build_blackbox_bundle = [&](const std::string& reason, int32_t sig) -> BlackboxBundle {
        BlackboxBundle bb;
        bb.rng_seed = opts.rng_seed;
        bb.trigger_tick = impl_->shared.current_tick.load(std::memory_order_relaxed);
        bb.trigger_signal = sig;
        bb.reason = reason;
        bb.lua_topology = opts.lua_topology_source;
        bb.plugins = bb_plugin_hashes;

        if (!impl_->ring_snapshots.empty()) {
            const EngineSnapshot& base = impl_->ring_snapshots.front();
            bb.base_snapshot.virtual_clock_ns = base.virtual_clock_ns;
            bb.base_snapshot.tick = base.tick;
            for (const auto& ns : base.nodes) {
                BlackboxNodeState bns;
                bns.id = ns.id;
                bns.tier = ns.tier;
                bns.rng_state = ns.rng_state;
                bns.arena_offset = ns.arena_offset;
                bns.bytes = ns.bytes;
                bb.base_snapshot.nodes.push_back(std::move(bns));
            }
            std::lock_guard<std::mutex> lk(impl_->shared.rec_mu);
            for (const auto& pkt : impl_->shared.recorded_packets) {
                if (pkt.tick > base.tick) {
                    BlackboxPacket bp;
                    bp.tick = pkt.tick;
                    bp.timestamp_ns = pkt.timestamp_ns;
                    bp.src_node = pkt.src_node;
                    bp.src_port = pkt.src_port;
                    bp.payload = pkt.payload;
                    bb.packets.push_back(std::move(bp));
                }
            }
        }
        return bb;
    };

    // Seed per-node deterministic PRNGs
    for (const auto& id : impl_->node_order) {
        impl_->nodes[id]->rng_state = opts.rng_seed ^ fnv1a_64(id);
    }

    // 1. Initialize all nodes in topological order
    for (const auto& id : impl_->node_order) {
        auto& node = impl_->nodes[id];
        if (node->desc->init) {
            bool ok = false;
            {
                PluginAllocGuard alloc_guard(&node->alloc_tracker, /*in_tick=*/false);
                ok = node->desc->init(&node->instance, &node->core_api, &node->cfg_view);
            }
            if (node->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                errors.push_back("Node '" + id + "' exceeded max_host_mb hard limit during init().");
                return false;
            }
            if (!ok) {
                errors.push_back("Node '" + id + "' init() failed.");
                return false;
            }
        }
    }

    // Optional initial snapshot load (restores Tier-1 arena / Tier-2 hooks + virtual clock)
    if (!opts.load_snapshot_path.empty()) {
        if (!load_snapshot(opts.load_snapshot_path, errors)) return false;
    }

    // Optional offline .blackbox base snapshot restore
    if (opts.replay_blackbox != nullptr) {
        EngineSnapshot base_snap;
        base_snap.virtual_clock_ns = opts.replay_blackbox->base_snapshot.virtual_clock_ns;
        base_snap.tick = opts.replay_blackbox->base_snapshot.tick;
        for (const auto& bns : opts.replay_blackbox->base_snapshot.nodes) {
            NodeStateSnap ns;
            ns.id = bns.id;
            ns.tier = bns.tier;
            ns.rng_state = bns.rng_state;
            ns.arena_offset = static_cast<size_t>(bns.arena_offset);
            ns.bytes = bns.bytes;
            base_snap.nodes.push_back(std::move(ns));
        }
        if (!impl_->restore_snapshot(base_snap, errors)) return false;
    }

    // Install async-signal-safe crash handler and stage tick-0 snapshot if --blackbox is active
    struct BlackboxCrashGuard {
        bool active = false;
        ~BlackboxCrashGuard() {
            if (active) uninstall_blackbox_crash_handlers();
        }
    } bb_crash_guard;

    if (!opts.blackbox_out_path.empty()) {
        install_blackbox_crash_handlers(opts.blackbox_out_path);
        bb_crash_guard.active = true;
        EngineSnapshot init_snap;
        std::vector<std::string> snap_errs;
        if (impl_->capture_snapshot(init_snap, snap_errs)) {
            impl_->ring_snapshots.push_back(std::move(init_snap));
            stage_blackbox_for_crash(build_blackbox_bundle("crash_signal", 0));
        }
    }

    if (impl_->shared.replay_mode) {
        // Deterministic Virtual-Clock & Single-Threaded Topological Barrier Scheduler
        std::vector<RecordedPacket> replay_pkts;
        std::set<std::string> boundary_recorded_nodes;
        if (opts.replay_blackbox != nullptr) {
            for (const auto& bp : opts.replay_blackbox->packets) {
                RecordedPacket rp;
                rp.tick = bp.tick;
                rp.timestamp_ns = bp.timestamp_ns;
                rp.src_node = bp.src_node;
                rp.src_port = bp.src_port;
                rp.payload = bp.payload;
                auto it = impl_->nodes.find(rp.src_node);
                if (it != impl_->nodes.end() &&
                    it->second->desc->determinism_tier == CCC_DET_NON_DETERMINISTIC) {
                    boundary_recorded_nodes.insert(rp.src_node);
                }
                replay_pkts.push_back(std::move(rp));
            }
        } else if (!opts.replay_log_path.empty()) {
            if (!read_pod_log(opts.replay_log_path, replay_pkts)) {
                errors.push_back("Failed to read replay POD log: " + opts.replay_log_path);
                return false;
            }
            for (const auto& p : replay_pkts) {
                auto it = impl_->nodes.find(p.src_node);
                if (it != impl_->nodes.end() &&
                    it->second->desc->determinism_tier == CCC_DET_NON_DETERMINISTIC) {
                    boundary_recorded_nodes.insert(p.src_node);
                }
            }
        }

        // Derive base tick period from fastest declared thread
        double max_hz = 50.0;
        for (const auto& [_, ts] : impl_->threads) {
            if (ts.hz > max_hz) max_hz = ts.hz;
        }
        const uint64_t dt_ns = static_cast<uint64_t>(1e9 / max_hz);
        const int target_ticks = (opts.max_ticks > 0) ? opts.max_ticks : 10;

        bool did_rewind = false;
        size_t pkt_cursor = 0;

        // Invoke optional on_thread_start() hooks sequentially before first tick in replay mode
        std::vector<LoadedNode*> replay_started;
        for (const auto& id : impl_->node_order) {
            auto& node = impl_->nodes[id];
            if (node->desc->on_thread_start) {
                bool ok = false;
                {
                    PluginAllocGuard alloc_guard(&node->alloc_tracker, /*in_tick=*/false);
                    ok = node->desc->on_thread_start(node->instance, &node->core_api);
                }
                if (!ok) {
                    errors.push_back("Node '" + id + "' on_thread_start() failed.");
                    for (auto it = replay_started.rbegin(); it != replay_started.rend(); ++it) {
                        if ((*it)->desc->on_thread_stop) {
                            PluginAllocGuard stop_guard(&(*it)->alloc_tracker, /*in_tick=*/false);
                            (*it)->desc->on_thread_stop((*it)->instance, &(*it)->core_api);
                        }
                    }
                    return false;
                }
                if (node->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                    errors.push_back("Node '" + id + "' exceeded max_host_mb hard limit during on_thread_start().");
                    for (auto it = replay_started.rbegin(); it != replay_started.rend(); ++it) {
                        if ((*it)->desc->on_thread_stop) {
                            PluginAllocGuard stop_guard(&(*it)->alloc_tracker, /*in_tick=*/false);
                            (*it)->desc->on_thread_stop((*it)->instance, &(*it)->core_api);
                        }
                    }
                    return false;
                }
            }
            replay_started.push_back(node.get());
        }

        auto stop_replay_threads = [&]() {
            for (auto it = replay_started.rbegin(); it != replay_started.rend(); ++it) {
                if ((*it)->desc->on_thread_stop) {
                    PluginAllocGuard stop_guard(&(*it)->alloc_tracker, /*in_tick=*/false);
                    (*it)->desc->on_thread_stop((*it)->instance, &(*it)->core_api);
                }
            }
            replay_started.clear();
        };

        for (int t = 1; t <= target_ticks && !g_stop_requested.load(); ++t) {
            uint64_t cur_tick = impl_->shared.current_tick.load(std::memory_order_relaxed) + 1;
            impl_->shared.current_tick.store(cur_tick, std::memory_order_relaxed);
            impl_->shared.virtual_clock_ns.fetch_add(dt_ns, std::memory_order_relaxed);

            // Optional mid-run hot-reload
            if (!opts.hot_reload.node_id.empty() && opts.hot_reload.at_tick == static_cast<int>(cur_tick)) {
                if (!hot_reload_node(opts.hot_reload.node_id, opts.hot_reload.new_so_path, errors)) {
                    return false;
                }
            }

            // Boundary Replay: inject recorded outputs of DET_NON_DETERMINISTIC nodes for this tick
            while (pkt_cursor < replay_pkts.size() && replay_pkts[pkt_cursor].tick <= cur_tick) {
                const auto& rp = replay_pkts[pkt_cursor++];
                if (boundary_recorded_nodes.count(rp.src_node)) {
                    auto nit = impl_->nodes.find(rp.src_node);
                    if (nit != impl_->nodes.end() && nit->second->ports.count(rp.src_port)) {
                        auto* ep = nit->second->ports[rp.src_port].get();
                        for (auto& edge : ep->out_edges) {
                            edge.queue->push(rp.payload.data(), rp.payload.size());
                        }
                    }
                }
            }

            // Step all nodes in strict topological order
            for (const auto& id : impl_->node_order) {
                auto& node = impl_->nodes[id];
                if (boundary_recorded_nodes.count(id)) continue; // Replaced by recorded boundary output
                if (node->desc->tick) {
                    auto t0 = std::chrono::steady_clock::now();
                    {
                        PluginAllocGuard alloc_guard(&node->alloc_tracker, /*in_tick=*/true);
                        node->desc->tick(node->instance, &node->core_api);
                    }
                    const uint64_t elapsed_ns = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count());
                    node->metrics.record_tick(elapsed_ns);
                    if (node->alloc_tracker.init_only_tripped.load(std::memory_order_relaxed)) {
                        errors.push_back("Node '" + id + "' (MEM_INIT_ONLY) allocated heap memory during tick().");
                        stop_replay_threads();
                        return false;
                    }
                    if (node->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                        errors.push_back("Node '" + id + "' exceeded max_host_mb hard limit during tick().");
                        stop_replay_threads();
                        return false;
                    }
                    if (node->spec.max_tick_ms > 0.0) {
                        const double elapsed_ms = static_cast<double>(elapsed_ns) / 1e6;
                        if (elapsed_ms > node->spec.max_tick_ms) {
                            node->metrics.deadline_misses.fetch_add(1, std::memory_order_relaxed);
                            if (!node->deadline_tripped) {
                                node->deadline_tripped = true;
                                for (auto& g : node->fallback_gates) g->store(false, std::memory_order_release);
                                std::cout << "[WATCHDOG] Node '" << id << "' missed deadline ("
                                          << elapsed_ms << "ms > " << node->spec.max_tick_ms
                                          << "ms) -> atomic fallback activated!\n";
                                if (!opts.blackbox_out_path.empty() && !blackbox_written) {
                                    std::string bberr;
                                    if (write_blackbox_file(opts.blackbox_out_path,
                                                            build_blackbox_bundle("watchdog:" + id, 0), bberr)) {
                                        blackbox_written = true;
                                    }
                                }
                            }
                        }
                    }
                    if (impl_->shared.breakpoint_hit.load(std::memory_order_acquire)) {
                        break; // Freeze virtual clock immediately on conditional wire breakpoint
                    }
                }
            }

            if (impl_->shared.breakpoint_hit.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lk(impl_->shared.bp_mu);
                std::cout << "[BREAKPOINT] Triggered on " << impl_->shared.bp_src_node << "."
                          << impl_->shared.bp_src_port << " at tick=" << impl_->shared.bp_tick
                          << " virtual_clock_ns=" << impl_->shared.bp_timestamp_ns
                          << " (" << impl_->shared.bp_summary << ")\n";
                std::cout << "[BREAKPOINT] Frozen port payload (" << impl_->shared.bp_payload.size()
                          << " bytes): ";
                for (size_t bi = 0; bi < impl_->shared.bp_payload.size(); ++bi) {
                    char hb[4];
                    std::snprintf(hb, sizeof(hb), "%02x", impl_->shared.bp_payload[bi]);
                    std::cout << hb;
                }
                std::cout << "\n";
                std::cout << "[BREAKPOINT] Frozen arena state:\n";
                for (const auto& nid : impl_->node_order) {
                    auto& n = impl_->nodes[nid];
                    std::cout << "  node=" << nid << " tier=" << n->desc->memory_tier
                              << " arena_used=" << n->arena_offset << "B/" << n->state_arena.size() << "B";
                    if (n->arena_offset > 0) {
                        std::cout << " head=";
                        size_t preview = std::min<size_t>(n->arena_offset, 16);
                        for (size_t bi = 0; bi < preview; ++bi) {
                            char hb[4];
                            std::snprintf(hb, sizeof(hb), "%02x", n->state_arena[bi]);
                            std::cout << hb;
                        }
                    }
                    std::cout << "\n";
                }
                if (!impl_->shared.bp_dump_path.empty()) {
                    if (save_snapshot(impl_->shared.bp_dump_path, errors)) {
                        std::cout << "[BREAKPOINT] Saved frozen snapshot to " << impl_->shared.bp_dump_path << "\n";
                    } else {
                        stop_replay_threads();
                        return false;
                    }
                }
                break;
            }

            // Check memory traps on all nodes (including tickless `provides` sinks)
            for (const auto& id : impl_->node_order) {
                auto& node = impl_->nodes[id];
                if (node->alloc_tracker.init_only_tripped.load(std::memory_order_relaxed)) {
                    errors.push_back("Node '" + id + "' (MEM_INIT_ONLY) allocated heap memory during tick().");
                    stop_replay_threads();
                    return false;
                }
                if (node->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                    errors.push_back("Node '" + id + "' exceeded max_host_mb hard limit during tick().");
                    stop_replay_threads();
                    return false;
                }
            }

            // Ring-buffer save states (keep enough ticks for rewind & .blackbox)
            size_t max_ring = (!opts.blackbox_out_path.empty() && opts.blackbox_window_ticks > 0)
                                  ? opts.blackbox_window_ticks
                                  : 32u;
            if (opts.rewind_ticks_back > 0 && static_cast<size_t>(opts.rewind_ticks_back + 4) > max_ring) {
                max_ring = static_cast<size_t>(opts.rewind_ticks_back + 4);
            }
            EngineSnapshot snap;
            if (impl_->capture_snapshot(snap, errors)) {
                impl_->ring_snapshots.push_back(std::move(snap));
                while (impl_->ring_snapshots.size() > max_ring) impl_->ring_snapshots.pop_front();
            }

            // Stage .blackbox crash bundle for async-signal-safe signal dumping
            if (!opts.blackbox_out_path.empty()) {
                stage_blackbox_for_crash(build_blackbox_bundle("crash_signal", 0));
                if (opts.blackbox_at_tick > 0 && opts.blackbox_at_tick == static_cast<int>(cur_tick)) {
                    std::string bberr;
                    if (!write_blackbox_file(opts.blackbox_out_path,
                                             build_blackbox_bundle("manual", 0), bberr)) {
                        errors.push_back(bberr);
                        return false;
                    }
                    blackbox_written = true;
                }
            }

            // Optional save-at-tick
            if (!opts.save_snapshot_path.empty() && opts.save_at_tick == static_cast<int>(cur_tick)) {
                if (!save_snapshot(opts.save_snapshot_path, errors)) return false;
            }

            // Optional instant rewind test
            if (!did_rewind && opts.rewind_at_tick > 0 && static_cast<int>(cur_tick) == opts.rewind_at_tick &&
                opts.rewind_ticks_back > 0 &&
                impl_->ring_snapshots.size() > static_cast<size_t>(opts.rewind_ticks_back)) {
                did_rewind = true;
                size_t target_idx = impl_->ring_snapshots.size() - 1 - static_cast<size_t>(opts.rewind_ticks_back);
                const EngineSnapshot target_snap = impl_->ring_snapshots[target_idx];
                std::cout << "[REWIND] Restoring ring-buffer save state from tick "
                          << target_snap.tick << " (was at tick " << cur_tick << ")\n";
                if (!impl_->restore_snapshot(target_snap, errors)) return false;
                t -= opts.rewind_ticks_back;
            }

            if (opts.replay_pace_ms > 0 &&
                (opts.fast_forward_to_tick <= 0 || static_cast<int>(cur_tick) >= opts.fast_forward_to_tick)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(opts.replay_pace_ms));
            }
        }
        stop_replay_threads();
    } else {
        // Live Threaded Mode: PREEMPT_RT hooks, lock-free RT logging,
        // drift-free clock_nanosleep, and deterministic wave-ordered safe shutdown.
        std::map<std::string, std::vector<LoadedNode*>> thread_nodes;
        for (const auto& id : impl_->node_order) {
            auto& node = impl_->nodes[id];
            thread_nodes[node->spec.thread_name].push_back(node.get());
        }

        // Compute thread-level topological shutdown waves from cross-thread data wires.
        // Wave 0 = producer threads; wave k+1 = threads consuming from wave k.
        std::map<std::string, std::set<std::string>> thr_adj;
        std::map<std::string, int> thr_indeg;
        for (const auto& [tname, _] : impl_->threads) {
            thr_indeg[tname] = 0;
        }
        for (const auto& w : impl_->spec.wires) {
            auto sit = impl_->nodes.find(w.src_node);
            auto dit = impl_->nodes.find(w.dst_node);
            if (sit == impl_->nodes.end() || dit == impl_->nodes.end()) continue;
            const std::string& st = sit->second->spec.thread_name;
            const std::string& dt = dit->second->spec.thread_name;
            if (st != dt && thr_adj[st].insert(dt).second) {
                thr_indeg[dt]++;
            }
        }
        std::map<std::string, int> thread_wave;
        std::deque<std::string> q;
        for (const auto& [tname, deg] : thr_indeg) {
            if (deg == 0) {
                thread_wave[tname] = 0;
                q.push_back(tname);
            }
        }
        while (!q.empty()) {
            std::string u = q.front();
            q.pop_front();
            for (const std::string& v : thr_adj[u]) {
                thread_wave[v] = std::max(thread_wave[v], thread_wave[u] + 1);
                if (--thr_indeg[v] == 0) q.push_back(v);
            }
        }
        int max_wave = 0;
        for (const auto& [tname, _] : impl_->threads) {
            if (!thread_wave.count(tname)) thread_wave[tname] = 0; // Thread-level cycle fallback
            max_wave = std::max(max_wave, thread_wave[tname]);
        }

#if defined(__linux__)
        bool any_rt_requested = opts.enable_rt;
        for (const auto& [_, ts] : impl_->threads) {
            if (ts.priority > 0) any_rt_requested = true;
        }
        if (any_rt_requested) {
            apply_process_mlockall(opts.enable_rt);
        }
#endif

        struct WorkerControl {
            std::string name;
            ThreadSpec spec;
            int wave = 0;
            int stop_fd = -1;
            std::atomic<bool> stop_flag{false};
            std::atomic<bool> exited{false};
            std::atomic<uint64_t> ticks_done{0};
            std::unique_ptr<RtLogRing> log_ring;
            ThreadMetrics* metrics = nullptr;
            std::thread thr;
        };

        auto wake_worker = [](WorkerControl* wc) {
            wc->stop_flag.store(true, std::memory_order_release);
#if defined(__linux__)
            if (wc->stop_fd >= 0) {
                uint64_t one = 1;
                ssize_t unused = ::write(wc->stop_fd, &one, sizeof(one));
                (void)unused;
            }
#endif
        };

        RtLogWriter log_writer;
        std::vector<std::unique_ptr<WorkerControl>> workers;
        impl_->thread_metrics.clear();

        for (const auto& [tname, tspec] : impl_->threads) {
            auto tm = std::make_unique<ThreadMetrics>();
            auto wc = std::make_unique<WorkerControl>();
            wc->name = tname;
            wc->spec = tspec;
            wc->wave = thread_wave[tname];
#if defined(__linux__)
            wc->stop_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
#endif
            wc->log_ring = std::make_unique<RtLogRing>();
            wc->metrics = tm.get();
            log_writer.register_ring(wc->log_ring.get());
            impl_->thread_metrics[tname] = std::move(tm);
            workers.push_back(std::move(wc));
        }

        // Start low-priority background RT log writer before launching worker threads
        log_writer.start();

        std::mutex worker_err_mu;
        std::vector<std::string> worker_errors;
        std::atomic<bool> fatal_error{false};
        const auto start_tp = std::chrono::steady_clock::now();

        for (auto& wc_ptr : workers) {
            WorkerControl* wc = wc_ptr.get();
            auto nodes_on_thr = thread_nodes[wc->name];
            wc->thr = std::thread([wc, nodes_on_thr, opts, &worker_err_mu, &worker_errors, &fatal_error]() {
                tl_rt_log_ring = wc->log_ring.get();
                tl_worker_stop_fd = wc->stop_fd;

#if defined(__linux__)
                if (opts.enable_rt || wc->spec.priority > 0 || wc->spec.cpu >= 0) {
                    apply_thread_rt_policy(wc->spec, opts.enable_rt);
                }
#endif

                if (opts.enable_seccomp) {
                    uint32_t thread_caps = CCC_CAP_NONE;
                    for (LoadedNode* n : nodes_on_thr) thread_caps |= n->spec.granted_caps;
                    std::string sec_err;
                    if (!install_thread_seccomp_bpf(thread_caps, wc->spec.name, sec_err)) {
                        std::lock_guard<std::mutex> lk(worker_err_mu);
                        worker_errors.push_back(sec_err);
                        fatal_error.store(true, std::memory_order_release);
                        g_stop_requested.store(true);
                        wc->exited.store(true, std::memory_order_release);
                        tl_rt_log_ring = nullptr;
                        return;
                    }
                    char msg[192];
                    std::snprintf(msg, sizeof(msg),
                                  "Installed per-thread BPF filter on thread '%s' (caps=0x%x)",
                                  wc->spec.name.c_str(), thread_caps);
                    emit_rt_or_sync_log("SECCOMP", "", msg);
                }

                const uint64_t period_ns = (wc->spec.hz > 0.0)
                                               ? static_cast<uint64_t>(1e9 / wc->spec.hz)
                                               : 0ull;
#if defined(__linux__)
                struct timespec next_wakeup{};
                if (period_ns > 0) {
                    clock_gettime(CLOCK_MONOTONIC, &next_wakeup);
                }
#endif

                // Invoke optional on_thread_start() hooks on this worker thread before the first tick
                std::vector<LoadedNode*> started_nodes;
                bool start_ok = true;
                for (LoadedNode* n : nodes_on_thr) {
                    if (n->desc->on_thread_start) {
                        bool ok = false;
                        {
                            PluginAllocGuard alloc_guard(&n->alloc_tracker, /*in_tick=*/false);
                            ok = n->desc->on_thread_start(n->instance, &n->core_api);
                        }
                        if (!ok) {
                            std::lock_guard<std::mutex> lk(worker_err_mu);
                            worker_errors.push_back("Node '" + n->spec.id + "' on_thread_start() failed.");
                            fatal_error.store(true, std::memory_order_release);
                            g_stop_requested.store(true);
                            start_ok = false;
                            break;
                        }
                        if (n->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                            std::lock_guard<std::mutex> lk(worker_err_mu);
                            worker_errors.push_back("Node '" + n->spec.id +
                                                    "' exceeded max_host_mb hard limit during on_thread_start().");
                            fatal_error.store(true, std::memory_order_release);
                            g_stop_requested.store(true);
                            start_ok = false;
                            break;
                        }
                    }
                    started_nodes.push_back(n);
                }

                uint64_t ticks = 0;
                while (start_ok &&
                       !wc->stop_flag.load(std::memory_order_acquire) &&
                       !g_stop_requested.load(std::memory_order_acquire)) {
                    for (LoadedNode* n : nodes_on_thr) {
                        if (n->desc->tick) {
                            auto t0 = std::chrono::steady_clock::now();
                            {
                                PluginAllocGuard alloc_guard(&n->alloc_tracker, /*in_tick=*/true);
                                n->desc->tick(n->instance, &n->core_api);
                            }
                            const uint64_t elapsed_ns = static_cast<uint64_t>(
                                std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count());
                            n->metrics.record_tick(elapsed_ns);

                            if (n->alloc_tracker.init_only_tripped.load(std::memory_order_relaxed)) {
                                std::lock_guard<std::mutex> lk(worker_err_mu);
                                worker_errors.push_back("Node '" + n->spec.id +
                                                        "' (MEM_INIT_ONLY) allocated heap memory during tick().");
                                fatal_error.store(true, std::memory_order_release);
                                g_stop_requested.store(true);
                                break;
                            }
                            if (n->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                                std::lock_guard<std::mutex> lk(worker_err_mu);
                                worker_errors.push_back("Node '" + n->spec.id +
                                                        "' exceeded max_host_mb hard limit during tick().");
                                fatal_error.store(true, std::memory_order_release);
                                g_stop_requested.store(true);
                                break;
                            }
                            if (n->spec.max_tick_ms > 0.0) {
                                const double elapsed_ms = static_cast<double>(elapsed_ns) / 1e6;
                                if (elapsed_ms > n->spec.max_tick_ms) {
                                    n->metrics.deadline_misses.fetch_add(1, std::memory_order_relaxed);
                                    if (!n->deadline_tripped) {
                                        n->deadline_tripped = true;
                                        for (auto& g : n->fallback_gates) g->store(false, std::memory_order_release);
                                        char wmsg[192];
                                        std::snprintf(wmsg, sizeof(wmsg),
                                                      "Node '%s' missed deadline (%.3fms > %.3fms) -> atomic fallback activated!",
                                                      n->spec.id.c_str(), elapsed_ms, n->spec.max_tick_ms);
                                        emit_rt_or_sync_log("WATCHDOG", "", wmsg);
                                    }
                                }
                            }
                        }
                    }

                    // Check memory traps on all nodes on this thread (including tickless `provides` sinks)
                    if (!fatal_error.load(std::memory_order_acquire)) {
                        for (LoadedNode* n : nodes_on_thr) {
                            if (n->alloc_tracker.init_only_tripped.load(std::memory_order_relaxed)) {
                                std::lock_guard<std::mutex> lk(worker_err_mu);
                                worker_errors.push_back("Node '" + n->spec.id +
                                                        "' (MEM_INIT_ONLY) allocated heap memory during tick().");
                                fatal_error.store(true, std::memory_order_release);
                                g_stop_requested.store(true);
                                break;
                            }
                            if (n->alloc_tracker.hard_tripped.load(std::memory_order_relaxed)) {
                                std::lock_guard<std::mutex> lk(worker_err_mu);
                                worker_errors.push_back("Node '" + n->spec.id +
                                                        "' exceeded max_host_mb hard limit during tick().");
                                fatal_error.store(true, std::memory_order_release);
                                g_stop_requested.store(true);
                                break;
                            }
                        }
                    }

                    ++ticks;
                    wc->ticks_done.store(ticks, std::memory_order_release);
                    wc->metrics->ticks.store(ticks, std::memory_order_relaxed);

                    if (fatal_error.load(std::memory_order_acquire)) break;
                    // Wave 0 (producers) honors max_ticks directly; downstream waves drain until stopped by coordinator
                    if (wc->wave == 0 && opts.max_ticks > 0 && ticks >= static_cast<uint64_t>(opts.max_ticks)) {
                        break;
                    }

                    if (period_ns > 0) {
#if defined(__linux__)
                        timespec_add_ns(next_wakeup, period_ns);
                        struct timespec now_ts{};
                        clock_gettime(CLOCK_MONOTONIC, &now_ts);
                        if (timespec_to_ns(now_ts) > timespec_to_ns(next_wakeup)) {
                            wc->metrics->overruns.fetch_add(1, std::memory_order_relaxed);
                            next_wakeup = now_ts;
                        } else {
                            while (!wc->stop_flag.load(std::memory_order_acquire) &&
                                   !g_stop_requested.load(std::memory_order_acquire)) {
                                int rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_wakeup, nullptr);
                                if (rc == 0) break;
                                if (rc != EINTR) break;
                            }
                        }
#else
                        std::this_thread::sleep_for(std::chrono::nanoseconds(period_ns));
#endif
                    }
                }
                // Invoke optional on_thread_stop() hooks on this worker thread before exiting
                for (auto it = started_nodes.rbegin(); it != started_nodes.rend(); ++it) {
                    LoadedNode* n = *it;
                    if (n->desc->on_thread_stop) {
                        PluginAllocGuard stop_guard(&n->alloc_tracker, /*in_tick=*/false);
                        n->desc->on_thread_stop(n->instance, &n->core_api);
                    }
                }
                wc->exited.store(true, std::memory_order_release);
                tl_rt_log_ring = nullptr;
                tl_worker_stop_fd = -1;
            });
        }

        // Coordinator loop: wait for stop condition (SIGINT, duration_ms, fatal error, or wave-0 completion)
        while (!g_stop_requested.load(std::memory_order_acquire) &&
               !fatal_error.load(std::memory_order_acquire)) {
            if (opts.duration_ms > 0) {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start_tp)
                                   .count();
                if (elapsed >= opts.duration_ms) break;
            }
            if (opts.max_ticks > 0) {
                bool wave0_done = true;
                for (const auto& wc : workers) {
                    if (wc->wave == 0 && !wc->exited.load(std::memory_order_acquire)) {
                        wave0_done = false;
                        break;
                    }
                }
                if (wave0_done) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        // Deterministic Ordered Safe Shutdown:
        // Stop & join threads wave-by-wave (producers -> bridges -> consumers/sinks)
        // so downstream threads drain final in-flight SPSC packets before stopping.
        for (int w = 0; w <= max_wave; ++w) {
            for (auto& wc : workers) {
                if (wc->wave == w) {
                    wake_worker(wc.get());
                }
            }
            for (auto& wc : workers) {
                if (wc->wave == w && wc->thr.joinable()) {
                    wc->thr.join();
                }
            }
            // Give next wave at least one post-upstream drain tick (unless fatal/SIGINT)
            if (w < max_wave && !fatal_error.load(std::memory_order_acquire) &&
                !g_stop_requested.load(std::memory_order_acquire)) {
                std::vector<std::pair<WorkerControl*, uint64_t>> next_targets;
                uint64_t max_wait_ms = 20;
                for (auto& wc : workers) {
                    if (wc->wave == w + 1) {
                        next_targets.push_back({wc.get(), wc->ticks_done.load(std::memory_order_acquire) + 1});
                        if (wc->spec.hz > 0.0) {
                            uint64_t pms = static_cast<uint64_t>(1000.0 / wc->spec.hz) + 10;
                            if (pms > max_wait_ms) max_wait_ms = std::min<uint64_t>(pms, 200);
                        }
                    }
                }
                auto drain_start = std::chrono::steady_clock::now();
                while (true) {
                    bool all_drained = true;
                    for (const auto& [nwc, target] : next_targets) {
                        if (!nwc->exited.load(std::memory_order_acquire) &&
                            nwc->ticks_done.load(std::memory_order_acquire) < target) {
                            all_drained = false;
                            break;
                        }
                    }
                    if (all_drained) break;
                    auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - drain_start)
                                      .count();
                    if (waited >= static_cast<int64_t>(max_wait_ms)) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }

        // Close per-worker stop eventfds
#if defined(__linux__)
        for (auto& wc : workers) {
            if (wc->stop_fd >= 0) {
                ::close(wc->stop_fd);
                wc->stop_fd = -1;
            }
        }
#endif

        // Flush all lock-free RT log rings completely before proceeding to node shutdown
        log_writer.stop_and_drain();

        if (!worker_errors.empty()) {
            for (const auto& e : worker_errors) errors.push_back(e);
            return false;
        }
    }

    if (!opts.blackbox_out_path.empty() && !blackbox_written) {
        std::string bberr;
        if (!write_blackbox_file(opts.blackbox_out_path,
                                 build_blackbox_bundle("completed", 0), bberr)) {
            errors.push_back(bberr);
            return false;
        }
        blackbox_written = true;
    }

    if (!opts.record_log_path.empty()) {
        // Build boot-level self-describing schema & stream table (zero POD runtime overhead)
        std::vector<LogSchemaEntry> schemas;
        std::map<std::string, uint32_t> hash_to_schema_idx;
        std::vector<LogStreamEntry> streams;
        for (const auto& id : impl_->node_order) {
            const auto& node = impl_->nodes[id];
            for (const auto& [pname, ep] : node->ports) {
                if (ep->dir != CCC_PORT_OUT) continue;
                std::string chex = hash_to_hex(ep->contract_sha256);
                uint32_t sidx = 0;
                auto it = hash_to_schema_idx.find(chex);
                if (it == hash_to_schema_idx.end()) {
                    sidx = static_cast<uint32_t>(schemas.size());
                    LogSchemaEntry se;
                    se.name = ep->contract_name;
                    se.version = ep->contract_version;
                    std::memcpy(se.sha256, ep->contract_sha256, 32);
                    const CccApprovedContract* ac = find_approved_contract(ep->contract_sha256);
                    if (ac && ac->canonical_schema) {
                        se.canonical_schema = ac->canonical_schema;
                    }
                    schemas.push_back(std::move(se));
                    hash_to_schema_idx[chex] = sidx;
                } else {
                    sidx = it->second;
                }
                streams.push_back({id, pname, sidx, static_cast<uint32_t>(ep->element_size)});
            }
        }
        if (!write_pod_log(opts.record_log_path, schemas, streams, impl_->shared.recorded_packets)) {
            errors.push_back("Failed to write recorded POD log: " + opts.record_log_path);
            return false;
        }
    }

    // 4. Clean shutdown (reverse topological order: consumers/actuators -> bridges -> passive services)
    for (auto it = impl_->node_order.rbegin(); it != impl_->node_order.rend(); ++it) {
        auto& node = impl_->nodes[*it];
        if (node->instance && node->desc->shutdown) {
            node->desc->shutdown(node->instance, &node->core_api);
            node->instance = nullptr;
        }
    }

    if (opts.print_metrics) {
        std::cout << "[METRICS] === Runtime Health Summary ===\n";
        for (const auto& [tname, tm] : impl_->thread_metrics) {
            std::cout << "[METRICS] thread=" << tname
                      << " ticks=" << tm->ticks.load(std::memory_order_relaxed)
                      << " overruns=" << tm->overruns.load(std::memory_order_relaxed) << "\n";
        }
        for (const auto& id : impl_->node_order) {
            const auto& node = impl_->nodes[id];
            const uint64_t t = node->metrics.ticks.load(std::memory_order_relaxed);
            if (t == 0) continue;
            const uint64_t min_ns = node->metrics.min_tick_ns.load(std::memory_order_relaxed);
            const uint64_t max_ns = node->metrics.max_tick_ns.load(std::memory_order_relaxed);
            const uint64_t p99_ns = node->metrics.compute_p99_ns();
            const uint64_t misses = node->metrics.deadline_misses.load(std::memory_order_relaxed);
            std::cout << "[METRICS] node=" << id
                      << " ticks=" << t
                      << " min_us=" << (min_ns / 1000)
                      << " p99_us=" << (p99_ns / 1000)
                      << " max_us=" << (max_ns / 1000)
                      << " deadline_misses=" << misses << "\n";
        }
        for (const auto& wr : impl_->wire_records) {
            const char* pol = (wr.queue->policy() == OverflowPolicy::OverwriteOldest)
                                  ? "overwrite_oldest"
                                  : "drop_newest";
            std::cout << "[METRICS] wire=" << wr.src_node << "." << wr.src_port
                      << "->" << wr.dst_node << "." << wr.dst_port
                      << " policy=" << pol
                      << " pushed=" << wr.queue->pushed_count()
                      << " dropped=" << wr.queue->dropped_count() << "\n";
        }
    }

    return true;
}

} // namespace ccc
