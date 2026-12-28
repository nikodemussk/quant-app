// Quoting context: which quotes we want resting, given fair value and inventory.
// The warm path turns the Avellaneda-Stoikov model into two coefficients; the hot path
// only multiplies, adds and snaps to the tick grid.
#pragma once

#include <algorithm>
#include <cmath>

#include "domain/market_data/order_book.hpp"
#include "domain/pricing/fair_value.hpp"
#include "domain/quoting/queue_value.hpp"

namespace qa {

// What trading one share costs or earns apart from the price, in Price units (USD x 10^4) per share.
struct QuoteFees {
    double rebate{0.0};         // maker rebate; positive = paid to us. It differs by tape, so it is set per instrument
    double sale_rate{0.0};      // SEC Section 31, as a fraction of the price, on sales only
    double sale_per_share{0.0}; // FINRA TAF, on sales only
    [[nodiscard]] double on_sale(double px) const noexcept { return px * sale_rate + sale_per_share; }
};

// Which quote carries the sale fee. Every round trip sells once, so it pays the fee exactly once.
//   Off      quotes ignore fees (they are still charged in the PnL)
//   AtSale   the offer carries it, always: cash accounting
//   Opening  the side that adds to the position carries it. Long, the fee on the shares we hold is already owed
//            whatever we do, so selling them costs nothing extra and buying more does; short or flat, a new sale
//            is what incurs it. Flat, either side opens a position that needs one sale, so both carry it.
enum class FeeMode : std::uint8_t { Off, AtSale, Opening };

struct QuotePolicy {
    double gamma{0.05};          // risk aversion, per USD per lot
    double k{300.0};             // order-arrival decay, per USD of distance from mid
    double tau_seconds{30.0};    // holding horizon used for the inventory penalty
    double min_half_spread_ticks{0.5};
    double skew_ticks_at_max{3.0};  // linear inventory skew: reservation shift at max position
    Qty quote_qty{Qty{200}};              // round 5: 200 beat 100, 300 and 500 out of sample
    Qty lot{Qty{100}};
    Qty max_position{Qty{2000}};          // round 5: 2000 beat 500, 1000 and 3000 (with size 200)
    int max_depth_ticks{20};     // never rest further than this from the touch
    int requote_ticks{1};        // keep a resting quote (and its queue priority) unless the target moves this far
    // Adverse-selection rules (see docs/BACKTEST_RESULTS.md). R1 is on. R2 was on until round 5: it was chosen
    // under the old pro-rata fill model on AAPL-heavy data; with the exact FIFO queue and one-tick names it
    // costs more fills than it saves (round 5, better on every day), so it is off by default. R3 is off.
    bool join_only{true};              // R1: never quote better than the best price other traders show
    double pull_imbalance{2.0};        // R2: no quote on a side whose queue imbalance is below -x (>1 disables)
    int max_spread_ticks{1'000'000};   // R3: quote only while the spread is at most this many ticks
    // R4 edge gate: quote a side only if the expected edge against the reservation price, plus the maker
    // rebate, is at least this many ticks. Off by default; meant to be used with the drift signal.
    bool edge_gate{false};
    double min_edge_ticks{0.0};
    // R5 thin level: other traders' size at the touch below this many shares means the level is about to be
    // cleared, and a fill there is followed by the price moving through it. Either step back one tick
    // (behind the thin level) or don't quote that side. 0 disables.
    std::int64_t min_level_qty{0};
    bool thin_step_back{true};
    bool thin_exempt_reducing{true};
    // Ladder: a second order per side, this many ticks behind the primary quote, resting in advance so it
    // already has queue priority when the level in front of it is cleared. 0 = off.
    int ladder_levels{0};
    int ladder_gap_ticks{1};
    // Queue value and fee awareness (docs/QUOTING_EXPERIMENTS.md): both off by default.
    QueueValuePolicy queue;
    FeeMode fee_mode{FeeMode::Off};
    double rebate_weight{1.0};  // with a fee mode on: share of the rebate given back as a tighter quote (0..1)
};

// Precomputed by the warm path whenever volatility moves; read by the hot path.
struct QuoteCoefficients {
    double skew_per_lot{0.0};    // Price units of reservation-price shift per lot of inventory
    double half_spread{0.0};     // Price units
};

[[nodiscard]] inline QuoteCoefficients compute_coefficients(const QuotePolicy& p, double var_per_sec_price_units,
                                                            Price tick) noexcept {
    constexpr double kUnitsPerUsd = 10'000.0;
    const double sigma2_usd = var_per_sec_price_units / (kUnitsPerUsd * kUnitsPerUsd);
    const double inv_term_usd = p.gamma * sigma2_usd * p.tau_seconds;                // per lot
    const double spread_usd = inv_term_usd + (2.0 / p.gamma) * std::log1p(p.gamma / p.k);
    QuoteCoefficients c;
    // Inventory skew: the larger of the model's term and the desk's linear target, so inventory
    // control never vanishes for low-volatility names.
    const double max_lots = static_cast<double>(p.max_position.v) / static_cast<double>(p.lot.v);
    const double linear = max_lots > 0 ? p.skew_ticks_at_max * static_cast<double>(tick.v) / max_lots : 0.0;
    c.skew_per_lot = std::max(inv_term_usd * kUnitsPerUsd, linear);
    c.half_spread = std::max(0.5 * spread_usd * kUnitsPerUsd, p.min_half_spread_ticks * static_cast<double>(tick.v));
    return c;
}

struct QuoteSide {
    Price price{Price::none()};
    Qty qty{};
    [[nodiscard]] constexpr bool active() const noexcept { return !price.is_none() && qty.v > 0; }
};

struct QuoteIntent {
    QuoteSide bid;
    QuoteSide ask;
};

class Quoter {
public:
    explicit Quoter(QuotePolicy policy) : policy_(policy) {}

