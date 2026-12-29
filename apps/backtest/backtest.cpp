// Backtest runner: replays LOBSTER days through the market maker and the simulated venue.
//
//   backtest --dir data/lobster [--out results] [--latency-us 50] [--sweep-latency 0,50,500,5000,35000]
//   backtest --itch 07302019.NASDAQ_ITCH50.gz --symbols AAPL,MSFT [--subset-dir data/itch/subsets] [same options]
//   gzip -dc DAY.gz | backtest --itch - --symbols AAPL,MSFT --subset-dir subsets --extract-only 1   (split a day fast)
//            [--gamma 0.05] [--k 300] [--tau 30] [--qty 100] [--max-pos 1000] [--skew-ticks 3] [--rebate 0.0020] [--take-fee 0.0030]
//            [--queue-hold 1 [--queue-hold-margin 0]] [--queue-max-loss 0.1] [--queue-adverse-ticks 0.5] [--queue-max-behind 3]
//            [--fee-mode off|sale|opening [--rebate-weight 1]] [--tape-rebates 0.0018,0.0018,0.0013 --tapes FILE]
//            [--auction 1 [--auction-send 15:54] [--auction-participation 0.1] [--auction-slippage-ticks 0] [--auction-fee 0.0016]]
//            [--select 1 [--select-enter-spread 1.3] [--select-exit-spread 1.6] [--select-exit-markout -0.1] ...]
//   backtest --portfolio DIR --symbols ... [--hedge ZSIDX [--hedge-threshold-usd 50000] [--hedge-target-usd 0] [--hedge-max-shares 10000]]
//
// For every *_message_N.csv / *_orderbook_N.csv pair in --dir it writes <symbol>_summary.json,
// <symbol>_fills.csv and <symbol>_pnl.csv to --out, and prints a summary table.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/config/signal_model_file.hpp"
#include "application/portfolio_coordinator.hpp"
#include "apps/backtest/replay.hpp"

namespace fs = std::filesystem;
using namespace qa;

