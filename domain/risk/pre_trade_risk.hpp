// Risk context: inline pre-trade checks, a message throttle and the kill switch.
// Every check is a couple of compares on data already in cache.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>

#include "domain/orders/order.hpp"

namespace qa {

struct RiskLimits {
    Qty max_order_qty{Qty{500}};
    std::int64_t max_order_notional{500'000LL * 10'000LL};  // USD 500k in Price units x shares
    Qty max_position{Qty{2000}};
    std::int64_t collar_ticks{50};       // max distance from fair value
    int max_msgs_per_second{200};        // venue session throttle
    Qty lot{Qty{100}};
};

enum class RiskVerdict : std::uint8_t {
    Ok, KillSwitch, BadTick, BadLot, Collar, OrderSize, Notional, Position, Throttle, SelfTrade
};

// What our own open orders can still do, messages in flight included (formal/tla/OrderFlow.tla, CountInFlight).
// Shares this order may still fill. A replace on its way asks for its full size again, whatever the old order fills first.
[[nodiscard]] constexpr std::int64_t may_still_fill(const Order& o) noexcept {
    if (o.free()) return 0;
    return o.leaves.v + (o.state == OrderState::PendingReplace ? o.pending_qty.v : 0);
}

// Would an order at `px` trade with `other`, at the price it has or the one it is moving to? The old price matters only at
// a venue that can refuse a replace and leave the order resting.
[[nodiscard]] constexpr bool may_meet(Side side, Price px, const Order& other) noexcept {
    if (other.free() || other.side == side) return false;
    const auto crosses = [&](Price at) { return side == Side::Buy ? px >= at : px <= at; };
    return crosses(other.price) || (other.state == OrderState::PendingReplace && crosses(other.pending_price));
}

class KillSwitch {
public:
    void trip() noexcept { ++trips_; tripped_.store(true, std::memory_order_release); }
    void rearm() noexcept { tripped_.store(false, std::memory_order_release); }
    [[nodiscard]] bool tripped() const noexcept { return tripped_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint32_t trips() const noexcept { return trips_; }  // also those while it was tripped already

private:
    std::atomic<bool> tripped_{false};
    std::uint32_t trips_{0};  // trading thread only
};

// Token bucket refilled from the event clock, so it is deterministic in replay.
class Throttle {
public:
    explicit Throttle(int per_second) : capacity_(per_second), tokens_(per_second) {}
    [[nodiscard]] bool try_take(Timestamp now) noexcept {
        if (last_.ns == 0) last_ = now;
        const std::int64_t elapsed = now.ns - last_.ns;
        if (elapsed > 0) {
            const std::int64_t refill = elapsed * capacity_ / kNsPerSec;
            if (refill > 0) {
                tokens_ = static_cast<int>(std::min<std::int64_t>(capacity_, tokens_ + refill));
                last_ = now;
            }
        }
        if (tokens_ <= 0) return false;
        --tokens_;
        return true;
    }

private:
    int capacity_;
    int tokens_;
    Timestamp last_{};
};

class PreTradeRisk {
public:
    explicit PreTradeRisk(RiskLimits limits, Price tick) : limits_(limits), tick_(tick), throttle_(limits.max_msgs_per_second) {}

    // New limits from the control plane, between messages. The kill switch and the throttle's state are kept.
    void set_limits(const RiskLimits& l) noexcept { limits_ = l; }

    // Checks run in the order of the design doc; the first failure wins.
    // `position_limit` replaces the ordinary limit for a separately limited book (the index hedge).
    [[nodiscard]] RiskVerdict check(const NewOrder& o, double fair, Qty position, const Order& opposite_resting,
                                    Timestamp now, Qty position_limit = {}) noexcept {
        if (kill_.tripped()) [[unlikely]] return RiskVerdict::KillSwitch;
        if (o.price.v % tick_.v != 0) [[unlikely]] return RiskVerdict::BadTick;
        if (o.qty.v <= 0 || o.qty.v % limits_.lot.v != 0) [[unlikely]] return RiskVerdict::BadLot;
        if (std::llabs(o.price.v - static_cast<std::int64_t>(fair)) > limits_.collar_ticks * tick_.v) [[unlikely]]
            return RiskVerdict::Collar;
        if (o.qty > limits_.max_order_qty) [[unlikely]] return RiskVerdict::OrderSize;
        if (o.price.v * o.qty.v > limits_.max_order_notional) [[unlikely]] return RiskVerdict::Notional;
        const std::int64_t worst = position.v + sign(o.side) * o.qty.v;
        if (std::llabs(worst) > (position_limit.v > 0 ? position_limit.v : limits_.max_position.v) && !works_down(position.v, worst)) [[unlikely]]
            return RiskVerdict::Position;
        if (opposite_resting.working() &&
            ((o.side == Side::Buy && o.price >= opposite_resting.price) ||
             (o.side == Side::Sell && o.price <= opposite_resting.price))) [[unlikely]]
            return RiskVerdict::SelfTrade;
        if (!throttle_.try_take(now)) [[unlikely]] return RiskVerdict::Throttle;
        return RiskVerdict::Ok;
    }

    // Nearer to zero on the same side. A position beyond the limit (lowered, or recovered after a crash) may be made
    // smaller step by step; refusing that would hold on to the very risk the limit is about.
    [[nodiscard]] static constexpr bool works_down(std::int64_t before, std::int64_t after) noexcept {
        return before > 0 ? after > 0 && after < before : after < 0 && after > before;
    }

    // Cancels always pass except the throttle is still charged, so a panic can't be throttled out.
    void charge_cancel(Timestamp now) noexcept { (void)throttle_.try_take(now); }

    KillSwitch& kill_switch() noexcept { return kill_; }
    [[nodiscard]] const KillSwitch& kill_switch() const noexcept { return kill_; }
    [[nodiscard]] const RiskLimits& limits() const noexcept { return limits_; }

private:
    RiskLimits limits_;
    Price tick_;
    Throttle throttle_;
    KillSwitch kill_;
};

}  // namespace qa