    [[nodiscard]] QuoteIntent decide(const FairValue& fv, const BookTop& top, Qty position,
                                     const QuoteCoefficients& c) const noexcept {
        QuoteIntent q;
        if (!fv.valid || !top.two_sided() || top.crossed()) return q;
        const double tick = static_cast<double>(tick_.v);
        const double lots = static_cast<double>(position.v) / static_cast<double>(policy_.lot.v);
        const double reservation = fv.price - lots * c.skew_per_lot;

        // Fee-aware quoting: each side's distance from the reservation price also covers that side's own fees,
        //   half_spread + sale fee (if this side carries it) - rebate_weight x rebate.
        double bid_half = c.half_spread, ask_half = c.half_spread;
        if (policy_.fee_mode != FeeMode::Off) {
            bid_half += sale_fee(Side::Buy, reservation, position) - policy_.rebate_weight * fees_.rebate;
            ask_half += sale_fee(Side::Sell, reservation, position) - policy_.rebate_weight * fees_.rebate;
        }
        auto bid_px = Price{static_cast<std::int64_t>(std::floor((reservation - bid_half) / tick) * tick)};
        auto ask_px = Price{static_cast<std::int64_t>(std::ceil((reservation + ask_half) / tick) * tick)};

        // Never cross the market: a passive quote must stay strictly inside our side.
        const Price t{static_cast<std::int64_t>(tick)};
        bid_px = std::min(bid_px, top.ask - t);
        ask_px = std::max(ask_px, top.bid + t);

        // R1: join the best price, never lead it. A quote alone in front of the book is what gets hit
        // when the market has just moved away from it.
        if (policy_.join_only) {
            bid_px = std::min(bid_px, top.bid);
            ask_px = std::max(ask_px, top.ask);
        }
        // R5: don't sit at a touch that is about to be cleared.
        // The side that reduces inventory is exempt: pulling it would leave us holding the position one-sided.
        if (policy_.min_level_qty > 0) {
            const bool bid_reduces = policy_.thin_exempt_reducing && position.v < 0;
            const bool ask_reduces = policy_.thin_exempt_reducing && position.v > 0;
            if (!bid_reduces && bid_px == top.bid && top.bid_qty.v < policy_.min_level_qty) bid_px = policy_.thin_step_back ? top.bid - t : Price::none();
            if (!ask_reduces && ask_px == top.ask && top.ask_qty.v < policy_.min_level_qty) ask_px = policy_.thin_step_back ? top.ask + t : Price::none();
        }
        // R3: only one-tick (queue-protected) markets. A wider spread usually means one side was just cleared.
        if ((top.ask - top.bid).v > static_cast<std::int64_t>(policy_.max_spread_ticks) * t.v) return q;

        const Price max_depth = t * policy_.max_depth_ticks;
        const Qty bid_qty = whole_lots(std::min(policy_.quote_qty, Qty{policy_.max_position.v - position.v}));
        const Qty ask_qty = whole_lots(std::min(policy_.quote_qty, Qty{policy_.max_position.v + position.v}));
        // R2: a thin queue on our side is about to be cleared; stepping back a tick is not enough.
        const bool bid_thin = fv.imbalance < -policy_.pull_imbalance;
        const bool ask_thin = fv.imbalance > policy_.pull_imbalance;
        // R4: expected edge per share if filled = distance to the reservation price + rebate (less the side's sale
        // fee when fee-aware).
        bool bid_edge = true, ask_edge = true;
        if (policy_.edge_gate) {
            const double need = policy_.min_edge_ticks * tick;
            bid_edge = reservation - static_cast<double>(bid_px.v) + net_fee(Side::Buy, reservation, position) >= need;
            ask_edge = static_cast<double>(ask_px.v) - reservation + net_fee(Side::Sell, reservation, position) >= need;
        }
        if (bid_qty.v > 0 && !bid_px.is_none() && !bid_thin && bid_edge && bid_px >= top.bid - max_depth) q.bid = QuoteSide{bid_px, bid_qty};
        if (ask_qty.v > 0 && !ask_px.is_none() && !ask_thin && ask_edge && ask_px <= top.ask + max_depth) q.ask = QuoteSide{ask_px, ask_qty};
        return q;
    }