namespace {

struct DayFiles {
    std::string symbol, message, orderbook;
    int levels{10};
};

std::vector<DayFiles> find_days(const fs::path& dir) {
    std::map<std::string, DayFiles> by_stem;
    for (const auto& entry : fs::recursive_directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        const auto m = name.find("_message_");
        const auto o = name.find("_orderbook_");
        if (m == std::string::npos && o == std::string::npos) continue;
        const bool is_msg = m != std::string::npos;
        const std::string stem = entry.path().parent_path().string() + "/" + name.substr(0, is_msg ? m : o);
        auto& d = by_stem[stem];
        d.symbol = name.substr(0, name.find('_'));
        const std::string tail = name.substr((is_msg ? m + 9 : o + 11));
        d.levels = std::atoi(tail.c_str());
        (is_msg ? d.message : d.orderbook) = entry.path().string();
    }
    std::vector<DayFiles> out;
    for (auto& [_, d] : by_stem) if (!d.message.empty() && !d.orderbook.empty()) out.push_back(d);
    return out;
}

std::vector<double> parse_list(const std::string& s) {
    std::vector<double> v;
    std::stringstream ss(s);
    for (std::string tok; std::getline(ss, tok, ',');) if (!tok.empty()) v.push_back(std::stod(tok));
    return v;
}

void write_outputs(const fs::path& out, const std::string& sym, const BacktestConfig& cfg, const BacktestResult& r) {
    fs::create_directories(out);
    if (std::FILE* f = std::fopen((out / (sym + "_summary.json")).string().c_str(), "w")) {
        std::fprintf(f,
            "{\n  \"symbol\": \"%s\",\n  \"order_latency_us\": %.1f,\n  \"events\": %zu,\n"
            "  \"open_usd\": %.4f, \"close_usd\": %.4f, \"high_usd\": %.4f, \"low_usd\": %.4f,\n"
            "  \"avg_spread_ticks\": %.3f, \"market_volume\": %lld,\n"
            "  \"gross_pnl_usd\": %.2f, \"fees_usd\": %.2f, \"net_pnl_usd\": %.2f, \"net_pnl_no_rebate_usd\": %.2f,\n"
            "  \"fills\": %lld, \"maker_shares\": %lld, \"taker_shares\": %lld,\n"
            "  \"orders\": %lld, \"replaces\": %lld, \"cancels\": %lld, \"risk_rejects\": %lld, \"kill_switch\": %s,\n"
            "  \"final_position\": %lld, \"max_abs_position\": %lld, \"avg_abs_position\": %.1f,\n"
            "  \"quoted_two_sided_pct\": %.2f,\n"
            "  \"spread_capture_per_share\": %.5f, \"markout_1s\": %.5f, \"markout_10s\": %.5f, \"markout_60s\": %.5f,\n"
            "  \"max_drawdown_usd\": %.2f, \"pnl_per_min_mean\": %.3f, \"pnl_per_min_std\": %.3f,\n"
            "  \"params\": {\"gamma\": %.4f, \"k\": %.2f, \"tau_s\": %.1f, \"quote_qty\": %lld, \"max_position\": %lld,"
            " \"skew_ticks_at_max\": %.2f, \"maker_fee_e4\": %lld, \"taker_fee_e4\": %lld}\n}\n",
            sym.c_str(), static_cast<double>(cfg.venue.order_latency_ns) / 1e3, r.events, r.open_usd, r.close_usd, r.high_usd,
            r.low_usd, r.avg_spread_ticks, (long long)r.market_volume, r.gross_pnl_usd, r.fees_usd, r.net_pnl_usd,
            r.net_pnl_no_rebate_usd, (long long)r.fills, (long long)r.maker_shares, (long long)r.taker_shares,
            (long long)r.orders, (long long)r.replaces, (long long)r.cancels, (long long)r.risk_rejects,
            r.kill_switch ? "true" : "false", (long long)r.final_position, (long long)r.max_abs_position, r.avg_abs_position,
            r.quoted_two_sided_pct, r.spread_capture_per_share, r.markout_1s, r.markout_10s, r.markout_60s,
            r.max_drawdown_usd, r.pnl_per_min_mean, r.pnl_per_min_std, cfg.mm.quote.gamma, cfg.mm.quote.k,
            cfg.mm.quote.tau_seconds, (long long)cfg.mm.quote.quote_qty.v, (long long)cfg.mm.quote.max_position.v,
            cfg.mm.quote.skew_ticks_at_max, (long long)cfg.mm.fees.maker_fee_e4, (long long)cfg.mm.fees.taker_fee_e4);
        std::fclose(f);
    }
    if (std::FILE* f = std::fopen((out / (sym + "_fills.csv")).string().c_str(), "w")) {
        static const char* kReason[] = {"queue", "through", "hidden_through", "crossing_submit", "took", "auction"};
        std::fprintf(f, "time_s,side,price_usd,qty,liquidity,reason,imbalance_before,ticks_from_touch,level_others,queue_ahead,spread_ticks,alpha_ticks\n");
        for (const auto& x : r.fill_log)
            std::fprintf(f, "%.9f,%s,%.4f,%lld,%s,%s,%.3f,%d,%.0f,%.0f,%d,%.3f\n", x.ts.seconds(), x.side == Side::Buy ? "B" : "S",
                         x.price.dollars(), (long long)x.qty.v, x.reason == 5 ? "close" : x.taker ? "take" : "make", kReason[x.reason < 6 ? x.reason : 0],
                         static_cast<double>(x.imbalance_before), static_cast<int>(x.ticks_from_touch), static_cast<double>(x.level_others),
                         static_cast<double>(x.queue_ahead), static_cast<int>(x.spread_ticks), static_cast<double>(x.alpha_ticks));
        std::fclose(f);
    }
    if (std::FILE* f = std::fopen((out / (sym + "_pnl.csv")).string().c_str(), "w")) {
        std::fprintf(f, "time_s,net_pnl_usd,position,mid_usd\n");
        for (const auto& p : r.path) std::fprintf(f, "%.3f,%.2f,%lld,%.4f\n", p.ts.seconds(), p.net_pnl_usd, (long long)p.position, p.mid_usd);
        std::fclose(f);
    }
}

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
TapeFees g_tapes;

TapeFees load_tapes(const std::string& file, const std::vector<double>& rebates) {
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

// Fans one symbol's events out to several sessions (one per latency setting).
struct Fan {
    std::vector<ReplaySession*> sessions;
    void on_event(const MarketEvent& e) noexcept { for (auto* s : sessions) s->on_event(e); }
    void on_level(Side sd, Price p, Qty q) noexcept { for (auto* s : sessions) s->on_level(sd, p, q); }
    void on_level_delta(Side sd, Price p, Qty d) noexcept { for (auto* s : sessions) s->on_level_delta(sd, p, d); }
    void on_message_end(Timestamp t) noexcept { for (auto* s : sessions) s->on_message_end(t); }
    void on_cross(const AuctionCross& c) noexcept { for (auto* s : sessions) s->on_cross(c); }
};

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> v;
    std::stringstream ss(s);
    for (std::string tok; std::getline(ss, tok, ',');) if (!tok.empty()) v.push_back(tok);
    return v;
}

void print_row(const std::string& sym, double lat, const BacktestResult& r, double secs) {
    std::printf("%-6s %9.0f %8lld %10lld %10.2f %10.2f %8.2f %9lld %8.4f %8.4f %8.1f %9.2f   (%zu events, %.1fs)\n", sym.c_str(),
                lat, (long long)r.fills, (long long)(r.maker_shares + r.taker_shares), r.gross_pnl_usd, r.net_pnl_usd,
                r.net_pnl_no_rebate_usd, (long long)r.max_abs_position, r.markout_1s, r.markout_10s, r.quoted_two_sided_pct,
                r.max_drawdown_usd, r.events, secs);
}

// One pass over a full-day ITCH file drives every (symbol, latency) session at once.
int run_itch(const std::string& path, const std::vector<std::string>& symbols, const std::vector<double>& lats,
             const BacktestConfig& base, const fs::path& out, const std::string& subset_dir, bool extract_only) {
    struct Sym {
        std::string name;
        std::uint16_t locate{0};
        std::vector<std::unique_ptr<ReplaySession>> sessions;
        Fan fan;
        std::unique_ptr<itch::EventSource<Fan>> source;
        std::FILE* subset{nullptr};
    };
    std::vector<Sym> syms(symbols.size());
    std::vector<std::int16_t> by_locate(65536, -1);
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        Sym& s = syms[i];
        s.name = symbols[i];
        for (double lat : extract_only ? std::vector<double>{} : lats) {
            BacktestConfig cfg = g_tapes.apply(base, s.name);
            cfg.venue.order_latency_ns = static_cast<std::int64_t>(lat * 1e3);
            s.sessions.push_back(std::make_unique<ReplaySession>(cfg));
            s.fan.sessions.push_back(s.sessions.back().get());
        }
        s.source = std::make_unique<itch::EventSource<Fan>>(s.fan, 1 << 16);
        if (!subset_dir.empty()) {
            fs::create_directories(subset_dir);
            s.subset = std::fopen((fs::path(subset_dir) / (s.name + "_ITCH50.bin")).string().c_str(), "wb");
        }
    }
    auto padded = [](const std::string& n) { std::string p = n; p.resize(8, ' '); return p; };

