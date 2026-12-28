// Stylised facts of ITCH 5.0 per-symbol files, read back through the engine's own decoder and book.
// Works on synthetic days and on recorded subsets alike, so the two can be compared on the same measures.
//
//   market_stats DIR SYM[,SYM...]      reads DIR/<SYM>_ITCH50.bin; the first symbol is the correlation leader
//
// Prints Markdown. Everything is measured 09:31-15:59:
//   spread      time-weighted, in ticks, and the share of time it is one tick
//   depth       time-weighted displayed shares at the touch, mean of both sides
//   cancel/trade  (partial cancels + deletes) / executions of displayed orders, by message; a replace counts as a delete
//   vol         annualised (252 days) from 1-minute mid returns
//   corr        1-minute mid returns against the leader's; lead = corr(leader's 1 s return now, own return over the
//               NEXT second), and "lag" the reverse
//   markout     mid 10 s after each displayed execution against the traded price, in ticks, signed for the RESTING
//               side: negative means the resting order lost, i.e. adverse selection beats the half-spread
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "domain/market_data/order_book.hpp"

namespace {
using namespace qa;

constexpr std::int64_t kFrom = (9 * 3600 + 31 * 60) * kNsPerSec, kTo = (15 * 3600 + 59 * 60) * kNsPerSec;

struct Stats {
    OrderBook book{Price{100}};
    std::int64_t last{0};
    double time{0}, spread_t{0}, one_tick_t{0}, depth_t{0};
    std::uint64_t messages{0}, submits{0}, cancels{0}, trades{0}, crossed{0};
    std::int64_t volume{0};
    std::vector<double> half_hour_volume = std::vector<double>(13, 0.0);
    std::vector<double> sec_mid;  // mid at each whole second from kFrom
    struct Fill { std::int64_t ts; double px; int side; };
    std::vector<Fill> fills;

