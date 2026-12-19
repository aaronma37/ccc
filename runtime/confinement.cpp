#include "confinement.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#if defined(__linux__)
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <malloc.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(CCC_HAVE_OPENSSL)
#include <openssl/evp.h>
#include <openssl/pem.h>
#endif

// ============================================================================
// Runtime Allocation Interposition (MEM_INIT_ONLY trap + max_host_mb accounting)
// ============================================================================
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CCC_UNDER_SANITIZER 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define CCC_UNDER_SANITIZER 1
#endif

#if defined(__linux__) && defined(__GLIBC__) && !defined(CCC_UNDER_SANITIZER)
extern "C" {
void* __libc_malloc(size_t size);
void* __libc_calloc(size_t nmemb, size_t size);
void* __libc_realloc(void* ptr, size_t size);
void  __libc_free(void* ptr);
}

namespace {

thread_local ccc::PluginAllocTracker* tl_tracker = nullptr;
thread_local bool tl_in_tick = false;
thread_local bool tl_in_hook = false;

void write_stderr_raw(const char* msg) {
    if (!msg) return;
    size_t len = std::strlen(msg);
    ssize_t unused = ::write(STDERR_FILENO, msg, len);
    (void)unused;
}

bool check_and_charge_alloc(ccc::PluginAllocTracker* tr, size_t req_bytes) {
    if (tr->tier == CCC_MEM_INIT_ONLY && tl_in_tick) {
        if (!tr->init_only_tripped.exchange(true, std::memory_order_relaxed)) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "[MEM TRAP] Node '%s' (MEM_INIT_ONLY) attempted heap allocation (%zu B) during tick()!\n",
                          tr->node_id, req_bytes);
            write_stderr_raw(buf);
        }
        return false;
    }

    if (tr->hard_limit_bytes > 0) {
        size_t cur = tr->live_bytes.load(std::memory_order_relaxed);
        if (cur + req_bytes > tr->hard_limit_bytes) {
            if (!tr->hard_tripped.exchange(true, std::memory_order_relaxed)) {
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                              "[MEM HARD LIMIT] Node '%s' exceeded max_host_mb (%zu + %zu > %zu bytes)!\n",
                              tr->node_id, cur, req_bytes, tr->hard_limit_bytes);
                write_stderr_raw(buf);
            }
            return false;
        }
        if (tr->soft_limit_bytes > 0 && cur + req_bytes >= tr->soft_limit_bytes) {
            if (!tr->soft_warned.exchange(true, std::memory_order_relaxed)) {
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                              "[MEM SOFT WARN] Node '%s' reached 80%% of max_host_mb (%zu / %zu bytes)\n",
                              tr->node_id, cur + req_bytes, tr->hard_limit_bytes);
                write_stderr_raw(buf);
            }
        }
    }
    return true;
}

} // namespace

extern "C" {

void* malloc(size_t size) {
    if (tl_tracker == nullptr || tl_in_hook) {
        return __libc_malloc(size);
    }
    tl_in_hook = true;
    void* ptr = nullptr;
    if (check_and_charge_alloc(tl_tracker, size)) {
        ptr = __libc_malloc(size);
        if (ptr) {
            size_t actual = malloc_usable_size(ptr);
            tl_tracker->live_bytes.fetch_add(actual, std::memory_order_relaxed);
        }
    }
    tl_in_hook = false;
    return ptr;
}

void* calloc(size_t nmemb, size_t size) {
    if (tl_tracker == nullptr || tl_in_hook) {
        return __libc_calloc(nmemb, size);
    }
    tl_in_hook = true;
    void* ptr = nullptr;
    size_t total = nmemb * size;
    if (check_and_charge_alloc(tl_tracker, total)) {
        ptr = __libc_calloc(nmemb, size);
        if (ptr) {
            size_t actual = malloc_usable_size(ptr);
            tl_tracker->live_bytes.fetch_add(actual, std::memory_order_relaxed);
        }
    }
    tl_in_hook = false;
    return ptr;
}

void* realloc(void* old_ptr, size_t size) {
    if (tl_tracker == nullptr || tl_in_hook) {
        return __libc_realloc(old_ptr, size);
    }
    tl_in_hook = true;
    size_t old_sz = old_ptr ? malloc_usable_size(old_ptr) : 0;
    size_t delta = (size > old_sz) ? (size - old_sz) : 0;
    void* ptr = nullptr;
    if (check_and_charge_alloc(tl_tracker, delta)) {
        ptr = __libc_realloc(old_ptr, size);
        if (ptr) {
            size_t new_sz = malloc_usable_size(ptr);
            if (new_sz >= old_sz) {
                tl_tracker->live_bytes.fetch_add(new_sz - old_sz, std::memory_order_relaxed);
            } else {
                size_t diff = old_sz - new_sz;
                size_t cur = tl_tracker->live_bytes.load(std::memory_order_relaxed);
                tl_tracker->live_bytes.store(cur > diff ? cur - diff : 0, std::memory_order_relaxed);
            }
        }
    }
    tl_in_hook = false;
    return ptr;
}

void free(void* ptr) {
    if (!ptr) return;
    if (tl_tracker == nullptr || tl_in_hook) {
        __libc_free(ptr);
        return;
    }
    tl_in_hook = true;
    size_t sz = malloc_usable_size(ptr);
    size_t cur = tl_tracker->live_bytes.load(std::memory_order_relaxed);
    tl_tracker->live_bytes.store(cur > sz ? cur - sz : 0, std::memory_order_relaxed);
    __libc_free(ptr);
    tl_in_hook = false;
}

} // extern "C"

