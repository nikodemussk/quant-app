// Quoting context: a per-instrument toxicity monitor.
// It scores our own recent fills by what happened next: the mid 1 s after each fill against the fill price,
// plus the rebate earned. When the average over the last N fills turns negative, our liquidity is being
// picked off, so quoting pauses for a cool-off period and then resumes with a fresh window.
// Fully causal: a fill is scored only once its horizon has passed in the event stream.
#pragma once

#include <array>
#include <cstdint>

#include "domain/shared_kernel/types.hpp"

namespace qa {

struct ToxicityPolicy {
    bool enabled{false};
    int window_fills{100};                  // score over this many recent fills
    std::int64_t horizon_ns{kNsPerSec};     // markout horizon
    std::int64_t pause_ns{300 * kNsPerSec}; // cool-off once toxic
    double rebate_per_share{20.0};          // Price units (USD x 10^4) per share; set from the fee schedule
};

class ToxicityMonitor {
public:
    explicit ToxicityMonitor(ToxicityPolicy p) : p_(p) {}

    void on_fill(Timestamp ts, Side side, Price px, Qty qty) noexcept {
        if (!p_.enabled) return;
        if (pending_count_ == kPending) [[unlikely]] { pending_head_ = (pending_head_ + 1) % kPending; --pending_count_; }
        pending_[(pending_head_ + pending_count_) % kPending] = Pending{ts.ns + p_.horizon_ns, sign(side), static_cast<double>(px.v),
                                                                        static_cast<double>(qty.v)};
        ++pending_count_;
    }

    // Score every fill whose horizon has passed, using the current mid. Returns true while paused.
    bool update(Timestamp now, double mid_px) noexcept {
        if (!p_.enabled) return false;
        while (pending_count_ > 0 && pending_[pending_head_].due_ns <= now.ns) {
            const Pending& f = pending_[pending_head_];
            const double per_share = f.side * (mid_px - f.price) + p_.rebate_per_share;
            push_score(per_share, f.qty);
            pending_head_ = (pending_head_ + 1) % kPending;
            --pending_count_;
        }
        if (now.ns < paused_until_ns_) return true;
        if (scored_ >= p_.window_fills && score_sum_ < 0.0) {
            paused_until_ns_ = now.ns + p_.pause_ns;
            ++pauses_;
            reset_window();
            return true;
        }
        return false;
    }

    [[nodiscard]] long pauses() const noexcept { return pauses_; }

private:
    static constexpr int kPending = 256;
    static constexpr int kWindowMax = 512;
    struct Pending { std::int64_t due_ns; int side; double price; double qty; };

    void push_score(double per_share, double qty) noexcept {
        const int n = p_.window_fills < kWindowMax ? p_.window_fills : kWindowMax;
        const double v = per_share * qty;
        if (scored_ >= n) score_sum_ -= window_[static_cast<std::size_t>(next_ % n)];
        window_[static_cast<std::size_t>(next_ % n)] = v;
        score_sum_ += v;
        ++next_;
        if (scored_ < n) ++scored_;
    }
    void reset_window() noexcept { scored_ = 0; next_ = 0; score_sum_ = 0.0; }

    ToxicityPolicy p_;
    std::array<Pending, kPending> pending_{};
    int pending_head_{0}, pending_count_{0};
    std::array<double, kWindowMax> window_{};
    int scored_{0};
    long next_{0};
    double score_sum_{0.0};
    std::int64_t paused_until_ns_{0};
    long pauses_{0};
};

}  // namespace qa
