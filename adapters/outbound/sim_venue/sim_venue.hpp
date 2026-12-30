// Outbound adapter (and execution-report source) for replay: a simulated exchange.
// It sits behind the same OrderGateway port as a live OUCH session, so the market maker
// cannot tell it is in a backtest.
//
// Fill model (queue position, conservative):
//  - A new or re-priced order joins the back of its price level: queue_ahead = displayed size there.
//  - Visible executions at our price eat queue_ahead first; only the excess fills us.
//  - Executions or hidden executions at a worse price mean an aggressor walked through us: we fill.
//  - An incoming limit order on the other side that would cross our resting price fills us.
//  - Queue model (cfg.fifo_queue):
//      FIFO (default): order-level feeds tell us exactly which orders were ahead of us: those resting at our
//        price when we joined. Only their cancels and executions move us forward; an execution of an order
//        that joined after us means the real engine would have matched us first, so we fill.
//      Pro rata (legacy): cancels at our level shrink queue_ahead pro rata, executions eat queue_ahead first.
//  - Market impact (cfg.impact_half_life_s > 0): the history was recorded without us. When an aggressor's
//    shares fill us, the resting order they hit in the recording would, with us there, not have traded: it is
//    still in the queue. That displaced size is kept per price level, stands ahead of any order we place there
//    afterwards, absorbs later aggressors before they reach us, and fades with the given half-life (displaced
//    orders get cancelled like any others). It is gone once the market trades through the level.
//    With the default 0 our fills leave the recorded book untouched, which flatters a strategy that
//    rejoins the same level again and again.
//  - On-close orders (send_on_close) wait for the closing cross and trade at its official price. Assumptions: our
//    order does not move that price beyond close_slippage_ticks, we get at most close_participation of the shares
//    matched, and an order that arrives after the cutoff is rejected. No cross, no fill.
//  - Orders that are marketable on arrival take liquidity at book prices and pay the taker fee.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "domain/market_data/market_event.hpp"
#include "domain/market_data/order_book.hpp"
#include "domain/orders/order.hpp"

namespace qa {

struct SimVenueConfig {
    bool fifo_queue{true};
    // Results before 30 December 2026 were made with this on. It fills us from trades that never reached our price: an order
    // displayed at our price that traded at a better one (ITCH 'C'), a third of all fills. Only to reproduce them.
    bool legacy_fills{false};
    double impact_half_life_s{0.0};  // > 0 switches the displaced-liquidity impact model on
    std::int64_t order_latency_ns{50 * kNsPerUs};   // decision -> order live at the venue (incl. feed delay)
    std::int64_t report_latency_ns{25 * kNsPerUs};  // venue -> our execution-report handler
    Price tick{100};
    std::int64_t close_cutoff_ns{(15 * 3600 + 55 * 60) * kNsPerSec};  // Nasdaq: market-on-close entry until 15:55
    double close_participation{0.10};
    double close_slippage_ticks{0.0};  // charged against us on every auction share
};

// Why a simulated fill happened: replay diagnostics only, never seen by the market maker.
enum class FillReason : std::uint8_t { QueueReached, TradeThrough, HiddenThrough, CrossingSubmit, TookLiquidity, Auction };

struct FillDiagnostic {
    OrderId id;
    FillReason reason;
    double imbalance_before;  // (bidQty - askQty) / (bidQty + askQty) at the touch, before the event
    std::int32_t ticks_from_touch;  // our price vs our side's best, before the event (0 = at the touch)
    double level_others;            // other traders' displayed size at our price, before the event
    double queue_ahead;             // our estimated queue position, before the event
    std::int32_t spread_ticks;
};

class SimVenue {
public:
    explicit SimVenue(SimVenueConfig cfg) : cfg_(cfg), book_(cfg.tick) {
        requests_.reserve(1 << 16);
        if (cfg_.fifo_queue) seq_of_.reserve(1 << 20);
        reports_.reserve(1 << 16);
    }

