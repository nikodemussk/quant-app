// The market-making use case. Generic over its driven ports (gateway, clock, journal);
// driven itself by market data, execution reports, timers and operator commands.
// Single-threaded by design: one instance per region, pinned to one core.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "application/ports.hpp"
#include "domain/market_data/order_book.hpp"
#include "domain/orders/order.hpp"
#include "domain/position/position.hpp"
#include "domain/pricing/fair_value.hpp"
#include "domain/pricing/signal.hpp"
#include "domain/quoting/queue_value.hpp"
#include "domain/quoting/quoter.hpp"
#include "domain/quoting/toxicity.hpp"
#include "domain/risk/pre_trade_risk.hpp"

namespace qa {

struct FeeSchedule {
    std::int64_t maker_fee_e4{-20};  // per share, Price units; negative = rebate ($0.0020)
    std::int64_t taker_fee_e4{30};   // per share ($0.0030)
    // Regulatory fees on every sale, passed through by the exchange (rates as of 2026; both change yearly):
    double sec_fee_rate{20.60e-6};       // SEC Section 31: $20.60 per $1m sold
    double taf_per_share_e4{1.95};       // FINRA Trading Activity Fee: $0.000195 per share sold
    [[nodiscard]] std::int64_t regulatory_e4(Side side, Price px) const noexcept {
        return side == Side::Sell ? std::llround(static_cast<double>(px.v) * sec_fee_rate + taf_per_share_e4) : 0;
    }
};

struct MarketMakerConfig {
    InstrumentId instrument{};
    Price tick{100};
    QuotePolicy quote;
    RiskLimits risk;
    FeeSchedule fees;
    double initial_var_per_sec{0.0};
    double vol_half_life_s{300.0};
    double max_loss_usd{50'000.0};   // drawdown stop: trips the kill switch
    // Live feeds include our own resting orders; replay books do not. When true, our orders are
    // removed from the top of book before any decision, so fair value and the rules see other traders only.
    bool book_includes_own_orders{true};
    ToxicityPolicy toxicity;
    // Short-horizon drift model. When enabled, fair value = mid + predicted move (instead of the microprice).
    SignalModel signal;
    double external_alpha_requote_ticks{0.2};  // re-decide when the cross-asset lead has moved this much
    double external_alpha_pull_ticks{0.0};     // > 0: use the lead only to pull the threatened side at this size
};

template <OrderGateway Gw, Clock Clk, EventJournal J>
class MarketMaker {
public:
    MarketMaker(const MarketMakerConfig& cfg, Gw& gateway, const Clk& clock, J& journal)
        : cfg_(cfg), gw_(gateway), clock_(clock), journal_(journal), book_(cfg.tick),
          vol_(cfg.vol_half_life_s, cfg.initial_var_per_sec), quoter_(cfg.quote), risk_(cfg.risk, cfg.tick),
          toxicity_([&] { ToxicityPolicy t = cfg.toxicity; t.rebate_per_share = static_cast<double>(-cfg.fees.maker_fee_e4); return t; }()) {
        quoter_.set_tick(cfg.tick);
        quoter_.set_fees(quote_fees());
        bid_.side = Side::Buy;
        ask_.side = Side::Sell;
        bid2_.side = Side::Buy;
        ask2_.side = Side::Sell;
        coeffs_ = compute_coefficients(cfg_.quote, cfg_.initial_var_per_sec, cfg_.tick);
    }

    // ---- driving port: market data -------------------------------------------------
    // The feed adapter applies level changes, then signals that a message is complete.
    void on_level(Side side, Price px, Qty qty) noexcept { book_.set_level(side, px, qty); }        // L2 feeds
    void on_level_delta(Side side, Price px, Qty delta) noexcept { book_.add(side, px, delta); }  // L3 feeds
    // Order-level events (trades) feed the trade-flow features. Optional: without it TFI stays zero.
    void on_market_event(const MarketEvent& e) noexcept {
        if (cfg_.signal.enabled) signal_.on_market_event(e);
        if (cfg_.quote.queue.tracks()) {
            if (e.type == MarketEventType::Submit) last_order_ref_ = std::max(last_order_ref_, e.order_id);
            bid_queue_.on_event(e);
            ask_queue_.on_event(e);
        }
    }

