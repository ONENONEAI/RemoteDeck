#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace remotedeck {

// Lock-free Single-Producer Single-Consumer ring buffer for zero-allocation
// hot-path handoff (decoded GPU frames, encoded NALU packets, 1000Hz raw mouse events).
template <typename T, std::size_t CapacityPow2>
class SpscRingBuffer {
    static_assert(CapacityPow2 >= 2 && (CapacityPow2 & (CapacityPow2 - 1)) == 0,
                  "CapacityPow2 must be a power of two >= 2");

public:
    bool TryPush(const T& item) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & kMask;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false; // full
        }
        slots_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool TryPush(T&& item) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & kMask;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        slots_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool TryPop(T& out) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false; // empty
        }
        out = std::move(slots_[tail]);
        tail_.store((tail + 1) & kMask, std::memory_order_release);
        return true;
    }

    // Drop stale queued frames and always keep the newest item (ideal for ultra-low-latency video)
    bool PopLatest(T& out) {
        bool got = false;
        while (TryPop(out)) {
            got = true;
        }
        return got;
    }

    std::size_t ApproxSize() const {
        const std::size_t h = head_.load(std::memory_order_acquire);
        const std::size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & kMask;
    }

private:
    static constexpr std::size_t kMask = CapacityPow2 - 1;
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::atomic<std::size_t> tail_{0};
    std::array<T, CapacityPow2> slots_{};
};

} // namespace remotedeck
