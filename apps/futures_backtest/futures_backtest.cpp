// Backtest runner for CME Treasury and UMBS TBA futures: replays one contract's day of market-by-order data (Databento
// DBN, uncompressed) through the market maker and the simulated venue. Simulated fills only; there is no order path.
//
//   futures_backtest --dbn FILE --futures ZN [--out results] [--instrument ID] [--date YYYYMMDD]
//                    [--fee 0.82] [--qty 1] [--max-pos 10] [--start 08:20] [--stop 15:00] [--max-loss-usd USD]
//                    [--sweep-latency 0,50,500] [any quoting option of `backtest`]
//   zstd -dc FILE.dbn.zst | futures_backtest --dbn - --futures ZNH6
//
// Prices in the output are contract values in USD (ZN at 110-160 = 110500.0000) and quantities are contracts. Next to the
// files `backtest` writes there is <symbol>_contract.json: the contract, the fee and what the data looked like.
// docs/FUTURES.md says what the numbers can and cannot mean.
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "apps/backtest/fan.hpp"
#include "apps/backtest/options.hpp"
#include "apps/backtest/output.hpp"
#include "apps/futures_backtest/dbn_day.hpp"
#include "apps/futures_backtest/futures_config.hpp"

using namespace qa;
using namespace qa::futures;
using backtest::Args;
namespace fs = std::filesystem;

namespace {

// One session per latency, all fed by one pass over the file.
struct Sessions {
    std::vector<BacktestConfig> configs;
    std::vector<std::unique_ptr<ReplaySession>> sessions;
    backtest::Fan fan;

