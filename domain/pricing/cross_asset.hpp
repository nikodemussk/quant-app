// Cross-asset pricing: what a correlated, more liquid instrument (an index ETF, or a future in production)
// says about where this instrument's price is about to be. The leader moves first; names that have not yet
// followed are expected to catch up by beta times the leader's recent move, less what they already moved.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "domain/shared_kernel/types.hpp"

namespace qa {

// A price's deviation from its own time-decayed average, as a fraction of the price. Evaluated lazily, so the
// average keeps converging on the last price between updates.
class RecentMove {
public:
    explicit RecentMove(double tau_seconds = 1.0) : tau_ns_(tau_seconds * 1e9) {}
    void update(Timestamp ts, double price) noexcept {
        if (price_ <= 0.0) { avg_ = price; }
        else { avg_ = price_ + (avg_ - price_) * std::exp(-static_cast<double>(ts.ns - ts_) / tau_ns_); }
        price_ = price;
        ts_ = ts.ns;
    }
    [[nodiscard]] double value(Timestamp now) const noexcept {
        if (price_ <= 0.0) return 0.0;
        const double avg_now = price_ + (avg_ - price_) * std::exp(-static_cast<double>(now.ns - ts_) / tau_ns_);
        return (price_ - avg_now) / price_;
    }
    [[nodiscard]] double price() const noexcept { return price_; }

private:
    double tau_ns_;
    double price_{0.0}, avg_{0.0};
    std::int64_t ts_{0};
};

// Beta of this instrument's one-second returns on the leader's, exponentially weighted (about 10 minutes).
class BetaEstimator {
public:
    BetaEstimator() = default;
    // Names that follow with a delay need a longer period: over one second their beta looks too small (Epps effect).
    BetaEstimator(std::int64_t period_ns, double weight, std::int64_t min_samples) : period_ns_(period_ns), a_(weight), min_n_(min_samples) {}
    void sample(Timestamp ts, double own, double leader) noexcept {
        if (own <= 0.0 || leader <= 0.0) return;
        if (last_ts_ == 0) { last_ts_ = ts.ns; own_ = own; leader_ = leader; return; }
        if (ts.ns - last_ts_ < period_ns_) return;
        const double ro = own / own_ - 1.0, rl = leader / leader_ - 1.0;
        cov_ += a_ * (ro * rl - cov_);
        var_ += a_ * (rl * rl - var_);
        ++n_;
        last_ts_ = ts.ns; own_ = own; leader_ = leader;
    }
    [[nodiscard]] bool ready() const noexcept { return n_ >= min_n_ && var_ > 0.0; }
    [[nodiscard]] double beta() const noexcept { return ready() ? std::clamp(cov_ / var_, -4.0, 4.0) : 0.0; }

private:
    std::int64_t period_ns_{kNsPerSec};
    double a_{1.0 / 600.0};
    std::int64_t min_n_{300};
    std::int64_t last_ts_{0};
    double own_{0.0}, leader_{0.0}, cov_{0.0}, var_{0.0};
    std::int64_t n_{0};
};

}  // namespace qa