    const auto t0 = std::chrono::steady_clock::now();
    std::int64_t last_ts = 0;
    std::uint64_t routed = 0;
    const std::uint64_t total = itch::read_binary_file(path, [&](const std::uint8_t* m, std::size_t len) {
        if (len < 11) return;
        const char type = static_cast<char>(m[0]);
        const std::uint16_t loc = itch::be16(m + 1);
        last_ts = static_cast<std::int64_t>(itch::be48(m + 5));
        if (type == 'R' && len >= itch::kLenStockDirectory) {
            for (std::size_t i = 0; i < syms.size(); ++i)
                if (std::memcmp(m + 11, padded(syms[i].name).data(), 8) == 0) { syms[i].locate = loc; by_locate[loc] = static_cast<std::int16_t>(i); }
        }
        const std::int16_t idx = loc == 0 ? -1 : by_locate[loc];
        if (idx < 0) return;
        Sym& s = syms[static_cast<std::size_t>(idx)];
        if (s.subset) { std::uint8_t pre[2] = {static_cast<std::uint8_t>(len >> 8), static_cast<std::uint8_t>(len)}; std::fwrite(pre, 1, 2, s.subset); std::fwrite(m, 1, len, s.subset); }
        if (!extract_only) s.source->on_message(m, len);
        ++routed;
    });
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "read %llu ITCH messages in %.1fs (%.1fM msg/s), %llu routed to %zu symbols\n", (unsigned long long)total,
                 secs, static_cast<double>(total) / secs / 1e6, (unsigned long long)routed, syms.size());

    for (auto& s : syms) {
        if (s.subset) std::fclose(s.subset);
        if (s.locate == 0) { std::fprintf(stderr, "symbol %s not found in the stock directory\n", s.name.c_str()); continue; }
        if (extract_only) continue;
        for (std::size_t j = 0; j < lats.size(); ++j) {
            BacktestConfig cfg = g_tapes.apply(base, s.name);
            cfg.venue.order_latency_ns = static_cast<std::int64_t>(lats[j] * 1e3);
            const BacktestResult r = s.sessions[j]->finish(Timestamp{last_ts + kNsPerSec});
            print_row(s.name, lats[j], r, secs);
            write_outputs(out, lats.size() == 1 ? s.name : s.name + "_lat" + std::to_string(static_cast<long long>(lats[j])) + "us", cfg, r);
        }
    }
    return 0;
}