namespace ccc {

PluginAllocGuard::PluginAllocGuard(PluginAllocTracker* tracker, bool in_tick)
    : prev_tracker_(tl_tracker), prev_in_tick_(tl_in_tick) {
    tl_tracker = tracker;
    tl_in_tick = in_tick;
}

PluginAllocGuard::~PluginAllocGuard() {
    tl_tracker = prev_tracker_;
    tl_in_tick = prev_in_tick_;
}

HostAllocPauseGuard::HostAllocPauseGuard()
    : prev_tracker_(tl_tracker), prev_in_tick_(tl_in_tick) {
    tl_tracker = nullptr;
    tl_in_tick = false;
}

HostAllocPauseGuard::~HostAllocPauseGuard() {
    tl_tracker = prev_tracker_;
    tl_in_tick = prev_in_tick_;
}

PluginAllocTracker* swap_thread_alloc_tracker(PluginAllocTracker* next_tracker) {
    PluginAllocTracker* prev = tl_tracker;
    tl_tracker = next_tracker;
    return prev;
}

} // namespace ccc

#else
namespace ccc {
PluginAllocGuard::PluginAllocGuard(PluginAllocTracker*, bool) {}
PluginAllocGuard::~PluginAllocGuard() {}
HostAllocPauseGuard::HostAllocPauseGuard() {}
HostAllocPauseGuard::~HostAllocPauseGuard() {}
PluginAllocTracker* swap_thread_alloc_tracker(PluginAllocTracker*) { return nullptr; }
} // namespace ccc
#endif

// ============================================================================
// Optional Per-Thread seccomp-bpf Filter
// ============================================================================
namespace ccc {

bool install_thread_seccomp_bpf(uint32_t granted_caps,
                                const std::string& thread_name,
                                std::string& err) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        err = "prctl(PR_SET_NO_NEW_PRIVS) failed on thread '" + thread_name +
              "': " + std::strerror(errno);
        return false;
    }

    std::vector<uint32_t> denied_syscalls;
    // Always deny process execution / fork on plugin worker threads
#ifdef __NR_execve
    denied_syscalls.push_back(__NR_execve);
#endif
#ifdef __NR_execveat
    denied_syscalls.push_back(__NR_execveat);
#endif
#ifdef __NR_fork
    denied_syscalls.push_back(__NR_fork);
#endif
#ifdef __NR_vfork
    denied_syscalls.push_back(__NR_vfork);
#endif

    if ((granted_caps & CCC_CAP_NETWORK) == 0) {
#ifdef __NR_socket
        denied_syscalls.push_back(__NR_socket);
#endif
#ifdef __NR_connect
        denied_syscalls.push_back(__NR_connect);
#endif
#ifdef __NR_bind
        denied_syscalls.push_back(__NR_bind);
#endif
#ifdef __NR_listen
        denied_syscalls.push_back(__NR_listen);
#endif
#ifdef __NR_accept
        denied_syscalls.push_back(__NR_accept);
#endif
#ifdef __NR_accept4
        denied_syscalls.push_back(__NR_accept4);
#endif
#ifdef __NR_sendto
        denied_syscalls.push_back(__NR_sendto);
#endif
#ifdef __NR_recvfrom
        denied_syscalls.push_back(__NR_recvfrom);
#endif
    }

    if ((granted_caps & CCC_CAP_DEVICE_IO) == 0) {
#ifdef __NR_ioctl
        denied_syscalls.push_back(__NR_ioctl);
#endif
    }

    if ((granted_caps & CCC_CAP_FILESYSTEM) == 0) {
#ifdef __NR_openat
        denied_syscalls.push_back(__NR_openat);
#endif
#ifdef __NR_open
        denied_syscalls.push_back(__NR_open);
#endif
#ifdef __NR_creat
        denied_syscalls.push_back(__NR_creat);
#endif
#ifdef __NR_unlink
        denied_syscalls.push_back(__NR_unlink);
#endif
#ifdef __NR_unlinkat
        denied_syscalls.push_back(__NR_unlinkat);
#endif
#ifdef __NR_rename
        denied_syscalls.push_back(__NR_rename);
#endif
#ifdef __NR_mkdir
        denied_syscalls.push_back(__NR_mkdir);
#endif
    }

#if defined(__x86_64__)
    const uint32_t expected_arch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    const uint32_t expected_arch = AUDIT_ARCH_AARCH64;