    void on_book_changed(Timestamp ts) noexcept {
        const BookTop top = book_.top();
        // Most messages change depth below the touch. If the top, our orders, our position and the
        // coefficients are all unchanged since the last decision, the decision would be identical.
        const bool same_top = top.bid == last_top_.bid && top.ask == last_top_.ask &&
                              top.bid_qty == last_top_.bid_qty && top.ask_qty == last_top_.ask_qty;
        if (same_top && !dirty_) [[likely]] return;
        last_top_ = top;
        dirty_ = false;
        const BookTop others = cfg_.book_includes_own_orders ? without_own(top) : top;
        fair_ = microprice(others);
        if (cfg_.signal.enabled && fair_.valid) {
            if (!same_top)
                signal_.on_book(ts, others, depth_n(book_, Side::Buy, others.bid, others.bid_qty, 3),
                                depth_n(book_, Side::Sell, others.ask, others.ask_qty, 3), cfg_.tick);
            alpha_ticks_ = signal_.ready() ? cfg_.signal.predict_ticks(signal_.values()) : 0.0;
            fair_.price = mid(others) + alpha_ticks_ * static_cast<double>(cfg_.tick.v);
        }
        if (fair_.valid) vol_.on_mid(mid(others), ts);
        // What the rest of the market says (cross-asset lead) and what the event overlay says (news bias):
        // both shift fair value, in ticks, on top of this book's own microprice.
        ext_alpha_used_ = ext_alpha_ticks_;
        const double pull_at = cfg_.external_alpha_pull_ticks;
        const double shift = (pull_at > 0.0 ? 0.0 : ext_alpha_ticks_) + bias_ticks_;
        if (fair_.valid) fair_.price += shift * static_cast<double>(cfg_.tick.v);
        if (risk_.kill_switch().tripped()) [[unlikely]] {
            pull_quotes(ts);  // an order still in flight when the switch tripped could not be cancelled then
            return;
        }
        if (!enabled_ || !feed_ok_) return;
        if (!fair_.valid || caution_ >= 2) { pull_quotes(ts); return; }
        const bool toxic = toxicity_.update(ts, mid(others));
        // Portfolio skew: lean against the book's net exposure, not only this name's inventory.
        const std::int64_t lim = cfg_.quote.max_position.v / 2;
        const Qty skew_pos{position_.shares().v + std::clamp(inventory_offset_, -lim, lim)};
        QuoteIntent want = quoter_.decide(fair_, others, skew_pos, coeffs_);
        if (inventory_offset_ != 0) {  // sizes still follow the real position
            const std::int64_t pos = position_.shares().v, q = cfg_.quote.quote_qty.v, lot = cfg_.risk.lot.v;
            if (want.bid.active()) want.bid.qty = Qty{std::max<std::int64_t>(0, std::min(q, cfg_.quote.max_position.v - pos)) / lot * lot};
            if (want.ask.active()) want.ask.qty = Qty{std::max<std::int64_t>(0, std::min(q, cfg_.quote.max_position.v + pos)) / lot * lot};
        }
        // Defensive use of the lead: it never moves a quote forward, it only takes away the side the leader
        // has just moved against, before the slower aggressors arrive.
        if (pull_at > 0.0) {
            if (ext_alpha_ticks_ <= -pull_at) want.bid = QuoteSide{};
            if (ext_alpha_ticks_ >= pull_at) want.ask = QuoteSide{};
        }
        if (caution_ == 1) [[unlikely]] {
            // Event caution: half size, one tick behind where we would normally be.
            const std::int64_t lot = cfg_.risk.lot.v;
            auto half = [&](Qty q) { return Qty{std::max(lot, q.v / 2 / lot * lot)}; };
            if (want.bid.active()) want.bid = QuoteSide{want.bid.price - cfg_.tick, half(want.bid.qty)};
            if (want.ask.active()) want.ask = QuoteSide{want.ask.price + cfg_.tick, half(want.ask.qty)};
        }
        if (toxic) [[unlikely]] {
            // Paused: stop adding risk, but keep working the side that reduces inventory so the
            // position isn't stranded for the whole cool-off.
            const std::int64_t pos = position_.shares().v;
            if (pos >= 0) want.bid = QuoteSide{};
            if (pos <= 0) want.ask = QuoteSide{};
        }
        // Queue value only refines the ordinary quote: a caution, a toxicity pause or a lead-based pull stands as is.
        if (cfg_.quote.queue.acts() && cfg_.quote.ladder_levels == 0 && caution_ == 0 && !toxic && pull_at <= 0.0) {
            const double reservation = quoter_.reservation(fair_, skew_pos, coeffs_);
            weigh_queue(bid_, bid_queue_, others, reservation, skew_pos, want.bid);
            weigh_queue(ask_, ask_queue_, others, reservation, skew_pos, want.ask);
        }
        if (cfg_.quote.ladder_levels > 0) {
            const Price gap{cfg_.quote.ladder_gap_ticks * cfg_.tick.v};
            // The ladder sits behind the primary quote, or behind the touch while the primary is pulled (R2, R5,
            // toxicity): it is protected by the level in front of it, and pulling it would throw away its priority.
            // Only the position limit stops it, through the pre-trade check that counts both orders.
            QuoteSide lb{}, la{};
            const Qty lq = cfg_.quote.quote_qty;
            if (want.bid.active()) lb = QuoteSide{want.bid.price - gap, want.bid.qty};
            else if (!others.bid.is_none() && position_.shares().v < cfg_.quote.max_position.v) lb = QuoteSide{others.bid - gap, lq};
            if (want.ask.active()) la = QuoteSide{want.ask.price + gap, want.ask.qty};
            else if (!others.ask.is_none() && -position_.shares().v < cfg_.quote.max_position.v) la = QuoteSide{others.ask + gap, lq};
            promote(bid_, bid2_, want.bid, lb);
            promote(ask_, ask2_, want.ask, la);
            work_side(bid_, ask_, want.bid, ts);
            work_side(ask_, bid_, want.ask, ts);
            work_side(bid2_, ask_, lb, ts);
            work_side(ask2_, bid_, la, ts);
        } else {
            work_side(bid_, ask_, want.bid, ts);
            work_side(ask_, bid_, want.ask, ts);
            if (bid2_.working()) send_cancel(bid2_, ts);  // the ladder was switched off at run time
            if (ask2_.working()) send_cancel(ask2_, ts);
        }
    }

