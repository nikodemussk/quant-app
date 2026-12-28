// Position and PnL context: inventory and cash, marked to a price.
// Cash is kept in Price units x shares (USD x 10^4) as an integer, so PnL never drifts.
#pragma once

#include <cstdint>

#include "domain/shared_kernel/types.hpp"

namespace qa {

class Position {
public:
    void on_fill(Side side, Price px, Qty qty, std::int64_t fee_per_share_e4) noexcept {
        const std::int64_t s = sign(side);
        shares_ += s * qty.v;
        cash_e4_ -= s * px.v * qty.v;
        fees_e4_ += fee_per_share_e4 * qty.v;  // negative = rebate earned
        volume_ += qty.v;
        ++fills_;
    }

    [[nodiscard]] Qty shares() const noexcept { return Qty{shares_}; }
    [[nodiscard]] std::int64_t volume() const noexcept { return volume_; }
    [[nodiscard]] std::int64_t fills() const noexcept { return fills_; }

    // Mark-to-market PnL in USD before and after fees.
    [[nodiscard]] double gross_pnl_usd(double mark_price_units) const noexcept {
        return (static_cast<double>(cash_e4_) + static_cast<double>(shares_) * mark_price_units) / 10'000.0;
    }
    [[nodiscard]] double fees_usd() const noexcept { return static_cast<double>(fees_e4_) / 10'000.0; }
    [[nodiscard]] double net_pnl_usd(double mark_price_units) const noexcept {
        return gross_pnl_usd(mark_price_units) - fees_usd();
    }

private:
    std::int64_t shares_{0};
    std::int64_t cash_e4_{0};
    std::int64_t fees_e4_{0};
    std::int64_t volume_{0};
    std::int64_t fills_{0};
};

}  // namespace qa
