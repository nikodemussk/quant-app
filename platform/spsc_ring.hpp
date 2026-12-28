// Platform: single-producer single-consumer ring. The hot thread's only cost per
// event is one store and one release; side cores drain it for journalling and telemetry.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <new>
#include <type_traits>

namespace qa {

// 128 bytes apart defeats the adjacent-line prefetcher pulling both indices together.
inline constexpr std::size_t kNoFalseSharing = 128;

template <class T, std::size_t Capacity>
class SpscRing {
    static_assert(std::is_trivially_copyable_v<T>, "ring elements must be trivially copyable");
    static_assert(std::has_single_bit(Capacity), "capacity must be a power of two");

public:
    [[nodiscard]] bool try_push(const T& v) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head - cached_tail_ == Capacity) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head - cached_tail_ == Capacity) return false;
        }
        buf_[head & (Capacity - 1)] = v;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (cached_head_ == tail) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (cached_head_ == tail) return false;
        }
        out = buf_[tail & (Capacity - 1)];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t size_approx() const noexcept {
        return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
    }

private:
    alignas(kNoFalseSharing) std::atomic<std::size_t> head_{0};
    alignas(kNoFalseSharing) std::size_t cached_tail_{0};  // producer-local
    alignas(kNoFalseSharing) std::atomic<std::size_t> tail_{0};
    alignas(kNoFalseSharing) std::size_t cached_head_{0};  // consumer-local
    alignas(kNoFalseSharing) T buf_[Capacity];
};

}  // namespace qa