    // ---- driving port: execution reports ---------------------------------------------
    void on(const ExecutionReport& r) noexcept {
        dirty_ = true;
        Order* o = find(r.id);
        if (o == nullptr) return;
        if (is_terminal(o->state) && r.type != ExecType::Fill) return;  // late report for a finished order
        switch (r.type) {
            case ExecType::Ack:
                // An order can trade before its acknowledgement is processed; the ack then changes nothing.
                if (o->state == OrderState::PendingNew) { apply(*o, OrderState::Live, r); track_join(*o); }
                break;
            case ExecType::Replaced: {
                // Same price and no larger: the venue keeps our place in the queue.
                const bool keeps_place = r.price == o->price && r.qty <= o->leaves;
                o->price = r.price;
                o->qty = r.qty;
                o->leaves = r.leaves;
                apply(*o, OrderState::Live, r);
                if (!keeps_place) track_join(*o);
                break;
            }
            case ExecType::Fill: {
                const bool taker = r.removed_liquidity;
                position_.on_fill(o->side, r.price, r.qty,
                                  (taker ? cfg_.fees.taker_fee_e4 : cfg_.fees.maker_fee_e4) + cfg_.fees.regulatory_e4(o->side, r.price));
                if (!taker) toxicity_.on_fill(r.ts, o->side, r.price, r.qty);
                if (!taker && cfg_.quote.queue.tracks()) { bid_queue_.on_own_fill(r.id); ask_queue_.on_own_fill(r.id); }
                o->filled = o->filled + r.qty;
                o->leaves = r.leaves;
                const OrderState next = r.leaves.v == 0 ? OrderState::Filled
                                        : (o->state == OrderState::PendingCancel || o->state == OrderState::PendingReplace)
                                            ? o->state
                                            : OrderState::PartiallyFilled;
                if (next != o->state) apply(*o, next, r);
                journal_.record({r.ts, JournalKind::Fill, o->side, static_cast<std::uint8_t>(taker), r.id, r.price, r.qty});
                check_loss_limit(r.ts);
                break;
            }
            case ExecType::Cancelled: apply(*o, OrderState::Cancelled, r); break;
            case ExecType::Rejected: apply(*o, OrderState::Rejected, r); break;
        }
    }

