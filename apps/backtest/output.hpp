// What a backtest leaves behind: the table on the screen and one summary, fill list and PnL path per name.
#pragma once

#include <cstdio>
#include <filesystem>
#include <string>

#include "apps/simulation/replay.hpp"

namespace qa::backtest {

namespace fs = std::filesystem;

inline void print_header() {
    std::printf("%-6s %9s %8s %10s %10s %10s %8s %9s %8s %8s %8s %9s\n", "symbol", "lat_us", "fills", "shares", "gross$",
                "net$", "noreb$", "maxpos", "mk1s$", "mk10s$", "2side%", "maxDD$");
}

inline void print_row(const std::string& sym, double lat, const BacktestResult& r, double secs) {
    std::printf("%-6s %9.0f %8lld %10lld %10.2f %10.2f %8.2f %9lld %8.4f %8.4f %8.1f %9.2f   (%zu events, %.1fs)\n", sym.c_str(),
                lat, (long long)r.fills, (long long)(r.maker_shares + r.taker_shares), r.gross_pnl_usd, r.net_pnl_usd,
                r.net_pnl_no_rebate_usd, (long long)r.max_abs_position, r.markout_1s, r.markout_10s, r.quoted_two_sided_pct,
                r.max_drawdown_usd, r.events, secs);
}

inline void write_summary(const fs::path& out, const std::string& sym, const BacktestConfig& cfg, const BacktestResult& r) {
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
}

inline void write_fills(const fs::path& out, const std::string& sym, const BacktestResult& r) {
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
}

inline void write_path(const fs::path& out, const std::string& sym, const BacktestResult& r) {
    if (std::FILE* f = std::fopen((out / (sym + "_pnl.csv")).string().c_str(), "w")) {
        std::fprintf(f, "time_s,net_pnl_usd,position,mid_usd\n");
        for (const auto& p : r.path) std::fprintf(f, "%.3f,%.2f,%lld,%.4f\n", p.ts.seconds(), p.net_pnl_usd, (long long)p.position, p.mid_usd);
        std::fclose(f);
    }
}

inline void write_outputs(const fs::path& out, const std::string& sym, const BacktestConfig& cfg, const BacktestResult& r) {
    fs::create_directories(out);
    write_summary(out, sym, cfg, r);
    write_fills(out, sym, r);
    write_path(out, sym, r);
}

}  // namespace qa::backtest
