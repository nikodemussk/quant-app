// Composition root for replay: wires the market maker to the simulated venue and a LOBSTER day,
// runs the session, and computes the performance metrics.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "adapters/inbound/lobster/lobster.hpp"
#include "adapters/outbound/journal/journal.hpp"
#include "adapters/outbound/sim_venue/sim_venue.hpp"
#include "application/market_maker.hpp"
#include "platform/clock.hpp"

namespace qa {

struct SessionTimes {
    std::int64_t start_quoting_ns{(9 * 3600 + 31 * 60) * kNsPerSec};  // 09:31, after the open settles
    std::int64_t stop_quoting_ns{(15 * 3600 + 59 * 60) * kNsPerSec};  // 15:59
    std::int64_t flatten_ns{(15 * 3600 + 59 * 60 + 30) * kNsPerSec};  // 15:59:30, cross to flat
    // The scheduled flatten while the kill switch is tripped. true: it still crosses the spread (the backtest, as
    // always). false: a killed engine sends nothing on a schedule; the position waits for an operator's flatten, or
    // for a re-arm before the close, after which the schedule catches up.
    bool flatten_when_killed{true};
    std::int64_t close_ns{16 * 3600 * kNsPerSec};
    // Closing-auction unwind: at this time commit the position to the closing cross (0 = off). The commitment is at
    // most `auction_participation` of the auction size expected from the day's volume so far; the rest is flattened
    // at flatten_ns as usual.
    std::int64_t auction_send_ns{0};
    double auction_participation{0.10};
    double auction_volume_fraction{0.05};
};

struct BacktestConfig {
    MarketMakerConfig mm = [] { MarketMakerConfig c; c.book_includes_own_orders = false; return c; }();
    SimVenueConfig venue;
    SessionTimes session;
    std::int64_t timer_period_ns{kNsPerSec};
};

struct FillRecord {
    Timestamp ts;
    Side side;
    Price price;
    Qty qty;
    bool taker;
    std::uint8_t reason{0};       // FillReason (replay diagnostics)
    float imbalance_before{0};
    std::int16_t ticks_from_touch{0};
    float level_others{0}, queue_ahead{0}, alpha_ticks{0};
    std::int16_t spread_ticks{0};
};

struct PathPoint {
    Timestamp ts;
    double net_pnl_usd;
    std::int64_t position;
    double mid_usd;
};

struct BacktestResult {
    // trading
    double gross_pnl_usd{0}, fees_usd{0}, net_pnl_usd{0};
    double net_pnl_no_rebate_usd{0};
    std::int64_t final_position{0}, max_abs_position{0};
    double avg_abs_position{0};
    std::int64_t fills{0}, maker_shares{0}, taker_shares{0};
    std::int64_t orders{0}, replaces{0}, cancels{0}, risk_rejects{0};
    bool kill_switch{false};
    double quoted_two_sided_pct{0};
    double spread_capture_per_share{0};               // USD: (mid at fill - fill price) x side
    double markout_1s{0}, markout_10s{0}, markout_60s{0};  // USD per share, side-signed
    double max_drawdown_usd{0};
    double pnl_per_min_mean{0}, pnl_per_min_std{0};
    // market context
    std::size_t events{0};
    double open_usd{0}, close_usd{0}, high_usd{0}, low_usd{0};
    double avg_spread_ticks{0};
    std::int64_t market_volume{0};
    // series
    std::vector<FillRecord> fill_log;
    std::vector<PathPoint> path;
    std::vector<double> minute_pnl;
};

using ReplayMarketMaker = MarketMaker<SimVenue, SimClock, MemoryJournal>;

namespace detail {



inline double mid_at(const std::vector<std::int64_t>& ts, const std::vector<double>& mids, std::int64_t t) {
    auto it = std::upper_bound(ts.begin(), ts.end(), t);
    if (it == ts.begin()) return mids.front();
    return mids[static_cast<std::size_t>(std::distance(ts.begin(), it) - 1)];
}

}  // namespace detail

// One simulated trading session: market maker + simulated venue + statistics.
// Feed adapters drive it through on_event / on_level / on_message_end, so LOBSTER and ITCH
// replays share every line of the trading and measurement logic.
class ReplaySession {
public:
    explicit ReplaySession(const BacktestConfig& cfg)
        : cfg_(cfg), venue_(cfg.venue), journal_(1 << 16), mm_(cfg.mm, venue_, clock_, journal_) {
        mm_.enable(false, Timestamp{0});
        venue_.enable_diagnostics(true);
        mid_ts_.reserve(1 << 18);
        mid_px_.reserve(1 << 18);
    }
    ReplaySession(const ReplaySession&) = delete;
    ReplaySession& operator=(const ReplaySession&) = delete;