// Portfolio mode: all symbols of one day replayed together, merged by exchange timestamp, so the
// cross-asset lead and the portfolio skew see what a live engine would see.
int run_portfolio(const fs::path& dir, const std::vector<std::string>& symbols, const BacktestConfig& base, const fs::path& out,
                  const std::string& leader, PortfolioConfig pc, const std::string& hedge_with, Qty hedge_max) {
    struct Sym {
        std::string name;
        std::vector<std::uint8_t> data;
        std::size_t pos{0};
        std::unique_ptr<ReplaySession> rs;
        std::unique_ptr<itch::EventSource<ReplaySession>> src;
        [[nodiscard]] bool done() const noexcept { return pos + 2 > data.size(); }
        [[nodiscard]] std::int64_t next_ts() const noexcept { return static_cast<std::int64_t>(itch::be48(data.data() + pos + 2 + 5)); }
    };
    std::vector<Sym> syms(symbols.size());
    std::vector<ReplaySession*> sessions;
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        Sym& s = syms[i];
        s.name = symbols[i];
        std::ifstream in(dir / (s.name + "_ITCH50.bin"), std::ios::binary);
        if (!in) { std::fprintf(stderr, "cannot open %s\n", (dir / (s.name + "_ITCH50.bin")).string().c_str()); return 1; }
        s.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        BacktestConfig cfg = g_tapes.apply(base, s.name);
        if (s.name == hedge_with) { cfg.mm.hedge_max_position = hedge_max; pc.hedge_with = static_cast<int>(i); }
        s.rs = std::make_unique<ReplaySession>(cfg);
        s.src = std::make_unique<itch::EventSource<ReplaySession>>(*s.rs, 1 << 17);
        sessions.push_back(s.rs.get());
        if (s.name == leader) pc.leader = static_cast<int>(i);
    }
    if (!leader.empty() && pc.leader < 0) { std::fprintf(stderr, "leader %s is not among the symbols\n", leader.c_str()); return 1; }
    if (!hedge_with.empty() && pc.hedge_with < 0) { std::fprintf(stderr, "hedge instrument %s is not among the symbols\n", hedge_with.c_str()); return 1; }
    PortfolioCoordinator<ReplaySession> coord(pc, sessions);
    const auto t0 = std::chrono::steady_clock::now();
    std::int64_t last_ts = 0;
    for (;;) {
        std::size_t best = syms.size();
        std::int64_t bts = 0;
        for (std::size_t i = 0; i < syms.size(); ++i) {
            if (syms[i].done()) continue;
            const std::size_t len = itch::be16(syms[i].data.data() + syms[i].pos);
            if (len < 11 || syms[i].pos + 2 + len > syms[i].data.size()) { syms[i].pos = syms[i].data.size(); continue; }
            const std::int64_t t = syms[i].next_ts();
            if (best == syms.size() || t < bts) { best = i; bts = t; }
        }
        if (best == syms.size()) break;
        Sym& s = syms[best];
        const std::size_t len = itch::be16(s.data.data() + s.pos);
        s.src->on_message(s.data.data() + s.pos + 2, len);
        s.pos += 2 + len;
        last_ts = std::max(last_ts, bts);
        coord.after_message(best, Timestamp{last_ts});
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (auto& s : syms) {
        const BacktestResult r = s.rs->finish(Timestamp{last_ts + kNsPerSec});
        print_row(s.name, static_cast<double>(base.venue.order_latency_ns) / 1e3, r, secs);
        write_outputs(out, s.name, g_tapes.apply(base, s.name), r);
        // What the optional portfolio features did; only written when one is on, so default output never changes.
        if (base.mm.selection.enabled || pc.hedge_with >= 0 || base.session.auction_send_ns > 0) {
            const auto& mm = s.rs->market_maker();
            std::int64_t auction = 0, taken = 0;
            double auction_usd = 0;
            for (const auto& f : r.fill_log) {
                if (f.reason == 5) { auction += f.qty.v; auction_usd += static_cast<double>(f.qty.v) * f.price.dollars(); }
                else if (f.taker) taken += f.qty.v;
            }
            if (std::FILE* f = std::fopen((out / (s.name + "_features.json")).string().c_str(), "w")) {
                std::fprintf(f, "{\"off_seconds\": %.0f, \"switches\": %ld, \"auction_shares\": %lld, \"auction_usd\": %.2f, \"taken_shares\": %lld, \"hedge_beta\": %.3f}\n",
                             mm.selector().off_seconds(), mm.selector().switches(), (long long)auction, auction_usd, (long long)taken,
                             pc.hedge_with >= 0 ? coord.hedge_beta(static_cast<std::size_t>(&s - syms.data())) : 0.0);
                std::fclose(f);
            }
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    auto get = [&](const char* k, const char* d) { return a.count(k) ? a[k] : std::string(d); };

    const fs::path dir = get("--dir", "data/lobster");
    const fs::path out = get("--out", "results");

    BacktestConfig base;
    base.mm.quote.gamma = std::stod(get("--gamma", "0.05"));
    base.mm.quote.k = std::stod(get("--k", "300"));
    base.mm.quote.tau_seconds = std::stod(get("--tau", "30"));
    base.mm.quote.quote_qty = Qty{std::stoll(get("--qty", "200"))};
    base.mm.quote.max_position = Qty{std::stoll(get("--max-pos", "2000"))};
    base.mm.quote.min_half_spread_ticks = std::stod(get("--min-half-ticks", "0.5"));
    base.mm.quote.skew_ticks_at_max = std::stod(get("--skew-ticks", "3"));
    base.mm.quote.requote_ticks = std::stoi(get("--requote-ticks", "1"));
    base.mm.quote.join_only = get("--join-only", "1") == "1";                   // R1, default on
    base.mm.quote.pull_imbalance = std::stod(get("--pull-imbalance", "2"));    // R2, off by default since round 5 (e.g. 0.5 turns it on)
    base.mm.quote.max_spread_ticks = std::stoi(get("--max-spread-ticks", "1000000"));
    base.mm.quote.ladder_levels = std::stoi(get("--ladder", "0"));
    base.mm.quote.ladder_gap_ticks = std::stoi(get("--ladder-gap", "1"));
    base.mm.quote.min_level_qty = std::stoll(get("--min-level-qty", "0"));      // R5, default off
    base.mm.quote.thin_step_back = get("--thin-step-back", "1") == "1";
    base.mm.quote.thin_exempt_reducing = get("--thin-exempt-reducing", "1") == "1";
    base.mm.quote.edge_gate = get("--edge-gate", "0") == "1";                 // R4, default off
    base.mm.quote.min_edge_ticks = std::stod(get("--min-edge-ticks", "0"));
    // Queue value and fee-aware quoting, all default off (docs/QUOTING_EXPERIMENTS.md).
    base.mm.quote.queue.hold = get("--queue-hold", "0") == "1";
    base.mm.quote.queue.hold_margin_ticks = std::stod(get("--queue-hold-margin", "0"));
    base.mm.quote.queue.gate = a.count("--queue-max-loss") > 0;
    base.mm.quote.queue.max_loss_ticks = std::stod(get("--queue-max-loss", "0"));
    base.mm.quote.queue.adverse_ticks = std::stod(get("--queue-adverse-ticks", "0.5"));
    base.mm.quote.queue.max_behind_ticks = std::stoi(get("--queue-max-behind", "3"));
    const std::string fee_mode = get("--fee-mode", "off");
    if (fee_mode == "sale") base.mm.quote.fee_mode = FeeMode::AtSale;
    else if (fee_mode == "opening") base.mm.quote.fee_mode = FeeMode::Opening;
    else if (fee_mode != "off") { std::fprintf(stderr, "--fee-mode is off, sale or opening\n"); return 1; }
    base.mm.quote.rebate_weight = std::stod(get("--rebate-weight", "1"));
    if (a.count("--tape-rebates")) {
        try { g_tapes = load_tapes(get("--tapes", ""), parse_list(a["--tape-rebates"])); }
        catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
    }
    if (a.count("--signal-model")) base.mm.signal = config::load_signal_model(a["--signal-model"]);
    if (a.count("--signal-clamp")) base.mm.signal.clamp_ticks = std::stod(a["--signal-clamp"]);
    base.mm.toxicity.enabled = get("--toxicity", "0") == "1";
    base.mm.toxicity.window_fills = std::stoi(get("--tox-window", "100"));
    base.mm.toxicity.pause_ns = static_cast<std::int64_t>(std::stod(get("--tox-pause-s", "300")) * 1e9);
    // Session window, HH:MM (UK users: these are New York times). Flatten 30 s after the stop.
    auto hhmm = [](const std::string& t) { return (std::stoll(t.substr(0, 2)) * 3600 + std::stoll(t.substr(3, 2)) * 60) * kNsPerSec; };
    base.session.start_quoting_ns = hhmm(get("--start", "09:31"));
    base.session.stop_quoting_ns = hhmm(get("--stop", "15:59"));
    base.session.flatten_ns = base.session.stop_quoting_ns + 30 * kNsPerSec;
    base.mm.risk.max_position = base.mm.quote.max_position;
    base.mm.risk.max_order_qty = Qty{std::max<std::int64_t>(base.mm.quote.max_position.v, 500)};
    base.mm.fees.maker_fee_e4 = -static_cast<std::int64_t>(std::llround(std::stod(get("--rebate", "0.0020")) * 10'000));
    base.mm.fees.taker_fee_e4 = static_cast<std::int64_t>(std::llround(std::stod(get("--take-fee", "0.0030")) * 10'000));
    base.mm.fees.sec_fee_rate = std::stod(get("--sec-fee-per-million", "20.60")) * 1e-6;  // on sales; 0 switches it off
    base.mm.fees.taf_per_share_e4 = std::stod(get("--taf-per-share", "0.000195")) * 1e4;
    base.venue.fifo_queue = get("--queue-model", "fifo") == "fifo";
    base.venue.impact_half_life_s = std::stod(get("--impact-half-life-s", "0"));  // displaced-liquidity impact model
    base.venue.order_latency_ns = static_cast<std::int64_t>(std::stod(get("--latency-us", "50")) * 1e3);
    base.venue.report_latency_ns = static_cast<std::int64_t>(std::stod(get("--report-latency-us", "25")) * 1e3);
    // Live symbol selection and the closing auction, default off (docs/PORTFOLIO_EXPERIMENTS.md).
    base.mm.selection.enabled = get("--select", "0") == "1";
    base.mm.selection.enter_spread_ticks = std::stod(get("--select-enter-spread", "1.3"));
    base.mm.selection.exit_spread_ticks = std::stod(get("--select-exit-spread", "1.6"));
    base.mm.selection.enter_depth = std::stod(get("--select-enter-depth", "500"));
    base.mm.selection.exit_depth = std::stod(get("--select-exit-depth", "300"));
    base.mm.selection.exit_markout_ticks = std::stod(get("--select-exit-markout", "-0.1"));
    base.mm.selection.min_fills = std::stoi(get("--select-min-fills", "50"));
    base.mm.selection.cooloff_ns = static_cast<std::int64_t>(std::stod(get("--select-cooloff-s", "900")) * 1e9);
    base.mm.selection.max_price = std::stod(get("--select-max-price", "0")) * 1e4;
    base.mm.max_position_usd = std::stod(get("--max-pos-usd", "0"));
    base.mm.stop_loss_usd = std::stod(get("--stop-loss-usd", "0"));
    const auto& sel = base.mm.selection;
    if (sel.enter_spread_ticks > sel.exit_spread_ticks || sel.enter_depth < sel.exit_depth || sel.min_fills < 1 || sel.min_fills > 256) {
        std::fprintf(stderr, "--select: entry limits must be at least as strict as exit limits, and min fills 1..256\n");
        return 1;
    }
    if (get("--auction", "0") == "1") base.session.auction_send_ns = hhmm(get("--auction-send", "15:54"));
    base.session.auction_participation = std::stod(get("--auction-participation", "0.10"));
    base.session.auction_volume_fraction = std::stod(get("--auction-volume-fraction", "0.05"));
    base.venue.close_participation = base.session.auction_participation;
    base.venue.close_slippage_ticks = std::stod(get("--auction-slippage-ticks", "0"));
    base.mm.fees.close_fee_e4 = std::llround(std::stod(get("--auction-fee", "0.0016")) * 10'000);
    // Safety behaviour of the live engine, off here so that recorded results stay reproducible.
    base.mm.strict_pull = get("--strict-pull", "0") == "1";
    base.session.flatten_when_killed = get("--flatten-when-killed", "1") == "1";
    const auto sweep = parse_list(get("--sweep-latency", ""));

    if (a.count("--portfolio")) {
        PortfolioConfig pc;
        pc.tau_seconds = std::stod(get("--lead-tau", "1"));
        pc.weight = std::stod(get("--lead-weight", "1"));
        pc.max_alpha_ticks = std::stod(get("--lead-max-ticks", "1.5"));
        pc.kappa = std::stod(get("--portfolio-kappa", "0"));
        const std::string hedge_with = get("--hedge", "");
        if (!hedge_with.empty()) {
            pc.hedge.threshold_usd = std::stod(get("--hedge-threshold-usd", "50000"));
            pc.hedge.target_usd = std::stod(get("--hedge-target-usd", "0"));
            if (!(pc.hedge.threshold_usd > 0 && pc.hedge.target_usd >= 0 && pc.hedge.target_usd < pc.hedge.threshold_usd)) {
                std::fprintf(stderr, "--hedge: need 0 <= target < threshold\n");
                return 1;
            }
        }
        base.mm.external_alpha_pull_ticks = std::stod(get("--lead-pull-ticks", "0"));
        base.venue.order_latency_ns = static_cast<std::int64_t>(std::stod(get("--latency-us", "50")) * 1e3);
        return run_portfolio(a["--portfolio"], split(get("--symbols", "INTC,CSCO,AMD,QQQ,SPY,PFE,T,BAC,CMCSA,TQQQ,SQQQ,MU,GE,XLF,F,SIRI")),
                             base, out, get("--leader", ""), pc, hedge_with, Qty{std::stoll(get("--hedge-max-shares", "10000"))});
    }
    if (a.count("--itch")) {
        const std::vector<double> lats = sweep.empty() ? std::vector<double>{static_cast<double>(base.venue.order_latency_ns) / 1e3} : sweep;
        std::printf("%-6s %9s %8s %10s %10s %10s %8s %9s %8s %8s %8s %9s\n", "symbol", "lat_us", "fills", "shares", "gross$",
                    "net$", "noreb$", "maxpos", "mk1s$", "mk10s$", "2side%", "maxDD$");
        return run_itch(a["--itch"], split(get("--symbols", "AAPL")), lats, base, out, get("--subset-dir", ""),
                        get("--extract-only", "0") == "1");
    }

    const auto days = find_days(dir);
    if (days.empty()) { std::fprintf(stderr, "no LOBSTER message/orderbook pairs found under %s\n", dir.string().c_str()); return 1; }

    std::printf("%-6s %9s %8s %10s %10s %10s %8s %9s %8s %8s %8s %9s\n", "symbol", "lat_us", "fills", "shares", "gross$",
                "net$", "noreb$", "maxpos", "mk1s$", "mk10s$", "2side%", "maxDD$");
    for (const auto& d : days) {
        const auto t0 = std::chrono::steady_clock::now();
        const lobster::Day day = lobster::load(d.message, d.orderbook, d.levels, d.symbol);
        const double load_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

        std::vector<double> lats = sweep.empty() ? std::vector<double>{static_cast<double>(base.venue.order_latency_ns) / 1e3} : sweep;
        for (double lat : lats) {
            BacktestConfig cfg = g_tapes.apply(base, d.symbol);
            cfg.venue.order_latency_ns = static_cast<std::int64_t>(lat * 1e3);
            const auto t1 = std::chrono::steady_clock::now();
            const BacktestResult r = run_backtest(day, cfg);
            const double run_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
            std::printf("%-6s %9.0f %8lld %10lld %10.2f %10.2f %8.2f %9lld %8.4f %8.4f %8.1f %9.2f   (%zu events, load %.1fs, replay %.2fs = %.1fM ev/s)\n",
                        d.symbol.c_str(), lat, (long long)r.fills, (long long)(r.maker_shares + r.taker_shares), r.gross_pnl_usd,
                        r.net_pnl_usd, r.net_pnl_no_rebate_usd, (long long)r.max_abs_position, r.markout_1s, r.markout_10s,
                        r.quoted_two_sided_pct, r.max_drawdown_usd, r.events, load_s, run_s,
                        static_cast<double>(r.events) / run_s / 1e6);
            const std::string tag = sweep.empty() ? d.symbol : d.symbol + "_lat" + std::to_string(static_cast<long long>(lat)) + "us";
            write_outputs(out, tag, cfg, r);
        }
    }
    return 0;
}
