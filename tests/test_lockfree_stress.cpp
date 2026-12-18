#include "spsc_queue.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <thread>

struct TestFrame {
    uint64_t seq;
    uint64_t checksum;
    uint64_t payload[4];
};

static uint64_t make_checksum(uint64_t seq) {
    return seq * 0x9E3779B97F4A7C15ull ^ 0xA5A5A5A5A5A5A5A5ull;
}

static void verify_frame(const TestFrame& f) {
    assert(f.checksum == make_checksum(f.seq));
    for (int i = 0; i < 4; ++i) {
        assert(f.payload[i] == (f.seq ^ static_cast<uint64_t>(i * 17 + 3)));
    }
}

static void stress_drop_newest() {
    constexpr uint64_t kTotal = 200000;
    ccc::SpscRingQueue q(16, sizeof(TestFrame), ccc::OverflowPolicy::DropNewest);
    std::atomic<bool> prod_done{false};
    uint64_t received = 0;
    uint64_t last_seq = 0;

    std::thread consumer([&]() {
        TestFrame f{};
        size_t len = 0;
        while (true) {
            if (q.try_pop(&f, sizeof(f), &len)) {
                assert(len == sizeof(TestFrame));
                verify_frame(f);
                assert(f.seq > last_seq); // Strict FIFO monotonicity
                last_seq = f.seq;
                ++received;
            } else if (prod_done.load(std::memory_order_acquire)) {
                while (q.try_pop(&f, sizeof(f), &len)) {
                    assert(len == sizeof(TestFrame));
                    verify_frame(f);
                    assert(f.seq > last_seq);
                    last_seq = f.seq;
                    ++received;
                }
                break;
            }
        }
    });

    std::thread producer([&]() {
        for (uint64_t s = 1; s <= kTotal; ++s) {
            TestFrame f{};
            f.seq = s;
            f.checksum = make_checksum(s);
            for (int i = 0; i < 4; ++i) f.payload[i] = s ^ static_cast<uint64_t>(i * 17 + 3);
            (void)q.push(&f, sizeof(f));
        }
        prod_done.store(true, std::memory_order_release);
    });

    producer.join();
    consumer.join();

    assert(q.pushed_count() == received);
    assert(q.pushed_count() + q.dropped_count() == kTotal);
    std::cout << "[STRESS] DropNewest OK (pushed=" << q.pushed_count()
              << ", dropped=" << q.dropped_count() << ", received=" << received << ")\n";
}

static void stress_overwrite_oldest() {
    constexpr uint64_t kTotal = 200000;
    // Tiny depth=4 to force heavy concurrent wrap-around & overwrite contention under TSan
    ccc::SpscRingQueue q(4, sizeof(TestFrame), ccc::OverflowPolicy::OverwriteOldest);
    std::atomic<bool> prod_done{false};
    uint64_t received = 0;

    std::thread consumer([&]() {
        TestFrame f{};
        size_t len = 0;
        while (true) {
            if (q.try_pop(&f, sizeof(f), &len)) {
                assert(len == sizeof(TestFrame));
                verify_frame(f); // Must never observe torn read or data race!
                ++received;
            } else if (prod_done.load(std::memory_order_acquire)) {
                while (q.try_pop(&f, sizeof(f), &len)) {
                    assert(len == sizeof(TestFrame));
                    verify_frame(f);
                    ++received;
                }
                break;
            }
        }
    });

    std::thread producer([&]() {
        for (uint64_t s = 1; s <= kTotal; ++s) {
            TestFrame f{};
            f.seq = s;
            f.checksum = make_checksum(s);
            for (int i = 0; i < 4; ++i) f.payload[i] = s ^ static_cast<uint64_t>(i * 17 + 3);
            bool ok = q.push(&f, sizeof(f));
            assert(ok);
        }
        prod_done.store(true, std::memory_order_release);
    });

    producer.join();
    consumer.join();

    assert(q.pushed_count() == kTotal);
    assert(received > 0);
    assert(received + q.dropped_count() == kTotal);
    std::cout << "[STRESS] OverwriteOldest OK (pushed=" << q.pushed_count()
              << ", overwritten=" << q.dropped_count() << ", received=" << received << ")\n";
}

int main() {
    stress_drop_newest();
    stress_overwrite_oldest();
    return 0;
}
