// The maker rebate depends on where a stock is listed (its "tape").
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "apps/simulation/replay.hpp"

namespace qa::backtest {

// Maker rebate by tape (--tape-rebates A,B,C with --tapes FILE of "symbol,tape" lines). The rebate is part of the
// fee schedule, so it changes both the PnL and, with --fee-mode on, the quotes. Without it every name gets --rebate.
struct TapeFees {
    std::map<std::string, char> tape;
    double rebate[3]{0, 0, 0};  // USD per share for tapes A, B, C
    bool on{false};
    [[nodiscard]] BacktestConfig apply(BacktestConfig cfg, const std::string& sym) const {
        if (!on) return cfg;
        const auto it = tape.find(sym);
        if (it == tape.end()) throw std::runtime_error("no tape given for " + sym + " (--tapes)");
        cfg.mm.fees.maker_fee_e4 = -static_cast<std::int64_t>(std::llround(rebate[it->second - 'A'] * 10'000));
        return cfg;
    }
};
inline TapeFees load_tapes(const std::string& file, const std::vector<double>& rebates) {
    TapeFees t;
    if (rebates.size() != 3) throw std::runtime_error("--tape-rebates needs three values: tape A, B and C");
    std::copy(rebates.begin(), rebates.end(), t.rebate);
    std::ifstream in(file);
    if (!in) throw std::runtime_error("cannot open tape file '" + file + "' (--tapes)");
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        const auto c = l.find(',');
        if (l.empty() || l[0] == '#' || l == "symbol,tape") continue;
        if (c == std::string::npos || c + 2 != l.size() || l[c + 1] < 'A' || l[c + 1] > 'C') throw std::runtime_error("bad tape line: " + l);
        t.tape[l.substr(0, c)] = l[c + 1];
    }
    t.on = true;
    return t;
}

}  // namespace qa::backtest
