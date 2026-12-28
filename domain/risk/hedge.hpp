// Risk context: when, and how much, to hedge the book's market exposure with one index instrument.
// A band policy: inside +-threshold nothing is traded, because every hedge pays the spread, the taker fee and,
// on sales, regulatory fees. Outside it, trade back to +-target on the same side of zero. The exposure passed
// in already includes the hedge held, so a hedge that is no longer needed is unwound by the same rule.
#pragma once

#include <cmath>

namespace qa {

struct HedgePolicy {
    double threshold_usd{0.0};  // 0 = no hedging
    double target_usd{0.0};     // must be below the threshold
    [[nodiscard]] bool enabled() const noexcept { return threshold_usd > 0.0; }
};

// Signed USD of the hedge instrument to trade (+ buy). `beta_usd` is the beta-weighted net exposure.
[[nodiscard]] inline double hedge_trade_usd(const HedgePolicy& p, double beta_usd) noexcept {
    if (!p.enabled() || !(std::fabs(beta_usd) > p.threshold_usd)) return 0.0;
    return std::copysign(p.target_usd, beta_usd) - beta_usd;
}

}  // namespace qa