    // ---- driving port: timers (the warm path's recalibration, simulated in-process) -
    void on_timer(Timestamp) noexcept {
        coeffs_ = compute_coefficients(cfg_.quote, vol_.variance_per_second(), cfg_.tick);
        dirty_ = true;
    }

    // ---- driving port: operator control -----------------------------------------------
    void enable(bool on, Timestamp ts) noexcept {
        enabled_ = on;
        dirty_ = true;
        if (!on) pull_quotes(ts);
    }
    // Parameters published by the control plane. Applied between messages on the hot thread, so a decision
    // never sees half a change; the next book update re-quotes under the new policy.
    void set_quote_policy(const QuotePolicy& p, Timestamp ts) noexcept {
        cfg_.quote = p;
        quoter_ = Quoter(p);
        quoter_.set_tick(cfg_.tick);
        quoter_.set_fees(quote_fees());
        coeffs_ = compute_coefficients(cfg_.quote, vol_.variance_per_second(), cfg_.tick);
        dirty_ = true;
        journal_.record({ts, JournalKind::ParamsChanged, Side::Buy, 0, {}, {}, {}});
    }
    void set_risk_limits(const RiskLimits& l, Timestamp ts) noexcept {
        cfg_.risk = l;
        risk_.set_limits(l);
        dirty_ = true;
        journal_.record({ts, JournalKind::ParamsChanged, Side::Buy, 1, {}, {}, {}});
    }
    [[nodiscard]] const MarketMakerConfig& config() const noexcept { return cfg_; }
    // Only a person re-arms (the control plane enforces who); quoting resumes on the next book update.
    void rearm_kill_switch(Timestamp ts) noexcept {
        risk_.kill_switch().rearm();
        dirty_ = true;
        journal_.record({ts, JournalKind::KillSwitch, Side::Buy, 1, {}, {}, {}});
    }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    // Cross-asset lead, in ticks of this instrument (application/portfolio_coordinator.hpp computes it).
    // Returns true when it moved enough since the last decision that the quotes should be looked at again.
    bool set_external_alpha(double ticks) noexcept {
        ext_alpha_ticks_ = ticks;
        const double p = cfg_.external_alpha_pull_ticks;
        if (p > 0.0) {  // only a change of side matters
            auto zone = [p](double a) { return a <= -p ? -1 : a >= p ? 1 : 0; };
            if (zone(ticks) == zone(ext_alpha_used_)) return false;
        } else if (std::fabs(ticks - ext_alpha_used_) < cfg_.external_alpha_requote_ticks) return false;
        dirty_ = true;
        return true;
    }
    // Shares-equivalent of the rest of the portfolio's exposure, added to this name's inventory for skewing.
    void set_inventory_offset(std::int64_t shares) noexcept {
        if (shares == inventory_offset_) return;
        if (std::llabs(shares - inventory_offset_) >= cfg_.risk.lot.v) dirty_ = true;
        inventory_offset_ = shares;
    }
    // Event overlay from the information layer: 0 normal, 1 caution (half size, a tick back), 2 paused;
    // plus a small fair-value bias in ticks. It never touches the operator switch or the kill switch.
    void set_overlay(int caution, double bias_ticks, Timestamp ts) noexcept {
        caution = std::clamp(caution, 0, 2);
        bias_ticks = std::clamp(bias_ticks, -kMaxBiasTicks, kMaxBiasTicks);
        if (caution == caution_ && bias_ticks == bias_ticks_) return;
        caution_ = caution;
        bias_ticks_ = bias_ticks;
        dirty_ = true;
        journal_.record({ts, JournalKind::Overlay, Side::Buy, static_cast<std::uint8_t>(caution), {}, {}, {}});
        if (caution >= 2) pull_quotes(ts);
    }
    static constexpr double kMaxBiasTicks = 0.5;
    [[nodiscard]] int caution() const noexcept { return caution_; }
    [[nodiscard]] double bias_ticks() const noexcept { return bias_ticks_; }
    [[nodiscard]] double external_alpha_ticks() const noexcept { return ext_alpha_ticks_; }