    void open(const BacktestConfig& base, const std::vector<double>& latencies_us) {
        for (const double us : latencies_us) {
            configs.push_back(base);
            configs.back().venue.order_latency_ns = static_cast<std::int64_t>(us * 1e3);
            sessions.push_back(std::make_unique<ReplaySession>(configs.back()));
            fan.sessions.push_back(sessions.back().get());
        }
    }
};

void write_contract(const fs::path& out, const std::string& tag, const ContractSpec& c, const BacktestConfig& cfg, const DayReport& d) {
    std::FILE* f = std::fopen((out / (tag + "_contract.json")).string().c_str(), "w");
    if (f == nullptr) return;
    const cme::FeedCounts& n = d.counts;
    std::fprintf(f,
        "{\n  \"root\": \"%s\", \"instrument_id\": %u, \"trade_date\": %u,\n"
        "  \"point_value_usd\": %lld, \"ticks_per_point\": %d, \"tick_value_usd\": %.6f, \"matching\": \"%s\",\n"
        "  \"fee_usd_per_side\": %.4f, \"gamma\": %.10g, \"k\": %.10g, \"max_loss_usd\": %.2f,\n"
        "  \"records\": %llu, \"events\": %llu, \"malformed\": %llu, \"off_grid\": %llu, \"unknown_orders\": %llu,\n"
        "  \"clock_steps_back\": %llu, \"lost_packets\": %llu, \"clears\": %llu, \"snapshot_orders\": %llu,\n"
        "  \"traded\": %llu, \"filled\": %llu, \"traded_without_side\": %llu, \"complete_file\": %s\n}\n",
        std::string(c.root).c_str(), d.instrument, yyyymmdd(d.date), (long long)c.point_value_usd, c.ticks_per_point, c.tick_value_usd(),
        c.matching == MatchingRule::Fifo ? "fifo" : "split_fifo_pro_rata", static_cast<double>(cfg.mm.fees.maker_fee_e4) / 1e4,
        cfg.mm.quote.gamma, cfg.mm.quote.k, cfg.mm.max_loss_usd, (unsigned long long)n.records, (unsigned long long)n.events,
        (unsigned long long)n.malformed, (unsigned long long)n.off_grid, (unsigned long long)n.unknown_orders,
        (unsigned long long)n.clock_steps_back, (unsigned long long)n.lost_packets, (unsigned long long)n.clears,
        (unsigned long long)n.snapshot_orders, (unsigned long long)n.traded, (unsigned long long)n.filled,
        (unsigned long long)n.traded_without_side, d.damaged || d.cut_short > 0 ? "false" : "true");
    std::fclose(f);
}

// What a reader of the results must know about the data. Nothing is printed about a clean day.
void warn(const DayReport& d) {
    const cme::FeedCounts& n = d.counts;
    const auto say = [](unsigned long long count, const char* what) { if (count > 0) std::fprintf(stderr, "warning: %llu %s\n", count, what); };
    say(n.malformed, "malformed records were dropped");
    say(n.lost_packets, "records say packets were lost: no quoting from the first one until the next book reset");
    say(n.clock_steps_back, "records are stamped earlier than the one before");
    say(d.cut_short, "bytes at the end are an incomplete record: the file was cut short");
    if (d.damaged) std::fprintf(stderr, "warning: a damaged record ended the replay early\n");
    if (n.records > n.other_instruments && n.events <= 1) std::fprintf(stderr, "warning: the data marks no ends of events, so nothing could be quoted\n");
}

int run(Args a) {
    if (!a.given("--dbn") || !a.given("--futures")) throw std::runtime_error("need --dbn FILE and --futures CONTRACT (ZN, ZNH6, ...)");
    Wanted want;
    want.symbol = a.text("--futures", "");
    want.contract = &contract_of(want.symbol);
    if (a.given("--instrument")) want.instrument = parse_instrument(a.text("--instrument", ""));
    if (a.given("--date")) {
        want.date = cme::parse_date(a.text("--date", ""));
        if (!want.date) throw std::runtime_error("--date is YYYYMMDD");
    }
    const ContractSpec& contract = *want.contract;
    BacktestConfig base = read_futures_config(a, contract, want.instrument.value_or(0));
    std::vector<double> latencies = backtest::parse_list(a.text("--sweep-latency", ""));
    if (latencies.empty()) latencies.push_back(static_cast<double>(base.venue.order_latency_ns) / 1e3);

    Sessions s;
    const auto t0 = std::chrono::steady_clock::now();
    const DayReport day = replay_dbn<backtest::Fan>(a.text("--dbn", ""), want, [&](std::uint32_t id, std::chrono::year_month_day) -> backtest::Fan& {
        base.mm.instrument = InstrumentId{id};
        s.open(base, latencies);
        return s.fan;
    });
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (day.counts.off_grid > 0)
        throw std::runtime_error(std::to_string(day.counts.off_grid) + " orders are priced off the tick grid of " + std::string(contract.root) + ": wrong contract or instrument id");
    if (day.counts.records == day.counts.other_instruments)
        throw std::runtime_error("the file holds no records of instrument " + std::to_string(day.instrument));

    std::printf("%s (%s), instrument %u, trade date %u: 1 tick = $%.4f, fee $%.4f a side, prices are contract values\n", want.symbol.c_str(),
                std::string(contract.name).c_str(), day.instrument, yyyymmdd(day.date), contract.tick_value_usd(), static_cast<double>(base.mm.fees.maker_fee_e4) / 1e4);
    if (contract.matching != MatchingRule::Fifo)
        std::printf("note: %s is not matched first come, first served; the simulated queue is an approximation (docs/FUTURES.md)\n", std::string(contract.root).c_str());
    warn(day);
    backtest::print_header();
    const fs::path out = a.text("--out", "results");
    for (std::size_t i = 0; i < s.sessions.size(); ++i) {
        const BacktestResult r = s.sessions[i]->finish(day.last + kNsPerSec);
        const std::string tag = latencies.size() == 1 ? want.symbol : want.symbol + "_lat" + std::to_string(static_cast<long long>(latencies[i])) + "us";
        backtest::print_row(want.symbol, latencies[i], r, secs);
        backtest::write_outputs(out, tag, s.configs[i], r);
        write_contract(out, tag, contract, s.configs[i], day);
        if (r.final_position != 0)
            std::fprintf(stderr, "warning: the day ends with %lld contracts still open, marked at the last mid\n", (long long)r.final_position);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(Args(argc, argv));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "futures_backtest: %s\n", e.what());
        return 1;
    }
}