    void on_feed_state(bool healthy, Timestamp ts) noexcept {
        venue_.advance_to(ts);
        mm_.on_feed_state(healthy, ts);
    }
    [[nodiscard]] const OrderBook& book() const noexcept { return mm_.book(); }
    [[nodiscard]] const auto& market_maker() const noexcept { return mm_; }
    [[nodiscard]] auto& market_maker() noexcept { return mm_; }
    // Operator switch (control plane): quoting needs it on as well as being inside the session.
    void set_operator_enabled(bool on, Timestamp ts) noexcept {
        operator_on_ = on;
        mm_.enable(on && started_ && !stopped_ && !halted_, ts);
    }
    [[nodiscard]] bool operator_enabled() const noexcept { return operator_on_; }
    [[nodiscard]] bool in_session() const noexcept { return started_ && !stopped_ && !halted_; }
    [[nodiscard]] bool session_over() const noexcept { return stopped_; }
    [[nodiscard]] const std::vector<FillRecord>& fill_log() const noexcept { return res_.fill_log; }
    // Moves the simulated venue to `ts` and delivers what is due, so a quiet symbol still gets its acks
    // (for example the cancels a kill switch sent) while other symbols' messages advance the clock.
    // The market maker re-decides now although this book did not change (a cross-asset input moved).
    void on_external(Timestamp ts) noexcept {
        pump(ts);
        mm_.on_book_changed(ts);
    }
    void pump(Timestamp ts) noexcept {
        venue_.advance_to(ts);
        venue_.deliver(ts, [this](const ExecutionReport& r) { on_report(r); });
    }
    [[nodiscard]] const MemoryJournal& journal() const noexcept { return journal_; }

    // The event, before the book reflects it.
    void on_event(const MarketEvent& e) noexcept {
        const std::int64_t t = e.ts.ns;
        if (last_t_ != 0 && started_ && !stopped_ && t > last_t_) {
            const double dt = static_cast<double>(t - last_t_) * 1e-9;
            const BookTop top = mm_.book().top();
            if (top.two_sided() && !top.crossed())
                spread_time_sum_ += dt * static_cast<double>((top.ask - top.bid).v) / static_cast<double>(cfg_.mm.tick.v);
            quoting_time_ += dt;
            if (mm_.bid().working() && mm_.ask().working()) two_sided_time_ += dt;
            abs_pos_time_ += dt * static_cast<double>(std::llabs(mm_.position().shares().v));
        }
        last_t_ = t;
        ++events_;
        venue_.advance_to(e.ts);
        venue_.on_event(e);
        mm_.on_market_event(e);
        if (e.type == MarketEventType::Execute || e.type == MarketEventType::ExecuteHidden) res_.market_volume += e.qty.v;
        if (e.type == MarketEventType::Halt && !halted_) { halted_ = true; mm_.enable(false, e.ts); }
    }

    void on_cross(const AuctionCross& c) noexcept {
        if (cfg_.session.auction_send_ns <= 0) return;  // off: a cross must not even advance the clock
        venue_.advance_to(c.ts);
        venue_.on_cross(c);
        venue_.deliver(c.ts + cfg_.venue.report_latency_ns, [this](const ExecutionReport& r) { on_report(r); });
    }

    void on_level(Side s, Price p, Qty q) noexcept {
        venue_.on_level(s, p, q);
        mm_.on_level(s, p, q);
    }
    void on_level_delta(Side s, Price p, Qty d) noexcept {
        venue_.on_level_delta(s, p, d);
        mm_.on_level_delta(s, p, d);
    }

