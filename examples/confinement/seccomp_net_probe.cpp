#include "ccc/plugin_cpp.hpp"

#include <cerrno>
#include <cstdio>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

// Attempts a raw socket() syscall without CCC_CAP_NETWORK to verify per-thread seccomp-bpf confinement.
struct SeccompNetProbe {
    static constexpr const char* kName = "seccomp_net_probe";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    void tick(ccc::Context& ctx) {
        errno = 0;
        long fd = syscall(SYS_socket, AF_INET, SOCK_STREAM, 0);
        char buf[128];
        if (fd < 0 && errno == EPERM) {
            std::snprintf(buf, sizeof(buf), "seccomp blocked raw socket syscall with EPERM");
            ctx.info(buf);
        } else {
            if (fd >= 0) close(static_cast<int>(fd));
            std::snprintf(buf, sizeof(buf), "raw socket syscall succeeded (fd=%ld errno=%d)", fd, errno);
            ctx.warn(buf);
        }
    }
};

CCC_REGISTER_PLUGIN(SeccompNetProbe)
