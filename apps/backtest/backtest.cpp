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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/itch/recording.hpp"
#include "application/portfolio_coordinator.hpp"
#include "apps/backtest/options.hpp"
#include "apps/backtest/output.hpp"
#include "apps/simulation/replay.hpp"
#include "apps/backtest/tape_fees.hpp"

using namespace qa;
using namespace qa::backtest;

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

// Fans one symbol's events out to several sessions (one per latency setting).
struct Fan {
    std::vector<ReplaySession*> sessions;
    void on_event(const MarketEvent& e) noexcept { for (auto* s : sessions) s->on_event(e); }
    void on_level(Side sd, Price p, Qty q) noexcept { for (auto* s : sessions) s->on_level(sd, p, q); }
    void on_level_delta(Side sd, Price p, Qty d) noexcept { for (auto* s : sessions) s->on_level_delta(sd, p, d); }
    void on_message_end(Timestamp t) noexcept { for (auto* s : sessions) s->on_message_end(t); }
    void on_cross(const AuctionCross& c) noexcept { for (auto* s : sessions) s->on_cross(c); }
};

// One pass over a full-day ITCH file drives every (symbol, latency) session at once.
int run_itch(const std::string& path, const std::vector<std::string>& symbols, const std::vector<double>& lats,
             const BacktestConfig& base, const TapeFees& tapes, const fs::path& out, const std::string& subset_dir, bool extract_only) {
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
            BacktestConfig cfg = tapes.apply(base, s.name);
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
            BacktestConfig cfg = tapes.apply(base, s.name);
            cfg.venue.order_latency_ns = static_cast<std::int64_t>(lats[j] * 1e3);
            const BacktestResult r = s.sessions[j]->finish(Timestamp{last_ts + kNsPerSec});
            print_row(s.name, lats[j], r, secs);
            write_outputs(out, lats.size() == 1 ? s.name : s.name + "_lat" + std::to_string(static_cast<long long>(lats[j])) + "us", cfg, r);
        }
    }
    return 0;
}

// What the optional portfolio features did.
void write_features(const fs::path& out, const std::string& sym, ReplaySession& session, const BacktestResult& r, double hedge_beta) {
    const NameSelector& selector = session.market_maker().selector();
    std::int64_t auction = 0, taken = 0;
    double auction_usd = 0;
    for (const auto& f : r.fill_log) {
        if (f.reason == 5) { auction += f.qty.v; auction_usd += static_cast<double>(f.qty.v) * f.price.dollars(); }
        else if (f.taker) taken += f.qty.v;
    }
    if (std::FILE* f = std::fopen((out / (sym + "_features.json")).string().c_str(), "w")) {
        std::fprintf(f, "{\"off_seconds\": %.0f, \"switches\": %ld, \"auction_shares\": %lld, \"auction_usd\": %.2f, \"taken_shares\": %lld, \"hedge_beta\": %.3f}\n",
                     selector.off_seconds(), selector.switches(), (long long)auction, auction_usd, (long long)taken, hedge_beta);
        std::fclose(f);
    }
}

// Portfolio mode: all symbols of one day replayed together, merged by exchange timestamp, so the
// cross-asset lead and the portfolio skew see what a live engine would see.
int run_portfolio(const fs::path& dir, const std::vector<std::string>& symbols, const BacktestConfig& base, const TapeFees& tapes,
                  const fs::path& out, PortfolioRun run) {
    struct Sym {
        std::string name;
        itch::Recording tape;
        std::unique_ptr<ReplaySession> rs;
        std::unique_ptr<itch::EventSource<ReplaySession>> src;
    };
    PortfolioConfig& pc = run.config;
    std::vector<Sym> syms(symbols.size());
    std::vector<ReplaySession*> sessions;
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        Sym& s = syms[i];
        s.name = symbols[i];
        s.tape = itch::Recording(dir / (s.name + "_ITCH50.bin"));
        BacktestConfig cfg = tapes.apply(base, s.name);
        if (s.name == run.hedge_with) { cfg.mm.hedge_max_position = run.hedge_max; pc.hedge_with = static_cast<int>(i); }
        if (s.name == run.leader) pc.leader = static_cast<int>(i);
        s.rs = std::make_unique<ReplaySession>(cfg);
        s.src = std::make_unique<itch::EventSource<ReplaySession>>(*s.rs, 1 << 17);
        sessions.push_back(s.rs.get());
    }
    if (!run.leader.empty() && pc.leader < 0) throw std::runtime_error("leader " + run.leader + " is not among the symbols");
    if (!run.hedge_with.empty() && pc.hedge_with < 0) throw std::runtime_error("hedge instrument " + run.hedge_with + " is not among the symbols");

    PortfolioCoordinator<ReplaySession> coord(pc, sessions);
    const auto t0 = std::chrono::steady_clock::now();
    std::int64_t last_ts = 0;
    for (;;) {
        std::size_t next = syms.size();
        for (std::size_t i = 0; i < syms.size(); ++i)
            if (!syms[i].tape.done() && (next == syms.size() || syms[i].tape.next_ts() < syms[next].tape.next_ts())) next = i;
        if (next == syms.size()) break;
        last_ts = std::max(last_ts, syms[next].tape.next_ts());
        syms[next].tape.feed_next(*syms[next].src);
        coord.after_message(next, Timestamp{last_ts});
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    // Only written when a feature is on, so default output never changes.
    const bool features = base.mm.selection.enabled || pc.hedge_with >= 0 || base.session.auction_send_ns > 0;
    for (std::size_t i = 0; i < syms.size(); ++i) {
        const Sym& s = syms[i];
        const BacktestResult r = s.rs->finish(Timestamp{last_ts + kNsPerSec});
        print_row(s.name, static_cast<double>(base.venue.order_latency_ns) / 1e3, r, secs);
        write_outputs(out, s.name, tapes.apply(base, s.name), r);
        if (features) write_features(out, s.name, *s.rs, r, pc.hedge_with >= 0 ? coord.hedge_beta(i) : 0.0);
    }
    return 0;
}

