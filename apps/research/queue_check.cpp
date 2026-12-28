// Scores the market maker's own queue-position estimate against the simulator's true position.
//   queue_check FILE_ITCH50.bin [--latency-us 50] [--hold 0|1]
// The estimate uses the public feed and our own reports only; this tool is the one place that sees both.
// It samples each working quote once a second and prints one CSV line.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/outbound/journal/journal.hpp"
#include "adapters/outbound/sim_venue/sim_venue.hpp"
#include "application/market_maker.hpp"
#include "platform/clock.hpp"

using namespace qa;

namespace {
struct Rig {
    SimVenue venue;
    SimClock clock;
    NullJournal journal;
    MarketMaker<SimVenue, SimClock, NullJournal> mm;
    std::int64_t next_sample{0}, next_timer{0};
    std::vector<double> truth, est, level;
    long unmatched{0};

    Rig(const MarketMakerConfig& c, const SimVenueConfig& v) : venue(v), mm(c, venue, clock, journal) {}
    void on_event(const MarketEvent& e) noexcept { venue.advance_to(e.ts); venue.on_event(e); mm.on_market_event(e); }
    void on_level_delta(Side s, Price p, Qty d) noexcept { venue.on_level_delta(s, p, d); mm.on_level_delta(s, p, d); }
    void on_message_end(Timestamp ts) noexcept {
        venue.deliver(ts, [this](const ExecutionReport& r) { mm.on(r); });
        if (ts.ns >= next_timer) { mm.on_timer(ts); next_timer = ts.ns + kNsPerSec; }
        mm.on_book_changed(ts);
        if (ts.ns < next_sample) return;
        next_sample = ts.ns + kNsPerSec;
        for (Side s : {Side::Buy, Side::Sell}) {
            const Order& o = s == Side::Buy ? mm.bid() : mm.ask();
            const std::int64_t e = mm.queue_ahead(s);
            if (e < 0) continue;
            const double t = venue.true_queue_ahead(o.id);
            if (t < 0) { ++unmatched; continue; }  // filled a moment ago; the report is on its way
            truth.push_back(t); est.push_back(static_cast<double>(e));
            level.push_back(static_cast<double>(mm.book().level(s, o.price).v));
        }
    }
};
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: queue_check FILE_ITCH50.bin [--latency-us 50] [--hold 0|1]\n"); return 1; }
    std::map<std::string, std::string> a{{"--latency-us", "50"}, {"--hold", "0"}};
    for (int i = 2; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    MarketMakerConfig c;
    c.book_includes_own_orders = false;
    c.quote.queue.observe = true;
    c.quote.queue.hold = a["--hold"] == "1";
    SimVenueConfig v;
    v.order_latency_ns = static_cast<std::int64_t>(std::stod(a["--latency-us"]) * 1e3);
    v.report_latency_ns = v.order_latency_ns / 2;
    Rig rig(c, v);
    itch::EventSource<Rig> src(rig, 1 << 17);
    itch::read_binary_file(argv[1], [&](const std::uint8_t* m, std::size_t n) { src.on_message(m, n); });
    const std::size_t n = rig.truth.size();
    if (n == 0) { std::fprintf(stderr, "no samples\n"); return 1; }
    double bias = 0, mae = 0, lvl = 0, st = 0, se = 0, stt = 0, see = 0, ste = 0, naive = 0;
    std::vector<double> err;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = rig.truth[i], e = rig.est[i];
        bias += e - t; mae += std::fabs(e - t); lvl += rig.level[i]; naive += std::fabs(rig.level[i] - t);
        st += t; se += e; stt += t * t; see += e * e; ste += t * e;
        err.push_back(std::fabs(e - t));
    }
    std::sort(err.begin(), err.end());
    const double N = static_cast<double>(n), cov = ste / N - st / N * se / N;
    const double corr = cov / std::sqrt((stt / N - st / N * st / N) * (see / N - se / N * se / N));
    const auto exact = std::count(err.begin(), err.end(), 0.0);
    std::printf("samples,mean_true,mean_est,bias,mae,p99_abs_err,exact_pct,corr,mean_level,mae_if_assuming_back_of_level,unmatched\n");
    std::printf("%zu,%.1f,%.1f,%.2f,%.2f,%.0f,%.2f,%.5f,%.0f,%.1f,%ld\n", n, st / N, se / N, bias / N, mae / N, err[n * 99 / 100],
                100.0 * static_cast<double>(exact) / N, corr, lvl / N, naive / N, rig.unmatched);
    return 0;
}