    // ---- OrderGateway port --------------------------------------------------------------
    bool send(const NewOrder& o, Timestamp t) noexcept {
        requests_.push_back(Request{t + cfg_.order_latency_ns, RequestKind::New, o});
        return true;
    }
    bool cancel(OrderId id, Timestamp t) noexcept {
        requests_.push_back(Request{t + cfg_.order_latency_ns, RequestKind::Cancel, NewOrder{id, {}, {}, {}, {}, false}});
        return true;
    }
    bool replace(OrderId id, Price px, Qty q, Timestamp t) noexcept {
        requests_.push_back(Request{t + cfg_.order_latency_ns, RequestKind::Replace, NewOrder{id, {}, {}, px, q, false}});
        return true;
    }

    // Market-on-close. The order cannot be cancelled: Nasdaq refuses cancels in the last ten minutes.
    bool send_on_close(const NewOrder& o, Timestamp t) noexcept {
        requests_.push_back(Request{t + cfg_.order_latency_ns, RequestKind::Close, o});
        return true;
    }

    // ---- venue-side driving, called by the replay driver --------------------------------
    // Process every request that has reached the venue by `now`, against the current book.
    void advance_to(Timestamp now) noexcept {
        while (req_head_ < requests_.size() && requests_[req_head_].arrive <= now) {
            handle(requests_[req_head_]);
            ++req_head_;
        }
        if (req_head_ == requests_.size()) { requests_.clear(); req_head_ = 0; }
    }

    // An auction print. Fills waiting on-close orders in the order they came, then cancels what is left of them.
    void on_cross(const AuctionCross& c) noexcept {
        if (c.type != 'C' || on_close_.empty()) return;
        std::int64_t room = static_cast<std::int64_t>(static_cast<double>(c.shares.v) * std::clamp(cfg_.close_participation, 0.0, 1.0));
        for (auto& r : on_close_) {
            const Qty q{std::min(room, r.leaves.v)};
            const auto slip = std::llround(cfg_.close_slippage_ticks * static_cast<double>(cfg_.tick.v));
            fill(r, q, Price{c.price.v + sign(r.side) * slip}, c.ts, false, FillReason::Auction);
            room -= q.v;
            if (r.leaves.v > 0) report(c.ts, r.id, ExecType::Cancelled, r.side, r.price, r.leaves, Qty{0});
        }
        on_close_.clear();
    }

