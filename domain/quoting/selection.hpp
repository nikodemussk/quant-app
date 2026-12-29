// Quoting context: should this name be quoted right now?
// The desk list used to be chosen offline from whole days. This decides live, from three things a trading desk
// can see at the time: the spread in ticks and the queue length at the touch (both time-averaged), and what our
// own recent passive fills earned `horizon` after they happened, net of rebate and sale fees.
//   off   as soon as one measure is clearly bad (the exit limits), for at least `cooloff`
//   on    once spread and queue are clearly good (the stricter entry limits) and the cool-off has passed
// The gap between entry and exit limits is the hysteresis. Fills are scored only when their horizon has passed.
// What "off" means is the market maker's business: it stops adding and keeps working the side that reduces.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "domain/shared_kernel/types.hpp"

namespace qa {

struct SelectionPolicy {
    bool enabled{false};
    double enter_spread_ticks{1.3}, exit_spread_ticks{1.6};
    double enter_depth{500.0}, exit_depth{300.0};   // shares at the touch, mean of the two sides
    double max_price{0.0};                          // Price units; 0 = no limit. Sale fees and price moves grow with the
                                                    // price, the one-cent spread does not. Back in 5% below the limit.
    double exit_markout_ticks{-0.1};                // quantity-weighted mean per share of the last window
    int min_fills{50};                              // never judge fewer fills than this (window: 2x)
    std::int64_t horizon_ns{5 * kNsPerSec};
    std::int64_t cooloff_ns{900 * kNsPerSec};
    double half_life_s{120.0};                      // averaging of spread and depth
    std::int64_t warmup_ns{60 * kNsPerSec};         // observe this long before the first decision to quote
};

class NameSelector {
public:
    explicit NameSelector(const SelectionPolicy& p) : p_(p), on_(!p.enabled) {
        p_.min_fills = std::clamp(p_.min_fills, 1, kWindow / 2);
    }

    // `net_fee` = what the fill earned (+) or cost (-) in fees, per share, price units.
    void on_fill(Timestamp ts, Side side, Price px, Qty qty, double net_fee) noexcept {
        if (!p_.enabled) return;
        if (pending_n_ == kPending) { pending_head_ = (pending_head_ + 1) % kPending; --pending_n_; }  // drop the oldest
        pending_[(pending_head_ + pending_n_++) % kPending] =
            Pending{ts.ns + p_.horizon_ns, static_cast<double>(sign(side)), static_cast<double>(px.v) - sign(side) * net_fee, static_cast<double>(qty.v)};
    }

    // Once a second or so. Returns whether to quote.
    bool observe(Timestamp now, double spread_ticks, double depth, double mid_px, double tick) noexcept {
        if (!p_.enabled) return true;
        if (first_ns_ == 0) { first_ns_ = last_ns_ = now.ns; spread_ = spread_ticks; depth_ = depth; }
        const double w = 1.0 - std::exp2(-static_cast<double>(now.ns - last_ns_) / (p_.half_life_s * 1e9));
        spread_ += w * (spread_ticks - spread_);
        depth_ += w * (depth - depth_);
        if (!on_) off_ns_ += now.ns - last_ns_;
        last_ns_ = now.ns;
        while (pending_n_ > 0 && pending_[pending_head_].due_ns <= now.ns) {
            const Pending& f = pending_[pending_head_];
            score(f.side * (mid_px - f.cost) / tick, f.qty);
            pending_head_ = (pending_head_ + 1) % kPending;
            --pending_n_;
        }
        if (on_) {
            const bool toxic = scored_ >= p_.min_fills && markout_ticks() < p_.exit_markout_ticks;
            if (toxic || spread_ > p_.exit_spread_ticks || depth_ < p_.exit_depth || (p_.max_price > 0 && mid_px > p_.max_price)) {
                on_ = false;
                ++switches_;
                resume_ns_ = now.ns + p_.cooloff_ns;
                scored_ = next_ = 0;  // a fresh judgement after the pause
            }
        } else if (now.ns >= resume_ns_ && now.ns - first_ns_ >= p_.warmup_ns && spread_ < p_.enter_spread_ticks && depth_ > p_.enter_depth &&
                   (p_.max_price <= 0 || mid_px <= 0.95 * p_.max_price)) {
            on_ = true;
            ++switches_;
        }
        return on_;
    }

    [[nodiscard]] bool on() const noexcept { return on_; }
    [[nodiscard]] double spread_ticks() const noexcept { return spread_; }
    [[nodiscard]] double depth() const noexcept { return depth_; }
    [[nodiscard]] int scored() const noexcept { return scored_; }
    [[nodiscard]] double markout_ticks() const noexcept {
        double v = 0, q = 0;
        for (int i = 0; i < scored_; ++i) { v += value_[static_cast<std::size_t>(i)]; q += qty_[static_cast<std::size_t>(i)]; }
        return q > 0 ? v / q : 0.0;
    }
    [[nodiscard]] long switches() const noexcept { return switches_; }
    [[nodiscard]] double off_seconds() const noexcept { return static_cast<double>(off_ns_) * 1e-9; }

private:
    static constexpr int kPending = 256, kWindow = 512;
    struct Pending { std::int64_t due_ns; double side, cost, qty; };
    void score(double ticks, double qty) noexcept {
        const int n = 2 * p_.min_fills;
        value_[static_cast<std::size_t>(next_)] = ticks * qty;
        qty_[static_cast<std::size_t>(next_)] = qty;
        next_ = (next_ + 1) % n;
        scored_ = std::min(scored_ + 1, n);
    }

    SelectionPolicy p_;
    bool on_;
    double spread_{0}, depth_{0};
    std::int64_t first_ns_{0}, last_ns_{0}, resume_ns_{0}, off_ns_{0};
    std::array<Pending, kPending> pending_{};
    int pending_head_{0}, pending_n_{0};
    std::array<double, kWindow> value_{}, qty_{};
    int scored_{0}, next_{0};
    long switches_{0};
};

}  // namespace qa