int run_lobster(const fs::path& dir, const std::vector<double>& lats, bool tag_latency, const BacktestConfig& base, const TapeFees& tapes,
                const fs::path& out) {
    const auto days = find_days(dir);
    if (days.empty()) throw std::runtime_error("no LOBSTER message/orderbook pairs found under " + dir.string());
    print_header();
    for (const auto& d : days) {
        const auto t0 = std::chrono::steady_clock::now();
        const lobster::Day day = lobster::load(d.message, d.orderbook, d.levels, d.symbol);
        const double load_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

        for (double lat : lats) {
            BacktestConfig cfg = tapes.apply(base, d.symbol);
            cfg.venue.order_latency_ns = static_cast<std::int64_t>(lat * 1e3);
            const auto t1 = std::chrono::steady_clock::now();
            const BacktestResult r = run_backtest(day, cfg);
            const double run_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
            std::printf("%-6s %9.0f %8lld %10lld %10.2f %10.2f %8.2f %9lld %8.4f %8.4f %8.1f %9.2f   (%zu events, load %.1fs, replay %.2fs = %.1fM ev/s)\n",
                        d.symbol.c_str(), lat, (long long)r.fills, (long long)(r.maker_shares + r.taker_shares), r.gross_pnl_usd,
                        r.net_pnl_usd, r.net_pnl_no_rebate_usd, (long long)r.max_abs_position, r.markout_1s, r.markout_10s,
                        r.quoted_two_sided_pct, r.max_drawdown_usd, r.events, load_s, run_s,
                        static_cast<double>(r.events) / run_s / 1e6);
            const std::string tag = !tag_latency ? d.symbol : d.symbol + "_lat" + std::to_string(static_cast<long long>(lat)) + "us";
            write_outputs(out, tag, cfg, r);
        }
    }
    return 0;
}

int run(const Args& a) {
    const fs::path out = a.text("--out", "results");
    BacktestConfig base = read_config(a);
    const TapeFees tapes = read_tapes(a);
    if (a.given("--portfolio")) {
        base.mm.external_alpha_pull_ticks = a.number("--lead-pull-ticks", "0");
        return run_portfolio(a.text("--portfolio", ""), split(a.text("--symbols", "INTC,CSCO,AMD,QQQ,SPY,PFE,T,BAC,CMCSA,TQQQ,SQQQ,MU,GE,XLF,F,SIRI")),
                             base, tapes, out, read_portfolio(a));
    }
    std::vector<double> lats = parse_list(a.text("--sweep-latency", ""));
    const bool sweep = !lats.empty();
    if (!sweep) lats.push_back(static_cast<double>(base.venue.order_latency_ns) / 1e3);
    if (!a.given("--itch")) return run_lobster(a.text("--dir", "data/lobster"), lats, sweep, base, tapes, out);
    print_header();
    return run_itch(a.text("--itch", ""), split(a.text("--symbols", "AAPL")), lats, base, tapes, out, a.text("--subset-dir", ""),
                    a.on("--extract-only", "0"));
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(Args(argc, argv));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "backtest: %s\n", e.what());
        return 1;
    }
}