    [[nodiscard]] const QuotePolicy& policy() const noexcept { return policy_; }
    void set_tick(Price t) noexcept { tick_ = t; }
    void set_rebate(double price_units_per_share) noexcept { fees_.rebate = price_units_per_share; }
    void set_fees(const QuoteFees& f) noexcept { fees_ = f; }
    [[nodiscard]] double reservation(const FairValue& fv, Qty position, const QuoteCoefficients& c) const noexcept {
        return fv.price - static_cast<double>(position.v) / static_cast<double>(policy_.lot.v) * c.skew_per_lot;
    }
    // The part of the regulatory fee on a sale that a fill on this side is charged with (Price units per share).
    [[nodiscard]] double sale_fee(Side side, double px, Qty position) const noexcept {
        switch (policy_.fee_mode) {
            case FeeMode::Off: return 0.0;
            case FeeMode::AtSale: return side == Side::Sell ? fees_.on_sale(px) : 0.0;
            case FeeMode::Opening: return (side == Side::Buy ? position.v >= 0 : position.v <= 0) ? fees_.on_sale(px) : 0.0;
        }
        return 0.0;
    }
    // Paid to us per share filled on this side: the rebate less that side's sale fee.
    [[nodiscard]] double net_fee(Side side, double px, Qty position) const noexcept {
        return fees_.rebate - sale_fee(side, px, position);
    }

private:
    [[nodiscard]] Qty whole_lots(Qty q) const noexcept {
        return q.v <= 0 ? Qty{0} : Qty{(q.v / policy_.lot.v) * policy_.lot.v};
    }
    QuotePolicy policy_;
    Price tick_{100};
    QuoteFees fees_{};
};

}  // namespace qa