#endif

    std::vector<sock_filter> filter;
    // Validate architecture
    filter.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)));
    filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, expected_arch, 1, 0));
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)));

    // Load syscall number
    filter.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)));

    for (uint32_t nr : denied_syscalls) {
        filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1));
        filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)));
    }

    // Default: allow
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    sock_fprog prog{};
    prog.len = static_cast<unsigned short>(filter.size());
    prog.filter = filter.data();

    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
        err = "prctl(PR_SET_SECCOMP) failed on thread '" + thread_name +
              "': " + std::strerror(errno);
        return false;
    }
    return true;
#else
    (void)granted_caps;
    (void)thread_name;
    err = "seccomp-bpf is only supported on Linux x86_64/aarch64.";
    return false;
#endif
}

// ============================================================================
// Optional Ed25519 CI Signing & Pre-dlopen Verification
// ============================================================================
namespace {

bool read_all_bytes(const std::string& path, std::vector<uint8_t>& out, std::string& err) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        err = "Cannot open file: " + path;
        return false;
    }
    auto sz = static_cast<size_t>(ifs.tellg());
    ifs.seekg(0, std::ios::beg);
    out.resize(sz);
    if (sz > 0 && !ifs.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz))) {
        err = "Failed to read file: " + path;
        return false;
    }
    return true;
}

} // namespace

bool sign_plugin_ed25519(const std::string& privkey_pem_path,
                         const std::string& so_path,
                         std::string& err) {
#if defined(CCC_HAVE_OPENSSL)
    FILE* fp = std::fopen(privkey_pem_path.c_str(), "r");
    if (!fp) {
        err = "Cannot open Ed25519 private key: " + privkey_pem_path;
        return false;
    }
    EVP_PKEY* pkey = PEM_read_PrivateKey(fp, nullptr, nullptr, nullptr);
    std::fclose(fp);
    if (!pkey) {
        err = "Failed to parse Ed25519 private key PEM: " + privkey_pem_path;
        return false;
    }

    std::vector<uint8_t> data;
    if (!read_all_bytes(so_path, data, err)) {
        EVP_PKEY_free(pkey);
        return false;
    }

    EVP_MD_CTX* mdctx = EVP_MD_CTX_new();
    size_t sig_len = 64;
    std::vector<uint8_t> sig(sig_len, 0);
    bool ok = mdctx &&
              EVP_DigestSignInit(mdctx, nullptr, nullptr, nullptr, pkey) == 1 &&
              EVP_DigestSign(mdctx, sig.data(), &sig_len, data.data(), data.size()) == 1;
    EVP_MD_CTX_free(mdctx);
    EVP_PKEY_free(pkey);

    if (!ok) {
        err = "Ed25519 signing failed for: " + so_path;
        return false;
    }
    sig.resize(sig_len);

    std::string sig_path = so_path + ".sig";
    std::ofstream ofs(sig_path, std::ios::binary);
    if (!ofs) {
        err = "Cannot write signature file: " + sig_path;
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(sig.data()), static_cast<std::streamsize>(sig.size()));
    return ofs.good();
#else
    (void)privkey_pem_path;
    (void)so_path;
    err = "ccc_host was built without OpenSSL (Ed25519 signing unavailable).";
    return false;
#endif
}

bool verify_plugin_ed25519(const std::string& pubkey_pem_path,
                           const std::string& so_path,
                           std::string& err) {
#if defined(CCC_HAVE_OPENSSL)
    std::string sig_path = so_path + ".sig";
    std::vector<uint8_t> sig;
    if (!read_all_bytes(sig_path, sig, err)) {
        err = "Missing Ed25519 signature file '" + sig_path + "' (required by --verify-sig-key)";
        return false;
    }
    std::vector<uint8_t> data;
    if (!read_all_bytes(so_path, data, err)) {
        return false;
    }

    FILE* fp = std::fopen(pubkey_pem_path.c_str(), "r");
    if (!fp) {
        err = "Cannot open Ed25519 public key: " + pubkey_pem_path;
        return false;
    }
    EVP_PKEY* pkey = PEM_read_PUBKEY(fp, nullptr, nullptr, nullptr);
    std::fclose(fp);
    if (!pkey) {
        err = "Failed to parse Ed25519 public key PEM: " + pubkey_pem_path;
        return false;
    }

    EVP_MD_CTX* mdctx = EVP_MD_CTX_new();
    int rc = 0;
    if (mdctx && EVP_DigestVerifyInit(mdctx, nullptr, nullptr, nullptr, pkey) == 1) {
        rc = EVP_DigestVerify(mdctx, sig.data(), sig.size(), data.data(), data.size());
    }
    EVP_MD_CTX_free(mdctx);
    EVP_PKEY_free(pkey);

    if (rc != 1) {
        err = "Ed25519 signature verification FAILED for '" + so_path + "'";
        return false;
    }
    return true;
#else
    (void)pubkey_pem_path;
    (void)so_path;
    err = "ccc_host was built without OpenSSL (Ed25519 verification unavailable).";
    return false;
#endif
}

} // namespace ccc
