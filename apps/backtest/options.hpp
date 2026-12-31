// What the backtester was asked to do: its command line, read once into typed settings.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/inbound/config/signal_model_file.hpp"
#include "application/portfolio_coordinator.hpp"
#include "apps/simulation/replay.hpp"
#include "apps/backtest/tape_fees.hpp"

namespace qa::backtest {

inline std::vector<double> parse_list(const std::string& s) {
    std::vector<double> v;
    std::stringstream ss(s);
    for (std::string tok; std::getline(ss, tok, ',');) if (!tok.empty()) v.push_back(std::stod(tok));
    return v;
}

inline std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> v;
    std::stringstream ss(s);
    for (std::string tok; std::getline(ss, tok, ',');) if (!tok.empty()) v.push_back(tok);
    return v;
}

// "--name value" pairs.
class Args {
public:
    Args(int argc, char** argv) { for (int i = 1; i + 1 < argc; i += 2) values_[argv[i]] = argv[i + 1]; }

    // Other defaults than the equity ones below, for options that were not given (futures: apps/futures_backtest/).
    void assume(const std::map<std::string, std::string>& defaults) { values_.insert(defaults.begin(), defaults.end()); }

    [[nodiscard]] bool given(const char* name) const { return values_.count(name) > 0; }
    [[nodiscard]] std::string text(const char* name, const char* otherwise) const {
        const auto it = values_.find(name);
        return it == values_.end() ? otherwise : it->second;
    }
    [[nodiscard]] double number(const char* name, const char* otherwise) const { return std::stod(text(name, otherwise)); }
    [[nodiscard]] int whole(const char* name, const char* otherwise) const { return std::stoi(text(name, otherwise)); }
    [[nodiscard]] Qty shares(const char* name, const char* otherwise) const { return Qty{std::stoll(text(name, otherwise))}; }
    [[nodiscard]] bool on(const char* name, const char* otherwise) const { return text(name, otherwise) == "1"; }
    // USD per share to price units (1/10,000 USD).
    [[nodiscard]] std::int64_t per_share_e4(const char* name, const char* otherwise) const { return std::llround(number(name, otherwise) * 10'000); }
    [[nodiscard]] std::int64_t micros(const char* name, const char* otherwise) const { return static_cast<std::int64_t>(number(name, otherwise) * 1e3); }
    [[nodiscard]] std::int64_t seconds(const char* name, const char* otherwise) const { return static_cast<std::int64_t>(number(name, otherwise) * 1e9); }
    // HH:MM, New York time, as nanoseconds since midnight.
    [[nodiscard]] std::int64_t time_of_day(const char* name, const char* otherwise) const {
        const std::string t = text(name, otherwise);
        return (std::stoll(t.substr(0, 2)) * 3600 + std::stoll(t.substr(3, 2)) * 60) * kNsPerSec;
    }

private:
    std::map<std::string, std::string> values_;
};

inline void read_quoting(const Args& a, QuotePolicy& q) {
    q.gamma = a.number("--gamma", "0.05");
    q.k = a.number("--k", "300");
    q.tau_seconds = a.number("--tau", "30");
    q.quote_qty = a.shares("--qty", "200");
    q.max_position = a.shares("--max-pos", "2000");
    q.min_half_spread_ticks = a.number("--min-half-ticks", "0.5");
    q.skew_ticks_at_max = a.number("--skew-ticks", "3");
    q.requote_ticks = a.whole("--requote-ticks", "1");
    q.join_only = a.on("--join-only", "1");                   // R1, default on
    q.pull_imbalance = a.number("--pull-imbalance", "2");    // R2, off by default since round 5 (e.g. 0.5 turns it on)
    q.max_spread_ticks = a.whole("--max-spread-ticks", "1000000");
    q.ladder_levels = a.whole("--ladder", "0");
    q.ladder_gap_ticks = a.whole("--ladder-gap", "1");
    q.min_level_qty = a.shares("--min-level-qty", "0").v;      // R5, default off
    q.thin_step_back = a.on("--thin-step-back", "1");
    q.thin_exempt_reducing = a.on("--thin-exempt-reducing", "1");
    q.edge_gate = a.on("--edge-gate", "0");                 // R4, default off
    q.min_edge_ticks = a.number("--min-edge-ticks", "0");
}

// Queue value and fee-aware quoting, all default off (docs/QUOTING_EXPERIMENTS.md).
inline void read_queue_and_fee_mode(const Args& a, QuotePolicy& q) {
    q.queue.hold = a.on("--queue-hold", "0");
    q.queue.hold_margin_ticks = a.number("--queue-hold-margin", "0");
    q.queue.gate = a.given("--queue-max-loss");
    q.queue.max_loss_ticks = a.number("--queue-max-loss", "0");
    q.queue.adverse_ticks = a.number("--queue-adverse-ticks", "0.5");
    q.queue.max_behind_ticks = a.whole("--queue-max-behind", "3");
    const std::string mode = a.text("--fee-mode", "off");
    if (mode == "sale") q.fee_mode = FeeMode::AtSale;
    else if (mode == "opening") q.fee_mode = FeeMode::Opening;
    else if (mode != "off") throw std::runtime_error("--fee-mode is off, sale or opening");
    q.rebate_weight = a.number("--rebate-weight", "1");
}

inline void read_signal_and_toxicity(const Args& a, MarketMakerConfig& mm) {
    if (a.given("--signal-model")) mm.signal = config::load_signal_model(a.text("--signal-model", ""));
    if (a.given("--signal-clamp")) mm.signal.clamp_ticks = a.number("--signal-clamp", "");
    mm.toxicity.enabled = a.on("--toxicity", "0");
    mm.toxicity.window_fills = a.whole("--tox-window", "100");
    mm.toxicity.pause_ns = a.seconds("--tox-pause-s", "300");
}

// Flatten 30 s after the stop.
inline void read_session_window(const Args& a, SessionTimes& s) {
    s.start_quoting_ns = a.time_of_day("--start", "09:31");
    s.stop_quoting_ns = a.time_of_day("--stop", "15:59");
    s.flatten_ns = s.stop_quoting_ns + 30 * kNsPerSec;
}

inline void read_fees(const Args& a, FeeSchedule& f) {
    f.maker_fee_e4 = -a.per_share_e4("--rebate", "0.0020");
    f.taker_fee_e4 = a.per_share_e4("--take-fee", "0.0030");
    f.sec_fee_rate = a.number("--sec-fee-per-million", "20.60") * 1e-6;  // on sales; 0 switches it off
    f.taf_per_share_e4 = a.number("--taf-per-share", "0.000195") * 1e4;
}

inline void read_venue(const Args& a, SimVenueConfig& v) {
    v.fifo_queue = a.text("--queue-model", "fifo") == "fifo";
    v.legacy_fills = a.on("--legacy-fills", "0");  // the wrong fills of results before 30 December 2026
    v.impact_half_life_s = a.number("--impact-half-life-s", "0");  // displaced-liquidity impact model
    v.order_latency_ns = a.micros("--latency-us", "50");
    v.report_latency_ns = a.micros("--report-latency-us", "25");
}

// Live symbol selection, default off (docs/PORTFOLIO_EXPERIMENTS.md).
inline void read_selection(const Args& a, SelectionPolicy& s) {
    s.enabled = a.on("--select", "0");
    s.enter_spread_ticks = a.number("--select-enter-spread", "1.3");
    s.exit_spread_ticks = a.number("--select-exit-spread", "1.6");
    s.enter_depth = a.number("--select-enter-depth", "500");
    s.exit_depth = a.number("--select-exit-depth", "300");
    s.exit_markout_ticks = a.number("--select-exit-markout", "-0.1");
    s.min_fills = a.whole("--select-min-fills", "50");
    s.cooloff_ns = a.seconds("--select-cooloff-s", "900");
    s.max_price = a.number("--select-max-price", "0") * 1e4;
    if (s.enter_spread_ticks > s.exit_spread_ticks || s.enter_depth < s.exit_depth || s.min_fills < 1 || s.min_fills > 256)
        throw std::runtime_error("--select: entry limits must be at least as strict as exit limits, and min fills 1..256");
}

// The closing auction, default off (docs/PORTFOLIO_EXPERIMENTS.md).
inline void read_auction(const Args& a, BacktestConfig& cfg) {
    if (a.on("--auction", "0")) cfg.session.auction_send_ns = a.time_of_day("--auction-send", "15:54");
    cfg.session.auction_participation = a.number("--auction-participation", "0.10");
    cfg.session.auction_volume_fraction = a.number("--auction-volume-fraction", "0.05");
    cfg.venue.close_participation = cfg.session.auction_participation;
    cfg.venue.close_slippage_ticks = a.number("--auction-slippage-ticks", "0");
    cfg.mm.fees.close_fee_e4 = a.per_share_e4("--auction-fee", "0.0016");
}

inline BacktestConfig read_config(const Args& a) {
    BacktestConfig cfg;
    read_quoting(a, cfg.mm.quote);
    read_queue_and_fee_mode(a, cfg.mm.quote);
    read_signal_and_toxicity(a, cfg.mm);
    read_session_window(a, cfg.session);
    cfg.mm.risk.max_position = cfg.mm.quote.max_position;
    cfg.mm.risk.max_order_qty = Qty{std::max<std::int64_t>(cfg.mm.quote.max_position.v, 500)};
    read_fees(a, cfg.mm.fees);
    read_venue(a, cfg.venue);
    read_selection(a, cfg.mm.selection);
    cfg.mm.max_position_usd = a.number("--max-pos-usd", "0");
    cfg.mm.stop_loss_usd = a.number("--stop-loss-usd", "0");
    read_auction(a, cfg);
    // Safety behaviour of the live engine, off here so that recorded results stay reproducible.
    cfg.mm.strict_pull = a.on("--strict-pull", "0");
    cfg.mm.count_in_flight = a.on("--count-in-flight", "0");
    cfg.session.flatten_when_killed = a.on("--flatten-when-killed", "1");
    return cfg;
}

// Settings of a run in which all names share one portfolio.
struct PortfolioRun {
    PortfolioConfig config;
    std::string leader, hedge_with;  // empty = none
    Qty hedge_max;
};

inline PortfolioRun read_portfolio(const Args& a) {
    PortfolioRun p{{}, a.text("--leader", ""), a.text("--hedge", ""), a.shares("--hedge-max-shares", "10000")};
    PortfolioConfig& pc = p.config;
    pc.tau_seconds = a.number("--lead-tau", "1");
    pc.weight = a.number("--lead-weight", "1");
    pc.max_alpha_ticks = a.number("--lead-max-ticks", "1.5");
    pc.kappa = a.number("--portfolio-kappa", "0");
    if (p.hedge_with.empty()) return p;
    pc.hedge.threshold_usd = a.number("--hedge-threshold-usd", "50000");
    pc.hedge.target_usd = a.number("--hedge-target-usd", "0");
    if (!(pc.hedge.threshold_usd > 0 && pc.hedge.target_usd >= 0 && pc.hedge.target_usd < pc.hedge.threshold_usd))
        throw std::runtime_error("--hedge: need 0 <= target < threshold");
    return p;
}

inline TapeFees read_tapes(const Args& a) {
    return a.given("--tape-rebates") ? load_tapes(a.text("--tapes", ""), parse_list(a.text("--tape-rebates", ""))) : TapeFees{};
}

}  // namespace qa::backtest
