// Quoting and risk parameters as they travel between the warm path, the journal and the engine.
#pragma once

#include <algorithm>
#include <cstdint>

#include "application/market_maker.hpp"
#include "schemas/ipc_messages.hpp"

namespace qa::engine {

inline ipc::ParamsBlock to_block(const MarketMakerConfig& c) {
    ipc::ParamsBlock b{};
    b.gamma = c.quote.gamma;
    b.k = c.quote.k;
    b.tau_seconds = c.quote.tau_seconds;
    b.min_half_spread_ticks = c.quote.min_half_spread_ticks;
    b.skew_ticks_at_max = c.quote.skew_ticks_at_max;
    b.pull_imbalance = c.quote.pull_imbalance;
    b.quote_qty = c.quote.quote_qty.v;
    b.max_position = c.quote.max_position.v;
    b.requote_ticks = c.quote.requote_ticks;
    b.max_spread_ticks = c.quote.max_spread_ticks;
    b.join_only = c.quote.join_only ? 1 : 0;
    b.max_order_qty = c.risk.max_order_qty.v;
    b.max_order_notional_usd = c.risk.max_order_notional / 10'000;
    b.risk_max_position = c.risk.max_position.v;
    b.collar_ticks = c.risk.collar_ticks;
    b.max_msgs_per_second = c.risk.max_msgs_per_second;
    return b;
}

// Sanity checks the engine owns whatever the warm path already checked: a bad value never reaches the quoter.
inline const char* invalid(const ipc::ParamsBlock& b, std::int64_t lot) {
    if (!(b.gamma > 0 && b.gamma < 10)) return "gamma out of range (0, 10)";
    if (!(b.k > 0 && b.tau_seconds > 0)) return "k and tau must be positive";
    if (!(b.min_half_spread_ticks >= 0.5 && b.min_half_spread_ticks <= 50)) return "min half spread 0.5..50 ticks";
    if (!(b.skew_ticks_at_max >= 0 && b.skew_ticks_at_max <= 50)) return "skew 0..50 ticks";
    if (b.quote_qty <= 0 || b.quote_qty % lot != 0) return "quote size must be a positive whole number of lots";
    if (b.max_position <= 0 || b.risk_max_position <= 0 || b.max_order_qty <= 0) return "limits must be positive";
    if (b.quote_qty > b.max_order_qty) return "quote size above the max order size";
    if (b.requote_ticks < 1 || b.collar_ticks < 1 || b.max_msgs_per_second < 1) return "requote, collar and throttle must be >= 1";
    if (b.max_order_notional_usd <= 0) return "max order notional must be positive";
    return nullptr;
}

template <class MM>
void apply(MM& mm, const ipc::ParamsBlock& b, Timestamp ts) {
    QuotePolicy q = mm.config().quote;
    q.gamma = b.gamma;
    q.k = b.k;
    q.tau_seconds = b.tau_seconds;
    q.min_half_spread_ticks = b.min_half_spread_ticks;
    q.skew_ticks_at_max = b.skew_ticks_at_max;
    q.pull_imbalance = b.pull_imbalance;
    q.quote_qty = Qty{b.quote_qty};
    q.max_position = Qty{b.max_position};
    q.requote_ticks = static_cast<int>(b.requote_ticks);
    q.max_spread_ticks = static_cast<int>(std::min<std::int64_t>(b.max_spread_ticks, 1'000'000));
    q.join_only = b.join_only != 0;
    RiskLimits r = mm.config().risk;
    r.max_order_qty = Qty{b.max_order_qty};
    r.max_order_notional = b.max_order_notional_usd * 10'000;
    r.max_position = Qty{b.risk_max_position};
    r.collar_ticks = b.collar_ticks;
    r.max_msgs_per_second = static_cast<int>(b.max_msgs_per_second);
    mm.set_quote_policy(q, ts);
    mm.set_risk_limits(r, ts);
}

}  // namespace qa::engine
