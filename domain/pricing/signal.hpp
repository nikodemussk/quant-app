// Pricing context: short-horizon drift signal from the order book and trade flow.
//
// The same class computes features in research (offline replay) and in trading (hot path), so the
// model is always evaluated on exactly the inputs it was fitted on. All features are scale-free
// (imbalances, flows normalised by depth, prices in ticks), so one model can be pooled across names.
// Flows decay exponentially in event time; every update is O(1) with no allocation.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "domain/market_data/market_event.hpp"
#include "domain/market_data/order_book.hpp"

namespace qa {

enum SignalFeature : int {
    kImb1 = 0,       // (bidQty - askQty) / (bidQty + askQty) at the touch
    kImb1OneTick,    // the same, only when the spread is one tick (0 otherwise): queues matter most there
    kImb3,           // the same over the best three levels per side
    kOfiFast,        // order-flow imbalance (Cont, Kukanov & Stoikov 2014), 1 s decay, / mean touch depth
    kOfiSlow,        // the same with a 10 s decay
    kTfiFast,        // signed traded volume (buyer-initiated +), 1 s decay, / mean touch depth
    kTfiSlow,        // the same with a 10 s decay
    kMomentum,       // mid minus its 5 s exponential average, in ticks
    kSpreadExtra,    // spread in ticks minus one
    kMicroDev,       // microprice minus mid, in ticks (= imb1 x half-spread): imbalance matters more on wide spreads
    kFeatureCount
};

inline constexpr const char* kFeatureNames[kFeatureCount] = {"imb1", "imb1_one_tick", "imb3", "ofi_1s", "ofi_10s",
                                                             "tfi_1s", "tfi_10s", "momentum_5s", "spread_extra", "micro_dev"};

using FeatureVector = std::array<double, kFeatureCount>;

// Linear model: predicted mid change over the horizon, in ticks. Fitted offline, loaded at startup.
struct SignalModel {
    bool enabled{false};
    double horizon_s{5.0};
    double intercept{0.0};
    FeatureVector weights{};
    double clamp_ticks{2.0};  // never trust a prediction beyond this

    [[nodiscard]] double predict_ticks(const FeatureVector& f) const noexcept {
        double y = intercept;
        for (int i = 0; i < kFeatureCount; ++i) y += weights[static_cast<std::size_t>(i)] * f[static_cast<std::size_t>(i)];
        return y > clamp_ticks ? clamp_ticks : y < -clamp_ticks ? -clamp_ticks : y;
    }
};

class SignalFeatures {
public:
    // A trade printed against a resting order. The resting side tells us the aggressor:
    // a resting bid executed means a seller crossed the spread.
    void on_market_event(const MarketEvent& e) noexcept {
        if (e.type != MarketEventType::Execute && e.type != MarketEventType::ExecuteHidden) return;
        decay_to(e.ts);
        const double signed_qty = (e.side == Side::Buy ? -1.0 : 1.0) * static_cast<double>(e.qty.v);
        tfi_fast_ += signed_qty;
        tfi_slow_ += signed_qty;
    }

    // The touch changed (or a decision is due). depth3 = summed size of the best three levels per side.
    void on_book(Timestamp ts, const BookTop& t, double depth3_bid, double depth3_ask, Price tick) noexcept {
        if (!t.two_sided() || t.crossed()) return;
        decay_to(ts);
        const double qb = static_cast<double>(t.bid_qty.v), qa = static_cast<double>(t.ask_qty.v);
        const double tk = static_cast<double>(tick.v);
        const double mid_ticks = 0.5 * static_cast<double>(t.bid.v + t.ask.v) / tk;

        if (have_prev_) {
            // e_n = bid-side flow minus ask-side flow at the touch.
            double e = 0.0;
            if (t.bid >= prev_.bid) e += qb;
            if (t.bid <= prev_.bid) e -= static_cast<double>(prev_.bid_qty.v);
            if (t.ask <= prev_.ask) e -= qa;
            if (t.ask >= prev_.ask) e += static_cast<double>(prev_.ask_qty.v);
            ofi_fast_ += e;
            ofi_slow_ += e;
        } else {
            mid_ema_ = mid_ticks;
            depth_ema_ = 0.5 * (qb + qa);
        }
        // Slow-moving normalisers and the momentum anchor, decayed by the time since the last book update.
        const double dtb = last_book_ns_ == 0 ? 0.0 : static_cast<double>(ts.ns - last_book_ns_) * 1e-9;
        if (dtb > 0.0) {
            depth_ema_ += (1.0 - std::exp(-dtb / 60.0)) * (0.5 * (qb + qa) - depth_ema_);
            mid_ema_ += (1.0 - std::exp(-dtb / 5.0)) * (mid_ticks - mid_ema_);
        }
        last_book_ns_ = ts.ns;
        prev_ = t;
        have_prev_ = true;

        const double spread_ticks = static_cast<double>((t.ask - t.bid).v) / tk;
        const double norm = depth_ema_ > 1.0 ? depth_ema_ : 1.0;
        const double imb1 = (qb - qa) / (qb + qa);
        f_[kImb1] = imb1;
        f_[kImb1OneTick] = spread_ticks <= 1.0 + 1e-9 ? imb1 : 0.0;
        f_[kImb3] = depth3_bid + depth3_ask > 0 ? (depth3_bid - depth3_ask) / (depth3_bid + depth3_ask) : 0.0;
        f_[kOfiFast] = ofi_fast_ / norm;
        f_[kOfiSlow] = ofi_slow_ / norm;
        f_[kTfiFast] = tfi_fast_ / norm;
        f_[kTfiSlow] = tfi_slow_ / norm;
        f_[kMomentum] = mid_ticks - mid_ema_;
        f_[kSpreadExtra] = spread_ticks - 1.0;
        f_[kMicroDev] = 0.5 * spread_ticks * imb1;
        ready_ = true;
    }

    [[nodiscard]] const FeatureVector& values() const noexcept { return f_; }
    [[nodiscard]] bool ready() const noexcept { return ready_; }

private:
    void decay_to(Timestamp ts) noexcept {
        if (last_ts_.ns == 0) { last_ts_ = ts; return; }
        const double dt = static_cast<double>(ts.ns - last_ts_.ns) * 1e-9;
        if (dt <= 0.0) return;
        last_ts_ = ts;
        const double k_fast = std::exp(-dt / 1.0), k_slow = std::exp(-dt / 10.0);
        ofi_fast_ *= k_fast; tfi_fast_ *= k_fast;
        ofi_slow_ *= k_slow; tfi_slow_ *= k_slow;
    }

    FeatureVector f_{};
    BookTop prev_{};
    bool have_prev_{false};
    bool ready_{false};
    Timestamp last_ts_{};
    double ofi_fast_{0}, ofi_slow_{0}, tfi_fast_{0}, tfi_slow_{0};
    double mid_ema_{0}, depth_ema_{0};
    std::int64_t last_book_ns_{0};
};

// Summed size of the best `n` levels on one side (used for the depth-imbalance feature).
[[nodiscard]] inline double depth_n(const OrderBook& book, Side side, Price best, Qty best_qty, int n) noexcept {
    if (best.is_none()) return 0.0;
    double sum = static_cast<double>(best_qty.v);
    Price px = best;
    for (int i = 1; i < n; ++i) {
        const auto [np, nq] = book.next_level(side, px);
        if (np.is_none()) break;
        sum += static_cast<double>(nq.v);
        px = np;
    }
    return sum;
}

}  // namespace qa
