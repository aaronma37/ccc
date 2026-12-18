#include "ccc/plugin_cpp.hpp"
#include "robot_cmd.h"

#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace robot_cmd::v1;

// Event-driven / blocking I/O driver plugin designed for `hz = 0` threads.
// Blocks in poll() watching both its UDP socket and Layer 1's `ctx.stop_fd()`
// eventfd — zero busy-spinning, instant clean wakeup on shutdown, and pushes
// received frames directly into an auto-generated `robot_cmd_tx` async bridge.
struct UdpRxDriver {
    static constexpr const char* kName = "udp_rx_driver";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;
    static constexpr CccDeterminismTier kDeterminism = CCC_DET_NON_DETERMINISTIC;
    static constexpr uint32_t kCaps = CCC_CAP_NETWORK;

    static constexpr auto interfaces() {
        return ccc::interfaces(ccc::uses("cmd", ROBOT_CMD_V1_CONTRACT_REF));
    }

    IRobotCmdClient cmd;
    int sock_fd = -1;
    uint32_t rx_count = 0;

    bool init(ccc::Context& ctx, ccc::Config& cfg) {
        cmd = ctx.use<IRobotCmdClient>("cmd");
        if (!cmd.valid()) return false;

        int64_t port = cfg.i64("udp_port", 19876);
        sock_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (sock_fd < 0) {
            ctx.error("Failed to create UDP socket");
            return false;
        }
        int reuse = 1;
        (void)::setsockopt(sock_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        struct sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(static_cast<uint16_t>(port));
        if (::bind(sock_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
            ctx.error("Failed to bind UDP socket");
            ::close(sock_fd);
            sock_fd = -1;
            return false;
        }

        char buf[96];
        std::snprintf(buf, sizeof(buf), "listening on 127.0.0.1:%lld (hz=0 blocking poll)",
                      static_cast<long long>(port));
        ctx.info(buf);
        return true;
    }

    void tick(ccc::Context& ctx) {
        if (sock_fd < 0) return;

        struct pollfd fds[2]{};
        fds[0].fd = sock_fd;
        fds[0].events = POLLIN;
        fds[1].fd = ctx.stop_fd();
        fds[1].events = POLLIN;
        const nfds_t nfds = (fds[1].fd >= 0) ? 2 : 1;

        // Block indefinitely until either a UDP packet arrives OR stop_fd wakes us up!
        int rc = ::poll(fds, nfds, (nfds == 2) ? -1 : 10);
        if (rc <= 0) return;

        // Stop eventfd signaled -> return immediately so thread exits cleanly
        if (nfds == 2 && (fds[1].revents & POLLIN)) {
            return;
        }

        if (fds[0].revents & POLLIN) {
            VelocityCmd v{};
            ssize_t n = ::recvfrom(sock_fd, &v, sizeof(v), 0, nullptr, nullptr);
            if (n == static_cast<ssize_t>(sizeof(v))) {
                ++rx_count;
                (void)cmd.set_velocity(v);
            }
        }
    }

    void shutdown(ccc::Context& ctx) {
        if (sock_fd >= 0) {
            ::close(sock_fd);
            sock_fd = -1;
        }
        char buf[96];
        std::snprintf(buf, sizeof(buf), "clean shutdown after rx_count=%u", rx_count);
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(UdpRxDriver)