    // Feed health (FeedGapDetected / recovered). While the feed has a hole the book is not the venue's book,
    // so nothing may rest on it: quotes are pulled and stay pulled until the gap is filled.
    void on_feed_state(bool healthy, Timestamp ts) noexcept {
        if (healthy == feed_ok_) return;
        feed_ok_ = healthy;
        dirty_ = true;
        journal_.record({ts, healthy ? JournalKind::FeedRecovered : JournalKind::FeedGap, Side::Buy, 0, {}, {}, {}});
        if (!healthy) pull_quotes(ts);
    }
    [[nodiscard]] bool feed_ok() const noexcept { return feed_ok_; }

    void trip_kill_switch(Timestamp ts) noexcept {
        risk_.kill_switch().trip();
        journal_.record({ts, JournalKind::KillSwitch, Side::Buy, 0, {}, {}, {}});
        pull_quotes(ts);
    }

    // Crash recovery, before trading: the books the journal proves, and the last order id used (ids never repeat).
    void restore(const Position& p, std::uint64_t last_order_id) noexcept {
        position_ = p;
        last_id_ = last_order_id;
        dirty_ = true;
    }

    // Cross the spread to get flat, e.g. before the close. Returns false if nothing to do.
    bool flatten(Timestamp ts) noexcept {
        pull_quotes(ts);
        const std::int64_t pos = position_.shares().v;
        if (pos == 0 || !flat_.free()) return false;
        const BookTop top = book_.top();
        if (!top.two_sided()) return false;
        const Side side = pos > 0 ? Side::Sell : Side::Buy;
        const Price limit = side == Side::Sell ? top.bid - cfg_.tick * 5 : top.ask + cfg_.tick * 5;
        const NewOrder o{next_id(), cfg_.instrument, side, limit, Qty{pos > 0 ? pos : -pos}, true};
        flat_ = Order{o.id, side, limit, o.qty, o.qty, {}, OrderState::Idle};
        (void)flat_.transition(OrderState::PendingNew);
        journal_.record({ts, JournalKind::OrderSent, side, 1, o.id, limit, o.qty});
        return gw_.send(o, ts);
    }

    // ---- queries ----------------------------------------------------------------------
    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }
    [[nodiscard]] const Position& position() const noexcept { return position_; }
    [[nodiscard]] const FairValue& fair() const noexcept { return fair_; }
    [[nodiscard]] const QuoteCoefficients& coefficients() const noexcept { return coeffs_; }
    [[nodiscard]] const Order& bid() const noexcept { return bid_; }
    [[nodiscard]] const Order& ask() const noexcept { return ask_; }
    [[nodiscard]] const Order& bid2() const noexcept { return bid2_; }
    [[nodiscard]] const Order& ask2() const noexcept { return ask2_; }
    [[nodiscard]] bool killed() const noexcept { return risk_.kill_switch().tripped(); }
    [[nodiscard]] std::int64_t risk_rejects() const noexcept { return risk_rejects_; }
    [[nodiscard]] std::int64_t throttled() const noexcept { return throttled_; }
    [[nodiscard]] std::int64_t orders_sent() const noexcept { return orders_sent_; }
    [[nodiscard]] std::int64_t cancels_sent() const noexcept { return cancels_sent_; }
    [[nodiscard]] std::int64_t replaces_sent() const noexcept { return replaces_sent_; }
    [[nodiscard]] double volatility_per_sec() const noexcept { return vol_.variance_per_second(); }
    [[nodiscard]] long toxicity_pauses() const noexcept { return toxicity_.pauses(); }
    [[nodiscard]] double alpha_ticks() const noexcept { return alpha_ticks_; }
    // Our own estimate of the shares in front of a working quote; -1 when it isn't tracked.
    [[nodiscard]] std::int64_t queue_ahead(Side side) const noexcept {
        const Order& o = side == Side::Buy ? bid_ : ask_;
        const QueueTracker& t = side == Side::Buy ? bid_queue_ : ask_queue_;
        return o.working() && t.tracks(o.id, o.price) ? std::min(t.ahead(), others_at(o)) : -1;
    }
    [[nodiscard]] std::int64_t queue_holds() const noexcept { return queue_holds_; }
    [[nodiscard]] std::int64_t queue_gated() const noexcept { return queue_gated_; }

private:
    [[nodiscard]] QuoteFees quote_fees() const noexcept {
        return QuoteFees{static_cast<double>(-cfg_.fees.maker_fee_e4), cfg_.fees.sec_fee_rate, cfg_.fees.taf_per_share_e4};
    }