    // A market event, seen before the book reflects it.
    void on_event(const MarketEvent& e) noexcept {
        using EventType = MarketEventType;
        for (auto& r : resting_) {
            if (!r.alive) continue;
            r.queue_ahead_before = r.queue_ahead;
            const bool same_side = r.side == e.side;
            const bool better = r.side == Side::Buy ? r.price > e.price : r.price < e.price;
            switch (e.type) {
                case EventType::Execute:
                    if (!same_side) break;
                    if (!cfg_.legacy_fills && beyond(r, e.trade_price())) {  // it traded before the price got to us
                        if (r.price == e.price && joined_before(e.order_id, r)) r.queue_ahead = std::max(0.0, r.queue_ahead - static_cast<double>(e.qty.v));
                        break;
                    }
                    if (r.price == e.price && cfg_.fifo_queue) {
                        if (joined_before(e.order_id, r)) {
                            // Ahead of us. Any excess over our estimate of the queue ahead (only possible if the
                            // estimate was off, e.g. orders from before the replay) reached us.
                            const double excess = static_cast<double>(e.qty.v) - r.queue_ahead;
                            r.queue_ahead = std::max(0.0, -excess);
                            if (excess > 0.0) fill(r, Qty{std::min(static_cast<std::int64_t>(excess), r.leaves.v)}, r.price, e.ts, false, FillReason::QueueReached);
                        } else {
                            // Behind us in the queue: the aggressor would have reached us first. With the impact
                            // model, size we displaced earlier at this level stands ahead of this order and absorbs first.
                            std::int64_t avail = e.qty.v;
                            if (r.phantom_ahead > 0.0) {
                                Phantom* ph = phantom_at(r.side, r.price, e.ts);
                                const double take = ph == nullptr ? 0.0 : std::min({static_cast<double>(avail), r.phantom_ahead, ph->qty});
                                if (ph == nullptr) r.phantom_ahead = 0.0;
                                else { r.phantom_ahead -= take; ph->qty -= take; avail -= std::llround(take); }
                            }
                            const Qty q{std::min(avail, r.leaves.v)};
                            if (q.v > 0) {
                                fill(r, q, r.price, e.ts, false, FillReason::QueueReached);
                                displace(r.side, r.price, q, e.ts);
                            }
                        }
                    } else if (r.price == e.price) {
                        const double before = r.queue_ahead;
                        r.queue_ahead -= static_cast<double>(e.qty.v);
                        if (r.queue_ahead < 0.0) {
                            const std::int64_t through = before > 0.0 ? static_cast<std::int64_t>(-r.queue_ahead) : e.qty.v;
                            r.queue_ahead = 0.0;
                            fill(r, Qty{std::min(through, r.leaves.v)}, r.price, e.ts, false, FillReason::QueueReached);
                        }
                    } else if (better) {
                        fill(r, Qty{std::min(e.qty.v, r.leaves.v)}, r.price, e.ts, false, FillReason::TradeThrough);
                    }
                    break;
                case EventType::ExecuteHidden:
                    // The message does not say which side was hidden (it always says buy), and it does not matter: a trade at a
                    // worse price than ours passed us, and at our price a displayed order goes before a hidden one.
                    if (cfg_.legacy_fills ? same_side && better : !beyond(r, e.price) && (e.price != r.price || book_.level(r.side, r.price).v == 0))
                        fill(r, Qty{std::min(e.qty.v, r.leaves.v)}, r.price, e.ts, false, FillReason::HiddenThrough);
                    break;
                case EventType::PartialCancel:
                case EventType::Delete:
                    if (same_side && r.price == e.price && r.queue_ahead > 0.0 && cfg_.fifo_queue) {
                        if (joined_before(e.order_id, r)) r.queue_ahead = std::max(0.0, r.queue_ahead - static_cast<double>(e.qty.v));
                    } else if (same_side && r.price == e.price && r.queue_ahead > 0.0) {
                        const double level = static_cast<double>(book_.level(e.side, e.price).v);
                        if (level > 0.0) r.queue_ahead = std::max(0.0, r.queue_ahead - static_cast<double>(e.qty.v) * (r.queue_ahead / level));
                    }
                    break;
                case EventType::Submit:
                    // An incoming order on the other side priced through our quote would have traded with us.
                    if (!same_side && (r.side == Side::Buy ? e.price <= r.price : e.price >= r.price))
                        fill(r, Qty{std::min(e.qty.v, r.leaves.v)}, r.price, e.ts, false, FillReason::CrossingSubmit);
                    break;
                default: break;
            }
        }
        std::erase_if(resting_, [](const Resting& r) { return !r.alive; });
        // A trade at a worse price means the market went through every better level: nothing displaced is left there.
        if (e.type == EventType::Execute && !phantom_.empty())
            {
            const Price at = cfg_.legacy_fills ? e.price : e.trade_price();
            std::erase_if(phantom_, [&](const Phantom& p) { return p.side == e.side && (p.side == Side::Buy ? p.price > at : p.price < at); });
        }
        if (cfg_.fifo_queue) {
            if (e.type == EventType::Submit) seq_of_[e.order_id] = ++seq_;
            else if (e.type == EventType::Delete) seq_of_.erase(e.order_id);
        }
    }

    // Deliver reports due by `until` to a handler taking const ExecutionReport&.
    template <class F>
    void deliver(Timestamp until, F&& handler) {
        while (rep_head_ < reports_.size() && reports_[rep_head_].ts <= until) {
            const ExecutionReport r = reports_[rep_head_];
            ++rep_head_;
            handler(r);
        }
        if (rep_head_ == reports_.size()) { reports_.clear(); rep_head_ = 0; }
    }

