// Platform seam: clocks. The hot path reads time only through the Clock port.
#pragma once

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include "domain/shared_kernel/types.hpp"

namespace qa {

// Replay clock: time is whatever the event stream says it is. Deterministic.
struct SimClock {
    Timestamp t{};
    [[nodiscard]] Timestamp now() const noexcept { return t; }
};

[[nodiscard]] inline std::uint64_t rdtscp() noexcept {
    unsigned aux = 0;
    return __rdtscp(&aux);
}

// Live clock: TSC ticks converted to nanoseconds, calibrated once against the OS clock.
// Requires an invariant TSC (checked by the caller at startup on real hardware).
class TscClock {
public:
    TscClock() { calibrate(); }

    [[nodiscard]] Timestamp now() const noexcept {
        const auto ticks = static_cast<double>(rdtscp() - tsc0_);
        return Timestamp{epoch_ns0_ + static_cast<std::int64_t>(ticks * ns_per_tick_)};
    }
    [[nodiscard]] double ns_per_tick() const noexcept { return ns_per_tick_; }
    [[nodiscard]] double ghz() const noexcept { return 1.0 / ns_per_tick_; }

private:
    void calibrate() {
        using namespace std::chrono;
        const auto w0 = steady_clock::now();
        const auto t0 = rdtscp();
        std::this_thread::sleep_for(milliseconds(200));
        const auto w1 = steady_clock::now();
        const auto t1 = rdtscp();
        ns_per_tick_ = static_cast<double>(duration_cast<nanoseconds>(w1 - w0).count()) / static_cast<double>(t1 - t0);
        tsc0_ = rdtscp();
        epoch_ns0_ = duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
    }

    double ns_per_tick_{1.0};
    std::uint64_t tsc0_{0};
    std::int64_t epoch_ns0_{0};
};

}  // namespace qa
