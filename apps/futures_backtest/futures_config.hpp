// How the backtester's settings differ for a futures contract.
//
// The quoting policy was tuned on one-cent, 100-share-lot stocks. Whatever it expresses in ticks or lots carries over
// as it is. Whatever it expresses in USD is rescaled here so that it means the same number of ticks:
//   gamma (per USD per lot) and k (per USD)     x $0.01 / tick value
// That keeps the policy's shape. It does not make it a good policy for Treasury futures: nothing here was fitted to them.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>

#include "apps/backtest/options.hpp"
#include "domain/instruments/contract_spec.hpp"

namespace qa::futures {

inline std::string exact_text(double x) {
    char s[40];
    std::snprintf(s, sizeof s, "%.17g", x);
    return s;
}

// Defaults for options that were not given.
inline std::map<std::string, std::string> futures_defaults(const ContractSpec& c, double fee_usd) {
    const double cent_in_ticks = 0.01 / c.tick_value_usd();
    return {
        {"--gamma", exact_text(0.05 * cent_in_ticks)},
        {"--k", exact_text(300.0 * cent_in_ticks)},
        {"--qty", "1"},
        {"--max-pos", "10"},
        {"--rebate", exact_text(-fee_usd)},  // there is no maker rebate: every fill pays
        {"--take-fee", exact_text(fee_usd)},
        {"--sec-fee-per-million", "0"},
        {"--taf-per-share", "0"},
        {"--start", "08:20"},
        {"--stop", "15:00"},  // flat 30 s later
        {"--strict-pull", "1"},
        // Where part of each trade is shared out by size, "a later order traded, so our turn has come" does not hold.
        {"--queue-model", c.matching == MatchingRule::Fifo ? "fifo" : "prorata"},
    };
}

inline void refuse_equity_features(const backtest::Args& a) {
    for (const char* name : {"--auction", "--tape-rebates", "--portfolio", "--hedge", "--itch", "--signal-model"})
        if (a.given(name)) throw std::runtime_error(std::string(name) + " is for equities and has no meaning for this contract");
    if (a.on("--select", "0") && !(a.given("--select-enter-depth") && a.given("--select-exit-depth")))
        throw std::runtime_error("--select: its queue-length limits are in shares by default; give --select-enter-depth and --select-exit-depth in contracts");
}

// One contract is one lot; limits follow from the position limit and the tick value.
inline void set_contract(const backtest::Args& a, const ContractSpec& c, std::uint32_t instrument, BacktestConfig& cfg) {
    MarketMakerConfig& mm = cfg.mm;
    mm.instrument = InstrumentId{instrument};
    mm.tick = cfg.venue.tick = c.tick();
    mm.quote.lot = mm.risk.lot = Qty{1};
    if (mm.quote.quote_qty.v < 1 || mm.quote.max_position.v < 1) throw std::runtime_error("--qty and --max-pos are contracts, at least 1");
    mm.risk.max_order_qty = mm.quote.max_position;
    // The quantity is the limit that binds. The money limit only has to catch a senseless price: twice par.
    mm.risk.max_order_notional = 200 * c.point_value_usd * 10'000 * mm.risk.max_order_qty.v;
    // The kill switch at a loss of 100 ticks on a full position. The equity default ($50,000) would be 320 ticks of ZN.
    mm.max_loss_usd = a.given("--max-loss-usd") ? a.number("--max-loss-usd", "") : 100.0 * c.tick_value_usd() * static_cast<double>(mm.quote.max_position.v);
}

inline BacktestConfig read_futures_config(backtest::Args& a, const ContractSpec& c, std::uint32_t instrument) {
    refuse_equity_features(a);
    a.assume(futures_defaults(c, a.number("--fee", exact_text(static_cast<double>(c.fee_e4) / 1e4).c_str())));
    BacktestConfig cfg = backtest::read_config(a);
    set_contract(a, c, instrument, cfg);
    return cfg;
}

}  // namespace qa::futures
