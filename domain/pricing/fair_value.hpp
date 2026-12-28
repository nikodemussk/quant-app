// Pricing context: what an instrument is worth right now.
// Pure functions plus one small estimator; no I/O, no allocation.
#pragma once

#include <cmath>

#include "domain/market_data/order_book.hpp"

namespace qa {

struct FairValue {
    double price{0.0};      // in Price units (USD x 10^4), fractional allowed
    double imbalance{0.0};  // (bidQty - askQty) / (bidQty + askQty), in [-1, 1]
    bool valid{false};
};

// Microprice: the mid weighted toward the side with less displayed size,
// which is where the next price move is more likely to go.
[[nodiscard]] inline FairValue microprice(const BookTop& t) noexcept {
    if (!t.two_sided() || t.crossed() || t.bid_qty.v <= 0 || t.ask_qty.v <= 0) return {};
    const double b = static_cast<double>(t.bid.v), a = static_cast<double>(t.ask.v);
    const double qb = static_cast<double>(t.bid_qty.v), qa_ = static_cast<double>(t.ask_qty.v);
    const double total = qb + qa_;
    return FairValue{(b * qa_ + a * qb) / total, (qb - qa_) / total, true};
}

[[nodiscard]] inline double mid(const BookTop& t) noexcept {
    return 0.5 * (static_cast<double>(t.bid.v) + static_cast<double>(t.ask.v));
}

// Realised variance of the mid per second, as an exponentially weighted estimate.
// The warm path reads it to recompute quoting coefficients; the hot path only updates it.
class VolatilityEstimator {
public:
    explicit VolatilityEstimator(double half_life_seconds = 300.0, double initial_var_per_sec = 0.0)
        : half_life_s_(half_life_seconds), var_per_s_(initial_var_per_sec) {}

    void on_mid(double mid_px, Timestamp ts) noexcept {
        if (last_ts_.ns == 0) { last_mid_ = mid_px; last_ts_ = ts; return; }
        const double dt = static_cast<double>(ts.ns - last_ts_.ns) * 1e-9;
        if (dt < 1.0) return;  // sample at most once a second to avoid microstructure noise
        const double ret = mid_px - last_mid_;
        const double inst = ret * ret / dt;
        const double alpha = 1.0 - std::exp2(-dt / half_life_s_);
        var_per_s_ = (samples_ == 0 && var_per_s_ == 0.0) ? inst : var_per_s_ + alpha * (inst - var_per_s_);
        ++samples_;
        last_mid_ = mid_px;
        last_ts_ = ts;
    }

    [[nodiscard]] double variance_per_second() const noexcept { return var_per_s_; }  // (Price units)^2 / s
    [[nodiscard]] long samples() const noexcept { return samples_; }

private:
    double half_life_s_;
    double var_per_s_;
    double last_mid_{0.0};
    Timestamp last_ts_{};
    long samples_{0};
};

}  // namespace qa