    // The driver mirrors the historical book here (venue view at venue time).
    void on_level(Side s, Price p, Qty q) noexcept { book_.set_level(s, p, q); }
    void on_level_delta(Side s, Price p, Qty d) noexcept { book_.add(s, p, d); }
    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }
    [[nodiscard]] std::size_t resting() const noexcept { return resting_.size(); }
    // The simulator's own queue position of an order, -1 if it isn't resting. For tests and research only, to score
    // the market maker's estimate: a live venue never tells, so nothing on the trading path may call it.
    [[nodiscard]] double true_queue_ahead(OrderId id) const noexcept {
        for (const auto& r : resting_) if (r.alive && r.id == id) return r.queue_ahead;
        return -1.0;
    }
    void enable_diagnostics(bool on) noexcept { diagnostics_on_ = on; }
    [[nodiscard]] const std::vector<FillDiagnostic>& diagnostics() const noexcept { return diagnostics_; }

private:
    enum class RequestKind : std::uint8_t { New, Cancel, Replace, Close };
    struct Request {
        Timestamp arrive;
        RequestKind kind;
        NewOrder o;
    };
    struct Resting {
        OrderId id;
        Side side;
        Price price;
        Qty leaves;
        double queue_ahead;
        bool alive;
        double queue_ahead_before{0.0};  // diagnostics: queue position before the current event
        std::uint64_t join_seq{0};       // FIFO: every market order submitted up to now is ahead of us
        double phantom_ahead{0.0};       // impact model: displaced size ahead of this order
    };
    // Better for a taker than our order: whoever traded there did not need us.
    static bool beyond(const Resting& r, Price at) noexcept { return r.side == Side::Buy ? at > r.price : at < r.price; }
    struct Phantom { Side side; Price price; double qty; std::int64_t ts; };

    // Displaced size at a level now, after decay; nullptr when there is none.
    Phantom* phantom_at(Side side, Price px, Timestamp now) noexcept {
        for (auto& p : phantom_) {
            if (p.side != side || p.price != px) continue;
            p.qty *= std::exp2(-static_cast<double>(now.ns - p.ts) / (cfg_.impact_half_life_s * 1e9));
            p.ts = now.ns;
            if (p.qty < 1.0) { p = phantom_.back(); phantom_.pop_back(); return nullptr; }
            return &p;
        }
        return nullptr;
    }
    void displace(Side side, Price px, Qty q, Timestamp now) noexcept {
        if (cfg_.impact_half_life_s <= 0.0) return;
        if (Phantom* p = phantom_at(side, px, now)) { p->qty += static_cast<double>(q.v); return; }
        phantom_.push_back(Phantom{side, px, static_cast<double>(q.v), now.ns});
    }
    double phantom_qty(Side side, Price px, Timestamp now) noexcept {
        if (phantom_.empty()) return 0.0;
        const Phantom* p = phantom_at(side, px, now);
        return p == nullptr ? 0.0 : p->qty;
    }

    // FIFO: was this market order resting (or submitted) before we joined the queue?
    [[nodiscard]] bool joined_before(std::uint64_t order_id, const Resting& r) const noexcept {
        const auto it = seq_of_.find(order_id);
        return it == seq_of_.end() || it->second <= r.join_seq;  // unknown = from before the replay began
    }

    void handle(const Request& q) noexcept {
        switch (q.kind) {
            case RequestKind::New: {
                // Like OUCH: Accepted first, then any immediate executions, then the IOC remainder's cancel.
                Resting r{q.o.id, q.o.side, q.o.price, q.o.qty, 0.0, true};
                report(q.arrive, r.id, ExecType::Ack, r.side, r.price, r.leaves, r.leaves);
                take_if_marketable(r, q.arrive);
                if (q.o.immediate_or_cancel) {
                    if (r.leaves.v > 0) report(q.arrive, r.id, ExecType::Cancelled, r.side, r.price, r.leaves, Qty{0});
                    return;
                }
                if (r.leaves.v == 0) return;
                r.queue_ahead = static_cast<double>(book_.level(r.side, r.price).v);
                r.join_seq = seq_;
                r.phantom_ahead = phantom_qty(r.side, r.price, q.arrive);
                resting_.push_back(r);
                return;
            }
            case RequestKind::Close: {
                const bool late = q.arrive.ns >= cfg_.close_cutoff_ns;
                report(q.arrive, q.o.id, late ? ExecType::Rejected : ExecType::Ack, q.o.side, q.o.price, q.o.qty, late ? Qty{0} : q.o.qty);
                if (!late) on_close_.push_back(Resting{q.o.id, q.o.side, q.o.price, q.o.qty, 0.0, true});
                return;
            }
            case RequestKind::Cancel: {
                Resting* r = find(q.o.id);
                if (r == nullptr) return;  // already filled: the fill report tells the story
                r->alive = false;
                report(q.arrive, r->id, ExecType::Cancelled, r->side, r->price, r->leaves, Qty{0});
                std::erase_if(resting_, [](const Resting& x) { return !x.alive; });
                return;
            }
            case RequestKind::Replace: {
                Resting* r = find(q.o.id);
                if (r == nullptr) { report(q.arrive, q.o.id, ExecType::Rejected, Side::Buy, q.o.price, q.o.qty, Qty{0}); return; }
                const bool keeps_priority = q.o.price == r->price && q.o.qty <= r->leaves;
                r->price = q.o.price;
                r->leaves = q.o.qty;
                report(q.arrive, r->id, ExecType::Replaced, r->side, r->price, r->leaves, r->leaves);  // confirm, then execute
                if (!keeps_priority) {
                    take_if_marketable(*r, q.arrive);
                    r->queue_ahead = static_cast<double>(book_.level(r->side, r->price).v);
                    r->join_seq = seq_;
                    r->phantom_ahead = phantom_qty(r->side, r->price, q.arrive);
                }
                if (r->leaves.v == 0) r->alive = false;
                std::erase_if(resting_, [](const Resting& x) { return !x.alive; });
                return;
            }
        }
    }