    // Other traders' displayed size at our order's price.
    [[nodiscard]] std::int64_t others_at(const Order& o) const noexcept {
        const std::int64_t shown = book_.level(o.side, o.price).v;
        return cfg_.book_includes_own_orders ? std::max<std::int64_t>(0, shown - o.leaves.v) : shown;
    }

    void track_join(const Order& o) noexcept {
        if (!cfg_.quote.queue.tracks()) return;
        if (&o == &bid_) bid_queue_.on_joined(o.id, o.side, o.price, Qty{others_at(o)}, last_order_ref_);
        else if (&o == &ask_) ask_queue_.on_joined(o.id, o.side, o.price, Qty{others_at(o)}, last_order_ref_);
    }

    // Value per share of an order of ours at `px` with `ahead_here` shares in front of it at that price
    // (negative: at the back). Returns false when px is too far behind the touch to look at.
    bool quote_value(Side side, Price px, std::int64_t ahead_here, const BookTop& others, double reservation, Qty pos,
                     double& value) const noexcept {
        const std::int64_t tick = cfg_.tick.v;
        const Price touch = side == Side::Buy ? others.bid : others.ask;
        const std::int64_t behind = side == Side::Buy ? touch.v - px.v : px.v - touch.v;
        if (behind > cfg_.quote.queue.max_behind_ticks * tick) return false;
        const Order& own = side == Side::Buy ? bid_ : ask_;
        QueueView q;
        q.opposite = side == Side::Buy ? others.ask_qty.v : others.bid_qty.v;
        std::int64_t better = 0, here = 0;
        for (std::int64_t d = 0; d <= behind; d += tick) {
            const Price p = side == Side::Buy ? Price{touch.v - d} : Price{touch.v + d};
            const std::int64_t shown = d == 0 ? (side == Side::Buy ? others.bid_qty.v : others.ask_qty.v)
                                     : own.working() && own.price == p ? others_at(own) : book_.level(side, p).v;
            (p == px ? here : better) += shown;
        }
        q.total = better + here;
        q.ahead = better + (ahead_here < 0 ? here : std::min(ahead_here, here));
        const double gross = side == Side::Buy ? reservation - static_cast<double>(px.v) : static_cast<double>(px.v) - reservation;
        value = resting_value(q, gross, quoter_.net_fee(side, reservation, pos),
                              cfg_.quote.queue.adverse_ticks * static_cast<double>(tick));
        return true;
    }

    // Decide between holding the resting order, moving it to `want`, and not quoting the side at all.
    void weigh_queue(const Order& o, const QueueTracker& place, const BookTop& others, double reservation, Qty pos,
                     QuoteSide& want) noexcept {
        if (!want.active() || o.in_flight()) return;  // a side the rules pulled stays pulled
        const QueueValuePolicy& p = cfg_.quote.queue;
        const double tick = static_cast<double>(cfg_.tick.v);
        const bool known = o.working() && place.tracks(o.id, o.price);
        double v_want = 0.0;
        const bool have_want = quote_value(o.side, want.price, known && want.price == o.price ? place.ahead() : -1, others, reservation, pos, v_want);
        double v = v_want;
        bool have = have_want;
        if (p.hold && known && want.price != o.price && want.qty >= o.leaves) {
            const bool buy = o.side == Side::Buy;
            const bool leads = buy ? o.price > others.bid : o.price < others.ask;    // R1 forbids it
            const bool crosses = buy ? o.price >= others.ask : o.price <= others.bid;
            double v_hold = 0.0;
            if (!crosses && !(leads && cfg_.quote.join_only) &&
                quote_value(o.side, o.price, place.ahead(), others, reservation, pos, v_hold) &&
                v_hold > 0.0 && v_hold + p.hold_margin_ticks * tick >= (have_want ? v_want : 0.0)) {
                want.price = o.price;
                v = v_hold;
                have = true;
                ++queue_holds_;
            }
        }
        if (!p.gate || !have || v >= -p.max_loss_ticks * tick) return;
        // The side that reduces inventory is exempt: pulling it would strand the position.
        if (o.side == Side::Buy ? position_.shares().v < 0 : position_.shares().v > 0) return;
        want = QuoteSide{};
        ++queue_gated_;
    }