    void on_message_end(Timestamp ts) noexcept {
        const std::int64_t t = ts.ns;
        venue_.deliver(ts, [this](const ExecutionReport& r) { on_report(r); });
        clock_.t = ts;
        if (!started_ && t >= cfg_.session.start_quoting_ns && !halted_) { started_ = true; mm_.enable(operator_on_, ts); }
        if (!stopped_ && t >= cfg_.session.stop_quoting_ns) { stopped_ = true; mm_.enable(false, ts); }
        if (cfg_.session.auction_send_ns > 0 && !auction_done_ && t >= cfg_.session.auction_send_ns) {
            auction_done_ = true;
            const double expected = cfg_.session.auction_volume_fraction * static_cast<double>(res_.market_volume);
            if (!stopped_) (void)mm_.send_on_close(static_cast<std::int64_t>(cfg_.session.auction_participation * expected), ts);
        }
        if (!flattened_ && t >= cfg_.session.flatten_ns) {
            // Never after hours on a schedule. A kill takes a flatten back; it starts again if a killed engine may, or
            // once re-armed.
            if (t >= cfg_.session.close_ns && (mm_.killed() || mm_.flattening()) && !cfg_.session.flatten_when_killed) { mm_.stop_flattening(); flattened_ = true; }
            else if (mm_.flattening()) {}
            else if (flatten_kills_ == mm_.kills()) flattened_ = true;
            else if (cfg_.session.flatten_when_killed || !mm_.killed()) { flatten_kills_ = mm_.kills(); mm_.flatten(ts); }
        }
        if (t >= next_timer_) {
            mm_.on_timer(ts);
            next_timer_ = t + cfg_.timer_period_ns;
            if (mm_.fair().valid && t >= cfg_.session.start_quoting_ns - 60 * kNsPerSec)
                res_.path.push_back(PathPoint{ts, mm_.position().net_pnl_usd(mm_.fair().price), mm_.position().shares().v,
                                              mm_.fair().price / 10'000.0});
        }
        mm_.on_book_changed(ts);
        const BookTop top = mm_.book().top();
        if (top.two_sided() && !top.crossed() && t >= cfg_.session.start_quoting_ns - 60 * kNsPerSec &&
            t <= cfg_.session.flatten_ns + 600 * kNsPerSec) {
            const double m = mid(top);
            if (mid_ts_.empty() || mid_px_.back() != m) { mid_ts_.push_back(t); mid_px_.push_back(m); }
            if (res_.open_usd == 0) res_.open_usd = m / 10'000.0;
            res_.close_usd = m / 10'000.0;
            high_ = std::max(high_, m);
            low_ = std::min(low_, m);
        }
        res_.max_abs_position = std::max<std::int64_t>(res_.max_abs_position, std::llabs(mm_.position().shares().v));
    }

    BacktestResult finish(Timestamp end) {
        for (int i = 0; i < 3; ++i) {  // a flatten sends its order when the cancels are confirmed
            venue_.advance_to(end);
            venue_.deliver(end, [this](const ExecutionReport& r) { on_report(r); });
        }
        compute_metrics();
        return std::move(res_);
    }

private:
    void on_report(const ExecutionReport& r) noexcept {
        mm_.on(r);
        if (r.type == ExecType::Fill) {
            FillRecord f{r.ts, r.side, r.price, r.qty, r.removed_liquidity};
            const auto& d = venue_.diagnostics();
            if (diag_next_ < d.size()) {  // fills are reported in the order the venue made them
                f.reason = static_cast<std::uint8_t>(d[diag_next_].reason);
                f.imbalance_before = static_cast<float>(d[diag_next_].imbalance_before);
                f.ticks_from_touch = static_cast<std::int16_t>(d[diag_next_].ticks_from_touch);
                f.level_others = static_cast<float>(d[diag_next_].level_others);
                f.queue_ahead = static_cast<float>(d[diag_next_].queue_ahead);
                f.spread_ticks = static_cast<std::int16_t>(d[diag_next_].spread_ticks);
                ++diag_next_;
            }
            f.alpha_ticks = static_cast<float>(mm_.alpha_ticks());  // the MM's view when the report arrives
            res_.fill_log.push_back(f);
        }
    }

    void compute_metrics() {
        BacktestResult& res = res_;
        res.events = events_;
        res.high_usd = high_ / 10'000.0;
        res.low_usd = low_ < 1e299 ? low_ / 10'000.0 : 0.0;
        res.avg_spread_ticks = quoting_time_ > 0 ? spread_time_sum_ / quoting_time_ : 0;
        res.quoted_two_sided_pct = quoting_time_ > 0 ? 100.0 * two_sided_time_ / quoting_time_ : 0;
        res.avg_abs_position = quoting_time_ > 0 ? abs_pos_time_ / quoting_time_ : 0;

        const double mark = mid_px_.empty() ? 0.0 : mid_px_.back();
        res.gross_pnl_usd = mm_.position().gross_pnl_usd(mark);
        res.fees_usd = mm_.position().fees_usd();
        res.net_pnl_usd = mm_.position().net_pnl_usd(mark);
        res.final_position = mm_.position().shares().v;
        res.fills = mm_.position().fills();
        res.orders = mm_.orders_sent();
        res.replaces = mm_.replaces_sent();
        res.cancels = mm_.cancels_sent();
        res.risk_rejects = mm_.risk_rejects();
        res.kill_switch = mm_.killed();

        double cap = 0, m1 = 0, m10 = 0, m60 = 0;
        std::int64_t taker_fee_shares = 0;
        for (const auto& f : res.fill_log) {
            const double s = sign(f.side), q = static_cast<double>(f.qty.v), px = static_cast<double>(f.price.v);
            (f.taker ? res.taker_shares : res.maker_shares) += f.qty.v;
            if (f.taker) taker_fee_shares += f.qty.v;
            if (mid_px_.empty()) continue;
            cap += s * q * (detail::mid_at(mid_ts_, mid_px_, f.ts.ns) - px);
            m1 += s * q * (detail::mid_at(mid_ts_, mid_px_, f.ts.ns + kNsPerSec) - px);
            m10 += s * q * (detail::mid_at(mid_ts_, mid_px_, f.ts.ns + 10 * kNsPerSec) - px);
            m60 += s * q * (detail::mid_at(mid_ts_, mid_px_, f.ts.ns + 60 * kNsPerSec) - px);
        }
        const double shares = static_cast<double>(res.maker_shares + res.taker_shares);
        if (shares > 0) {
            res.spread_capture_per_share = cap / shares / 10'000.0;
            res.markout_1s = m1 / shares / 10'000.0;
            res.markout_10s = m10 / shares / 10'000.0;
            res.markout_60s = m60 / shares / 10'000.0;
        }
        // A maker fee that is a cost is no rebate, so it stays in (futures pay on every fill).
        const std::int64_t maker_cost_e4 = std::max<std::int64_t>(0, cfg_.mm.fees.maker_fee_e4) * res.maker_shares;
        res.net_pnl_no_rebate_usd = res.gross_pnl_usd - static_cast<double>(taker_fee_shares * cfg_.mm.fees.taker_fee_e4 + maker_cost_e4) / 10'000.0;

        double peak = -1e300;
        for (const auto& p : res.path) {
            peak = std::max(peak, p.net_pnl_usd);
            res.max_drawdown_usd = std::max(res.max_drawdown_usd, peak - p.net_pnl_usd);
        }
        double last_pnl = 0;
        std::int64_t next_min = cfg_.session.start_quoting_ns;
        bool first = true;
        for (const auto& p : res.path) {
            if (p.ts.ns < next_min) continue;
            if (p.ts.ns > cfg_.session.flatten_ns + 30 * kNsPerSec) break;
            if (!first) res.minute_pnl.push_back(p.net_pnl_usd - last_pnl);
            first = false;
            last_pnl = p.net_pnl_usd;
            next_min = p.ts.ns + 60 * kNsPerSec;
        }
        if (!res.minute_pnl.empty()) {
            double sum = 0, sum2 = 0;
            for (double x : res.minute_pnl) { sum += x; sum2 += x * x; }
            const double n = static_cast<double>(res.minute_pnl.size());
            res.pnl_per_min_mean = sum / n;
            res.pnl_per_min_std = std::sqrt(std::max(0.0, sum2 / n - res.pnl_per_min_mean * res.pnl_per_min_mean));
        }
    }

    BacktestConfig cfg_;
    SimVenue venue_;
    SimClock clock_;
    MemoryJournal journal_;
    bool operator_on_{true};
    ReplayMarketMaker mm_;
    BacktestResult res_;
    std::vector<std::int64_t> mid_ts_;
    std::vector<double> mid_px_;
    std::size_t events_{0};
    std::size_t diag_next_{0};
    std::int64_t last_t_{0};
    std::int64_t next_timer_{0};
    bool started_{false}, stopped_{false}, flattened_{false}, halted_{false}, auction_done_{false};
    std::int64_t flatten_kills_{-1};  // kills so far when the scheduled flatten last began
    double spread_time_sum_{0}, two_sided_time_{0}, quoting_time_{0}, abs_pos_time_{0};
    double high_{0}, low_{1e300};
};

// LOBSTER day: each message row is one event followed by the snapshot after it.
inline BacktestResult run_backtest(const lobster::Day& day, const BacktestConfig& cfg) {
    ReplaySession session(cfg);
    lobster::Snapshot prev = lobster::empty_snapshot();
    for (std::size_t i = 0; i < day.events.size(); ++i) {
        session.on_event(day.events[i]);
        lobster::apply_diff(prev, day.books[i], day.levels, session);
        prev = day.books[i];
        session.on_message_end(day.events[i].ts);
    }
    const Timestamp end = day.events.empty() ? Timestamp{} : day.events.back().ts + kNsPerSec;
    return session.finish(end);
}

}  // namespace qa
