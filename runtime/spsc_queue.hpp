#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace ccc {

enum class OverflowPolicy {
    DropNewest,
    OverwriteOldest,
};

// Lock-free, zero-allocation (on hot path) Single-Producer Single-Consumer ring buffer.
// Pre-allocates contiguous power-of-two slots at wire setup time so push()/try_pop()
// perform zero heap allocations and zero mutex locks (mlockall-ready).
// Supports both DropNewest (classic SPSC) and OverwriteOldest (wait-free slot-exchange
// ring with N+2 pre-allocated slots so producer and consumer never touch the same slot).
class SpscRingQueue {
public:
    SpscRingQueue(size_t requested_depth,
                  size_t elem_size,
                  OverflowPolicy policy = OverflowPolicy::DropNewest)
        : element_size_(elem_size), policy_(policy) {
        size_t cap = 1;
        size_t target = std::max<size_t>(requested_depth, 2);
        while (cap < target) cap <<= 1;
        capacity_ = cap;
        mask_ = cap - 1;
        // Align slot stride to 8 bytes for clean POD copies
        slot_stride_ = (std::max<size_t>(elem_size, 1) + 7u) & ~size_t{7u};

        if (policy_ == OverflowPolicy::OverwriteOldest) {
            // Allocate capacity_ + 2 slots: [0..capacity_-1] initially in ring_,
            // capacity_ held privately by producer, capacity_+1 held privately by consumer.
            storage_.resize((capacity_ + 2) * slot_stride_, 0);
            ring_slots_ = std::make_unique<std::atomic<uint64_t>[]>(capacity_);
            for (size_t i = 0; i < capacity_; ++i) {
                ring_slots_[i].store(pack_slot(false, static_cast<uint32_t>(i)),
                                     std::memory_order_relaxed);
            }
            producer_slot_ = static_cast<uint32_t>(capacity_);
            consumer_slot_ = static_cast<uint32_t>(capacity_ + 1);
        } else {
            storage_.resize(capacity_ * slot_stride_, 0);
        }
    }

    // Producer-only hot path: lock-free, zero-alloc.
    bool push(const void* data, size_t bytes) {
        if (element_size_ > 0 && bytes != element_size_) return false;
        if (policy_ == OverflowPolicy::OverwriteOldest) {
            uint8_t* dst = storage_.data() + static_cast<size_t>(producer_slot_) * slot_stride_;
            std::memcpy(dst, data, bytes);

            const uint64_t tail = tail_.load(std::memory_order_relaxed);
            uint64_t head = head_.load(std::memory_order_acquire);
            if ((tail - head) >= capacity_) {
                // Advance head by 1 to discard the oldest unread logical slot.
                head_.compare_exchange_strong(head, head + 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_acquire);
            }
            const uint64_t prev = ring_slots_[static_cast<size_t>(tail & mask_)].exchange(
                pack_slot(true, producer_slot_), std::memory_order_acq_rel);
            producer_slot_ = unpack_slot_idx(prev);
            if (unpack_slot_valid(prev)) {
                dropped_.fetch_add(1, std::memory_order_relaxed);
            }
            tail_.store(tail + 1, std::memory_order_release);
            pushed_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        const uint64_t head = head_.load(std::memory_order_acquire);
        if ((tail - head) >= capacity_) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        uint8_t* slot = storage_.data() + static_cast<size_t>(tail & mask_) * slot_stride_;
        std::memcpy(slot, data, bytes);
        tail_.store(tail + 1, std::memory_order_release);
        pushed_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // Consumer-only hot path: lock-free, zero-alloc.
    bool try_pop(void* out_buf, size_t buf_bytes, size_t* out_len) {
        if (element_size_ > buf_bytes) return false;
        if (policy_ == OverflowPolicy::OverwriteOldest) {
            while (true) {
                uint64_t head = head_.load(std::memory_order_acquire);
                const uint64_t tail = tail_.load(std::memory_order_acquire);
                if (head == tail) return false;
                if (!head_.compare_exchange_weak(head, head + 1,
                                                 std::memory_order_acq_rel,
                                                 std::memory_order_acquire)) {
                    continue;
                }
                const uint64_t got = ring_slots_[static_cast<size_t>(head & mask_)].exchange(
                    pack_slot(false, consumer_slot_), std::memory_order_acq_rel);
                consumer_slot_ = unpack_slot_idx(got);
                if (!unpack_slot_valid(got)) {
                    // Slot was already drained or skipped; advance to next head.
                    continue;
                }
                const uint8_t* src = storage_.data() + static_cast<size_t>(consumer_slot_) * slot_stride_;
                std::memcpy(out_buf, src, element_size_);
                if (out_len) *out_len = element_size_;
                return true;
            }
        }

        const uint64_t head = head_.load(std::memory_order_relaxed);
        const uint64_t tail = tail_.load(std::memory_order_acquire);
        if (head == tail) return false;
        const uint8_t* slot = storage_.data() + static_cast<size_t>(head & mask_) * slot_stride_;
        std::memcpy(out_buf, slot, element_size_);
        if (out_len) *out_len = element_size_;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Called only when quiescent (e.g. snapshot restore in replay mode).
    void clear() {
        const uint64_t t = tail_.load(std::memory_order_acquire);
        head_.store(t, std::memory_order_release);
        if (policy_ == OverflowPolicy::OverwriteOldest && ring_slots_) {
            for (size_t i = 0; i < capacity_; ++i) {
                uint64_t cur = ring_slots_[i].load(std::memory_order_relaxed);
                ring_slots_[i].store(pack_slot(false, unpack_slot_idx(cur)),
                                     std::memory_order_relaxed);
            }
        }
    }

    uint64_t pushed_count() const {
        return pushed_.load(std::memory_order_relaxed);
    }

    uint64_t dropped_count() const {
        return dropped_.load(std::memory_order_relaxed);
    }

    OverflowPolicy policy() const { return policy_; }
    size_t capacity() const { return capacity_; }

private:
    static uint64_t pack_slot(bool valid, uint32_t idx) {
        return (valid ? (uint64_t{1} << 32) : uint64_t{0}) | static_cast<uint64_t>(idx);
    }
    static bool unpack_slot_valid(uint64_t v) { return (v >> 32) != 0; }
    static uint32_t unpack_slot_idx(uint64_t v) { return static_cast<uint32_t>(v & 0xFFFFFFFFu); }

    size_t element_size_ = 0;
    size_t slot_stride_ = 8;
    size_t capacity_ = 64;
    size_t mask_ = 63;
    OverflowPolicy policy_ = OverflowPolicy::DropNewest;
    std::vector<uint8_t> storage_;
    std::unique_ptr<std::atomic<uint64_t>[]> ring_slots_;
    uint32_t producer_slot_ = 0;
    uint32_t consumer_slot_ = 0;

    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};
    alignas(64) std::atomic<uint64_t> pushed_{0};
    alignas(64) std::atomic<uint64_t> dropped_{0};
};

} // namespace ccc