    // Walk the opposite side from the touch up to our limit, taking displayed size.
    void take_if_marketable(Resting& r, Timestamp ts) noexcept {
        const Side opp = opposite(r.side);
        const BookTop t = book_.top();
        Price px = r.side == Side::Buy ? t.ask : t.bid;
        if (px.is_none()) return;
        const Price step = r.side == Side::Buy ? cfg_.tick : Price{-cfg_.tick.v};
        for (int guard = 0; guard < 256 && r.leaves.v > 0; ++guard, px = px + step) {
            if (r.side == Side::Buy ? px > r.price : px < r.price) return;
            const Qty avail = book_.level(opp, px);
            if (avail.v > 0) fill(r, Qty{std::min(avail.v, r.leaves.v)}, px, ts, true, FillReason::TookLiquidity);
        }
    }

    void fill(Resting& r, Qty q, Price px, Timestamp ts, bool taker, FillReason why) noexcept {
        if (q.v <= 0) return;
        if (diagnostics_on_) {
            const BookTop t = book_.top();
            const double qb = static_cast<double>(t.bid_qty.v), qa = static_cast<double>(t.ask_qty.v);
            const Price best = r.side == Side::Buy ? t.bid : t.ask;
            const std::int32_t away = best.is_none() ? 0 : static_cast<std::int32_t>(
                (r.side == Side::Buy ? (best - r.price).v : (r.price - best).v) / cfg_.tick.v);
            const std::int32_t spread = t.two_sided() ? static_cast<std::int32_t>((t.ask - t.bid).v / cfg_.tick.v) : 0;
            diagnostics_.push_back(FillDiagnostic{r.id, why, qb + qa > 0 ? (qb - qa) / (qb + qa) : 0.0, away,
                                                  static_cast<double>(book_.level(r.side, r.price).v), r.queue_ahead_before, spread});
        }
        r.leaves = r.leaves - q;
        if (r.leaves.v == 0) r.alive = false;
        report(ts, r.id, ExecType::Fill, r.side, px, q, r.leaves, taker);
    }

    void report(Timestamp venue_ts, OrderId id, ExecType type, Side side, Price px, Qty q, Qty leaves,
                bool taker = false) noexcept {
        reports_.push_back(ExecutionReport{venue_ts + cfg_.report_latency_ns, id, type, side, px, q, leaves, taker});
    }

    Resting* find(OrderId id) noexcept {
        for (auto& r : resting_) if (r.alive && r.id == id) return &r;
        return nullptr;
    }

    SimVenueConfig cfg_;
    OrderBook book_;
    std::vector<Request> requests_;
    std::size_t req_head_{0};
    std::vector<ExecutionReport> reports_;
    std::size_t rep_head_{0};
    std::vector<Resting> resting_;
    std::vector<Resting> on_close_;
    std::unordered_map<std::uint64_t, std::uint64_t> seq_of_;  // FIFO: market order id -> arrival sequence
    std::uint64_t seq_{0};
    std::vector<Phantom> phantom_;
    bool diagnostics_on_{false};
    std::vector<FillDiagnostic> diagnostics_;
};

}  // namespace qa