    void on_event(const MarketEvent& e) {
        const std::int64_t t = e.ts.ns;
        const BookTop top = book.top();
        const bool ok = top.two_sided() && !top.crossed();
        if (last >= kFrom && t <= kTo && ok) {
            const double dt = static_cast<double>(t - last) * 1e-9;
            const auto sp = static_cast<double>((top.ask - top.bid).v) / 100.0;
            time += dt;
            spread_t += dt * sp;
            if (sp < 1.5) one_tick_t += dt;
            depth_t += dt * 0.5 * static_cast<double>(top.bid_qty.v + top.ask_qty.v);
        }
        if (ok) while (kFrom + static_cast<std::int64_t>(sec_mid.size()) * kNsPerSec <= std::min(t, kTo))
            sec_mid.push_back(0.5 * static_cast<double>(top.bid.v + top.ask.v));
        last = t;
        const std::int64_t open = 34'200 * kNsPerSec;
        if ((e.type == MarketEventType::Execute || e.type == MarketEventType::ExecuteHidden) && t >= open && t < 57'600 * kNsPerSec)
            half_hour_volume[static_cast<std::size_t>((t - open) / (1800 * kNsPerSec))] += static_cast<double>(e.qty.v);
        if (t < kFrom || t > kTo) return;
        ++messages;
        switch (e.type) {
            case MarketEventType::Submit: ++submits; break;
            case MarketEventType::PartialCancel: case MarketEventType::Delete: ++cancels; break;
            case MarketEventType::Execute:
                ++trades; volume += e.qty.v;
                fills.push_back({t, static_cast<double>(e.price.v), e.side == Side::Buy ? 1 : -1});
                break;
            default: break;
        }
    }
    void on_level_delta(Side s, Price p, Qty d) { book.add(s, p, d); }
    void on_message_end(Timestamp) { const BookTop t = book.top(); if (t.two_sided() && t.crossed()) ++crossed; }
};

std::vector<double> returns(const std::vector<double>& mid, std::size_t step) {
    std::vector<double> r;
    for (std::size_t i = step; i < mid.size(); i += step) r.push_back(std::log(mid[i] / mid[i - step]));
    return r;
}
double corr(const std::vector<double>& x, const std::vector<double>& y, std::size_t lag) {  // x[i] with y[i + lag]
    const std::size_t n = std::min(x.size(), y.size()) - lag;
    double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
    for (std::size_t i = 0; i < n; ++i) { const double a = x[i], b = y[i + lag]; sx += a; sy += b; sxx += a * a; syy += b * b; sxy += a * b; }
    const double m = static_cast<double>(n), d = std::sqrt((sxx - sx * sx / m) * (syy - sy * sy / m));
    return d > 0 ? (sxy - sx * sy / m) / d : 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: market_stats DIR SYM[,SYM...]\n"); return 1; }
    std::vector<std::string> names;
    std::stringstream ss(argv[2]);
    for (std::string t; std::getline(ss, t, ',');) names.push_back(t);
    std::vector<double> lead_mid;
    std::string shape;
    std::uint64_t crossed = 0;
    std::printf("| Symbol | Book events | Spread, ticks | One tick, %% of time | Touch depth, shares | Cancel/trade | Volume, m | Vol, %%/yr | Corr 1 min | Lead 1 s | Lag 1 s | Markout 10 s, ticks |\n");
    std::printf("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
    for (const auto& n : names) {
        Stats s;
        itch::EventSource<Stats> src(s, 1 << 17);
        std::uint64_t bad = 0;
        try {
            itch::read_binary_file(std::string(argv[1]) + "/" + n + "_ITCH50.bin", [&](const std::uint8_t* m, std::size_t len) { bad += src.on_message(m, len) ? 0 : 1; });
        } catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
        if (bad > 0 || s.sec_mid.size() < 120 || s.time <= 0) { std::fprintf(stderr, "%s: %llu malformed messages or no session\n", n.c_str(), static_cast<unsigned long long>(bad)); return 1; }
        if (lead_mid.empty()) lead_mid = s.sec_mid;
        crossed += s.crossed;
        const auto m1 = returns(s.sec_mid, 60);
        double v = 0;
        for (double x : m1) v += x * x;
        v = std::sqrt(v / static_cast<double>(m1.size()) * 390 * 252) * 100;
        double mk = 0;
        std::size_t cnt = 0;
        for (const auto& f : s.fills) {
            const auto i = static_cast<std::size_t>((f.ts - kFrom) / kNsPerSec) + 10;
            if (i < s.sec_mid.size()) { mk += f.side * (s.sec_mid[i] - f.px) / 100.0; ++cnt; }
        }
        const auto l1 = returns(lead_mid, 1), o1 = returns(s.sec_mid, 1);
        std::printf("| %s | %llu | %.2f | %.0f | %.0f | %.1f | %.2f | %.0f | %.2f | %.2f | %.2f | %.2f |\n", n.c_str(), static_cast<unsigned long long>(s.messages), s.spread_t / s.time,
                    100 * s.one_tick_t / s.time, s.depth_t / s.time, static_cast<double>(s.cancels) / static_cast<double>(std::max<std::uint64_t>(1, s.trades)),
                    static_cast<double>(s.volume) / 1e6, v, corr(returns(lead_mid, 60), m1, 0), corr(l1, o1, 1), corr(o1, l1, 1), cnt > 0 ? mk / static_cast<double>(cnt) : 0);
        double tot = 0;
        for (double x : s.half_hour_volume) tot += x;
        shape += "| " + n + " |";
        for (double x : s.half_hour_volume) { char b[16]; std::snprintf(b, sizeof b, " %.1f |", 100 * x / tot); shape += b; }
        shape += "\n";
    }
    std::printf("\nMessages that left the book crossed: %llu\n\nShare of volume per half hour from 09:30, %%:\n\n| Symbol |", static_cast<unsigned long long>(crossed));
    for (int i = 0; i < 13; ++i) std::printf(" %02d:%02d |", 9 + (i + 1) / 2, i % 2 == 0 ? 30 : 0);
    std::printf("\n|");
    for (int i = 0; i < 14; ++i) std::printf(" --- |");
    std::printf("\n%s", shape.c_str());
    return crossed == 0 ? 0 : 1;
}