    // When the market moves onto our ladder order's price, that order becomes the primary quote (keeping its
    // queue priority), and the old primary becomes the ladder; and the other way round when it moves away.
    static void promote(Order& primary, Order& ladder, const QuoteSide& want_p, const QuoteSide& want_l) noexcept {
        if (primary.in_flight() || ladder.in_flight()) return;
        const bool p_at_p = primary.working() && want_p.active() && primary.price == want_p.price;
        const bool l_at_l = ladder.working() && want_l.active() && ladder.price == want_l.price;
        if (ladder.working() && want_p.active() && ladder.price == want_p.price && !p_at_p) std::swap(primary, ladder);
        else if (primary.working() && want_l.active() && primary.price == want_l.price && !l_at_l) std::swap(primary, ladder);
    }

    // Shares we could still buy (or sell) through our other working order on the same side: the position
    // check must assume every working order fills.
    [[nodiscard]] std::int64_t same_side_working(const Order& o) const noexcept {
        std::int64_t q = 0;
        for (const Order* x : {&bid_, &bid2_, &ask_, &ask2_})
            if (x != &o && x->side == o.side && x->working()) q += x->leaves.v;
        return o.side == Side::Buy ? q : -q;
    }

    void work_side(Order& o, const Order& opposite, const QuoteSide& want, Timestamp ts) noexcept {
        if (o.in_flight()) return;  // one message in flight per side keeps the state machine simple
        if (!want.active()) {
            if (o.working()) send_cancel(o, ts);
            return;
        }
        if (o.working()) {
            // Re-pricing sends the order to the back of the queue, so small target moves are ignored.
            const std::int64_t move = std::llabs((o.price - want.price).v) / cfg_.tick.v;
            if (move >= cfg_.quote.requote_ticks || want.qty < o.leaves) send_replace(o, opposite, want, ts);
            return;
        }
        if (o.free()) send_new(o, opposite, want, ts);
    }

    void send_new(Order& o, const Order& opposite, const QuoteSide& want, Timestamp ts) noexcept {
        const NewOrder n{next_id(), cfg_.instrument, o.side, want.price, want.qty, false};
        const RiskVerdict v = risk_.check(n, fair_.price, Qty{position_.shares().v + same_side_working(o)}, opposite, ts);
        if (v != RiskVerdict::Ok) { on_risk_reject(v, o.side, ts); return; }
        o.id = n.id; o.price = n.price; o.qty = n.qty; o.leaves = n.qty; o.filled = Qty{0};
        if (!o.transition(OrderState::PendingNew)) { invariant_breach(ts); return; }
        journal_.record({ts, JournalKind::OrderSent, o.side, 0, n.id, n.price, n.qty});
        ++orders_sent_;
        (void)gw_.send(n, ts);
    }

    void send_replace(Order& o, const Order& opposite, const QuoteSide& want, Timestamp ts) noexcept {
        const NewOrder n{o.id, cfg_.instrument, o.side, want.price, want.qty, false};
        const RiskVerdict v = risk_.check(n, fair_.price, Qty{position_.shares().v + same_side_working(o)}, opposite, ts);
        if (v != RiskVerdict::Ok) { on_risk_reject(v, o.side, ts); send_cancel(o, ts); return; }
        if (!o.transition(OrderState::PendingReplace)) { invariant_breach(ts); return; }
        o.pending_price = want.price;
        o.pending_qty = want.qty;
        journal_.record({ts, JournalKind::ReplaceSent, o.side, 0, o.id, want.price, want.qty});
        ++replaces_sent_;
        (void)gw_.replace(o.id, want.price, want.qty, ts);
    }

    void send_cancel(Order& o, Timestamp ts) noexcept {
        if (!o.working()) return;
        if (!o.transition(OrderState::PendingCancel)) { invariant_breach(ts); return; }
        risk_.charge_cancel(ts);
        journal_.record({ts, JournalKind::CancelSent, o.side, 0, o.id, o.price, o.leaves});
        ++cancels_sent_;
        (void)gw_.cancel(o.id, ts);
    }

    // Remove our own working orders from the top of book (live feeds show them).
    [[nodiscard]] BookTop without_own(BookTop t) const noexcept {
        auto strip = [&](Price& px, Qty& qty, const Order& own, Side side) {
            if (!own.working() || px.is_none() || own.price != px) return;
            qty = qty - own.leaves;
            if (qty.v > 0) return;
            const auto [np, nq] = book_.next_level(side, px);
            px = np;
            qty = nq;
        };
        strip(t.bid, t.bid_qty, bid_, Side::Buy);
        strip(t.bid, t.bid_qty, bid2_, Side::Buy);
        strip(t.ask, t.ask_qty, ask_, Side::Sell);
        strip(t.ask, t.ask_qty, ask2_, Side::Sell);
        return t;
    }

