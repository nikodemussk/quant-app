// Quoting context: what can take size, price or a whole side away from the quote the quoter asked for.
// Each rule is a pure function of the quote and the few facts it depends on. None of them ever adds risk: a rule
// removes a side, makes it smaller or moves it away from the market. The market maker decides which rules apply.
#pragma once

#include <algorithm>
#include <cstdint>

#include "domain/quoting/quoter.hpp"
#include "domain/shared_kernel/types.hpp"

namespace qa::restrict_quote {

[[nodiscard]] constexpr std::int64_t whole_lots(std::int64_t shares, Qty lot) noexcept { return shares / lot.v * lot.v; }

// The price may lean on a virtual position (portfolio skew, shares waiting for the auction); sizes follow the real one.
inline void size_to_position(QuoteIntent& want, std::int64_t position, Qty quote_qty, Qty max_position, Qty lot) noexcept {
    const auto room = [&](std::int64_t left) { return Qty{whole_lots(std::max<std::int64_t>(0, std::min(quote_qty.v, left)), lot)}; };
    if (want.bid.active()) want.bid.qty = room(max_position.v - position);
    if (want.ask.active()) want.ask.qty = room(max_position.v + position);
}

// The leader has just moved against one side: take it away before the slower aggressors arrive. Never moves a quote forward.
inline void withdraw_threatened_side(QuoteIntent& want, double lead_ticks, double pull_at) noexcept {
    if (lead_ticks <= -pull_at) want.bid = QuoteSide{};
    if (lead_ticks >= pull_at) want.ask = QuoteSide{};
}

// Event caution: half size (at least one lot), one tick behind where we would normally be.
inline void be_cautious(QuoteIntent& want, Price tick, Qty lot) noexcept {
    const auto half = [&](Qty q) { return Qty{std::max(lot.v, whole_lots(q.v / 2, lot))}; };
    if (want.bid.active()) want.bid = QuoteSide{want.bid.price - tick, half(want.bid.qty)};
    if (want.ask.active()) want.ask = QuoteSide{want.ask.price + tick, half(want.ask.qty)};
}

// Stop adding risk, but keep working the side that reduces inventory so the position is not stranded.
inline void only_reducing_side(QuoteIntent& want, std::int64_t position) noexcept {
    if (position >= 0) want.bid = QuoteSide{};
    if (position <= 0) want.ask = QuoteSide{};
}

// Work the inventory down, and never through zero.
inline void unwind(QuoteIntent& want, std::int64_t position, Qty lot) noexcept {
    const auto cap = [&](QuoteSide& s, std::int64_t left) {
        const std::int64_t q = std::min(s.qty.v, whole_lots(std::max<std::int64_t>(0, left), lot));
        s = q > 0 ? QuoteSide{s.price, Qty{q}} : QuoteSide{};
    };
    if (want.bid.active()) cap(want.bid, -position);
    if (want.ask.active()) cap(want.ask, position);
}

// The index hedge is about to take from the other side: our own quote there steps aside first.
inline void step_aside_for_hedge(QuoteIntent& want, int hedge_direction) noexcept {
    if (hedge_direction > 0) want.ask = QuoteSide{};
    if (hedge_direction < 0) want.bid = QuoteSide{};
}

}  // namespace qa::restrict_quote