    void pull_quotes(Timestamp ts) noexcept {
        send_cancel(bid_, ts);
        send_cancel(ask_, ts);
        send_cancel(bid2_, ts);
        send_cancel(ask2_, ts);
    }

    void apply(Order& o, OrderState to, const ExecutionReport& r) noexcept {
        if (!o.transition(to)) { invariant_breach(r.ts, o.state, to, r.type); return; }
        const JournalKind k = to == OrderState::Cancelled ? JournalKind::Cancelled
                              : to == OrderState::Rejected ? JournalKind::Rejected
                              : r.type == ExecType::Replaced ? JournalKind::Replaced
                                                             : JournalKind::Ack;
        if (r.type != ExecType::Fill) journal_.record({r.ts, k, o.side, 0, o.id, r.price, r.qty});
    }

    void on_risk_reject(RiskVerdict v, Side side, Timestamp ts) noexcept {
        if (v == RiskVerdict::Throttle) {
            // Pacing, not a breach: the venue's message budget is used up for this second. Counted apart and
            // not journalled per attempt, so a busy second does not read as a storm of risk rejects.
            ++throttled_;
            dirty_ = true;  // retry on the next message once tokens refill
            return;
        }
        ++risk_rejects_;
        journal_.record({ts, JournalKind::RiskBreach, side, static_cast<std::uint8_t>(v), {}, {}, {}});
    }

    void check_loss_limit(Timestamp ts) noexcept {
        if (!fair_.valid) return;
        if (position_.net_pnl_usd(fair_.price) < -cfg_.max_loss_usd) trip_kill_switch(ts);
    }

    // An illegal state transition means our model of the venue is wrong: stop, and record exactly what happened.
    void invariant_breach(Timestamp ts, OrderState from = OrderState::Idle, OrderState to = OrderState::Idle,
                          ExecType cause = ExecType::Ack) noexcept {
        journal_.record({ts, JournalKind::RiskBreach, Side::Buy, static_cast<std::uint8_t>(200 + static_cast<int>(cause)), {},
                         Price{static_cast<std::int64_t>(from)}, Qty{static_cast<std::int64_t>(to)}});
        trip_kill_switch(ts);
    }

    Order* find(OrderId id) noexcept {
        if (bid_.id == id) return &bid_;
        if (ask_.id == id) return &ask_;
        if (bid2_.id == id) return &bid2_;
        if (ask2_.id == id) return &ask2_;
        if (flat_.id == id) return &flat_;
        return nullptr;
    }

    OrderId next_id() noexcept { return OrderId{++last_id_}; }

    MarketMakerConfig cfg_;
    Gw& gw_;
    [[maybe_unused]] const Clk& clock_;
    J& journal_;
    OrderBook book_;
    VolatilityEstimator vol_;
    Quoter quoter_;
    PreTradeRisk risk_;
    ToxicityMonitor toxicity_;
    SignalFeatures signal_;
    double alpha_ticks_{0.0};
    double ext_alpha_ticks_{0.0}, ext_alpha_used_{0.0}, bias_ticks_{0.0};
    std::int64_t inventory_offset_{0};
    int caution_{0};
    Position position_;
    QuoteCoefficients coeffs_{};
    FairValue fair_{};
    Order bid_{};
    Order ask_{};
    Order bid2_{};
    Order ask2_{};
    Order flat_{};
    QueueTracker bid_queue_{};
    QueueTracker ask_queue_{};
    std::uint64_t last_order_ref_{0};
    std::uint64_t last_id_{0};
    bool enabled_{true};
    bool feed_ok_{true};
    bool dirty_{true};
    BookTop last_top_{};
    std::int64_t risk_rejects_{0};
    std::int64_t throttled_{0};
    std::int64_t orders_sent_{0};
    std::int64_t cancels_sent_{0};
    std::int64_t replaces_sent_{0};
    std::int64_t queue_holds_{0};
    std::int64_t queue_gated_{0};
};

}  // namespace qa
