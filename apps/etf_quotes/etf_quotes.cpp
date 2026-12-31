// Runs the ETF study (docs/ETF.md) on one recorded day and prints one CSV line per result. Simulation only.
//
//   etf_quotes DAY_FOLDER --pairs QQQ:SQQQ:-3,QQQ:XLK:0 --windows-ms 100,1000 --margins 1,2 --holds-s 10,60
//              --latencies-us 50,200 --horizons-ms 10,100 --ticks 0.5,1 [--fills 1]
//
// Beta 0 = estimated. DAY_FOLDER holds SYM_ITCH50.bin (Nasdaq ITCH 5.0) or, for tests, SYM.csv with lines
// "Q,ts_ns,bid,bid_qty,ask,ask_qty" (touch) and "E,ts_ns,price,qty,B|S" (execution of a resting order); prices USD x 10^4.
#include <array>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "apps/etf_quotes/information.hpp"
#include "apps/etf_quotes/lag_rule.hpp"
#include "apps/etf_quotes/touch_series.hpp"
#include "domain/market_data/order_book.hpp"

namespace {
using namespace qa;
using namespace qa::etf;

constexpr std::int64_t kKeepFrom = (9 * 60 + 30) * kMinute, kKeepTo = 16 * 60 * kMinute;

// Keeps the touch after every message that changes it, and the visible executions at the touch.
struct Recorder {
    Series& out;
    OrderBook book;
    Touch last;

    void on_event(const MarketEvent& e) {
        if (e.type != MarketEventType::Execute || e.ts.ns < kKeepFrom || e.ts.ns >= kKeepTo) return;
        const BookTop t = book.top();
        if (e.trade_price() != (e.side == Side::Buy ? t.bid : t.ask)) return;
        out.executions.push_back({e.ts.ns, static_cast<std::int32_t>(e.price.v), static_cast<std::int32_t>(e.qty.v), e.side == Side::Buy});
    }
    void on_level_delta(Side s, Price p, Qty d) { book.add(s, p, d); }
    void on_message_end(Timestamp ts) {
        const BookTop b = book.top();
        Touch t{ts.ns, 0, 0, 0, 0};
        if (!b.bid.is_none()) { t.bid = static_cast<std::int32_t>(b.bid.v); t.bid_qty = static_cast<std::int32_t>(b.bid_qty.v); }
        if (!b.ask.is_none()) { t.ask = static_cast<std::int32_t>(b.ask.v); t.ask_qty = static_cast<std::int32_t>(b.ask_qty.v); }
        if (t.bid == last.bid && t.ask == last.ask && t.bid_qty == last.bid_qty && t.ask_qty == last.ask_qty) return;
        last = t;
        if (ts.ns < kKeepTo) {
            if (ts.ns < kKeepFrom) out.touches.clear();  // before the open only the latest state matters
            out.set(t);
        }
    }
};

Series read_itch(const std::string& file) {
    Series s;
    Recorder rec{s, OrderBook{}, Touch{}};
    itch::EventSource<Recorder> source(rec, 1 << 18);
    std::size_t rejected = 0;
    itch::read_binary_file(file, [&](const std::uint8_t* m, std::size_t n) {
        if (n > 19 && m[0] == 'R') s.listed = static_cast<char>(m[19]);
        rejected += !source.on_message(m, n);
    });
    // A refused message would leave a wrong book behind, silently.
    if (rejected > 0) throw std::runtime_error(std::to_string(rejected) + " messages refused in " + file);
    return s;
}

std::vector<std::string> split(const std::string& text, char by) {
    std::vector<std::string> out;
    std::stringstream in(text);
    for (std::string x; std::getline(in, x, by);) out.push_back(x);
    return out;
}

Series read_csv(const std::string& file) {
    Series s;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        const auto c = split(line, ',');
        const auto n = [&](std::size_t i) { return static_cast<std::int32_t>(std::stol(c.at(i))); };
        const std::int64_t ts = std::stoll(c.at(1));
        if (c[0] == "Q") s.set({ts, n(2), n(3), n(4), n(5)});
        else s.executions.push_back({ts, n(2), n(3), c.at(4) == "B"});
    }
    return s;
}

Series read_fund(const std::filesystem::path& folder, const std::string& sym) {
    const auto itch = folder / (sym + "_ITCH50.bin"), csv = folder / (sym + ".csv");
    Series s = std::filesystem::exists(itch) ? read_itch(itch.string()) : std::filesystem::exists(csv) ? read_csv(csv.string()) : Series{};
    if (s.touches.empty()) throw std::runtime_error("no quotes for " + sym + " in " + folder.string());
    s.touches.shrink_to_fit();
    return s;
}

struct Options {
    std::map<std::string, std::string> raw;
    [[nodiscard]] std::vector<double> numbers(const std::string& key) const {
        std::vector<double> out;
        for (const auto& x : split(raw.at(key), ',')) out.push_back(std::stod(x));
        return out;
    }
    [[nodiscard]] bool has(const std::string& key) const { return raw.contains(key); }
};

void describe(const std::string& sym, const Series& s) {
    Cursor c(s);
    double spread = 0, bps = 0, size = 0;
    long n = 0;
    for (std::int64_t t = kStart; t < kStop; t += kSecond) {
        const Touch& q = c.at(t);
        if (!q.valid()) continue;
        ++n;
        spread += q.spread() / kTick;
        bps += q.spread() / q.mid() * 1e4;
        size += (q.bid_qty + q.ask_qty) / 2.0;
    }
    std::printf("S,%s,%c,%zu,%.4f,%.4f,%.1f,%.4f\n", sym.c_str(), s.listed, s.touches.size(), spread / static_cast<double>(n),
                bps / static_cast<double>(n), size / static_cast<double>(n), c.at(kStop).mid() / 1e4);
}

void run_trades(const std::string& name, const Series& l, const Series& f, const Beta& beta, const Options& o) {
    for (const double w : o.numbers("--windows-ms")) {
        const auto sig = signals(l, f, beta, static_cast<std::int64_t>(w * 1e6));
        for (const double m : o.numbers("--margins")) for (const double h : o.numbers("--holds-s")) for (const bool pair : {false, true})
            for (const double lat : o.numbers("--latencies-us")) {
                std::vector<Fill> log;
                const Account a = trade(l, f, sig, {m, static_cast<std::int64_t>(h * 1e9), pair, static_cast<std::int64_t>(lat * 1e3)}, &log);
                const std::string key = name + "," + std::to_string(static_cast<long>(w)) + "," + std::to_string(static_cast<int>(m)) + "," +
                                        std::to_string(static_cast<long>(h)) + "," + (pair ? "pair" : "single") + "," + std::to_string(static_cast<long>(lat));
                std::printf("A,%s,%.6f,%.6f,%.6f,%lld,%lld,%d,%d\n", key.c_str(), static_cast<double>(a.cash) / 1e4, a.at_mid / 1e4, a.fees / 1e4,
                            static_cast<long long>(a.shares), static_cast<long long>(a.forced), a.attempts, a.round_trips);
                if (o.has("--fills"))
                    for (const Fill& x : log)
                        std::printf("F,%s,%lld,%d,%lld,%d\n", key.c_str(), static_cast<long long>(x.ts), x.leg, static_cast<long long>(x.signed_qty), x.price);
            }
    }
}

void print_prediction(const std::string& name, const Series& l, const Series& f, const Options& o) {
    for (const double h : o.numbers("--horizons-ms")) {
        const Sums s = prediction(l, f, static_cast<std::int64_t>(h * 1e6));
        std::printf("P,%s,%ld,%lld,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g\n", name.c_str(), static_cast<long>(h), static_cast<long long>(s.n), s.yy, s.aa, s.bb,
                    s.ab, s.ay, s.by);
    }
}

void run_adverse(const std::string& name, const Series& l, const Series& f, const Beta& beta, const Options& o) {
    const auto t = o.numbers("--ticks");
    const std::array<double, 2> ticks{t.at(0), t.at(1)};
    for (const double w : o.numbers("--pull-windows-ms")) {
        const auto r = adverse_selection(l, f, beta, static_cast<std::int64_t>(w * 1e6), ticks);
        for (std::size_t i = 0; i < r.size(); ++i)
            std::printf("M,%s,%ld,%g,%lld,%.6f\n", name.c_str(), static_cast<long>(w), i == 0 ? 0.0 : ticks[i - 1], static_cast<long long>(r[i].shares),
                        r[i].worth / 1e4);
    }
}

int run(int argc, char** argv) {
    if (argc < 2) throw std::runtime_error("usage: etf_quotes DAY_FOLDER --pairs A:B:BETA,... (see the top of etf_quotes.cpp)");
    Options o;
    for (int i = 2; i + 1 < argc; i += 2) o.raw[argv[i]] = argv[i + 1];
    std::map<std::string, Series> funds;
    for (const auto& p : split(o.raw.at("--pairs"), ',')) {
        const auto x = split(p, ':');
        for (const auto& sym : {x.at(0), x.at(1)})
            if (!funds.contains(sym)) describe(sym, funds.emplace(sym, read_fund(argv[1], sym)).first->second);
        const Series &l = funds.at(x[0]), &f = funds.at(x[1]);
        const Beta beta(l, f, std::stod(x.at(2)));
        const std::string name = x[0] + "," + x[1];
        if (o.has("--latencies-us")) run_trades(name, l, f, beta, o);
        if (o.has("--horizons-ms")) {
            print_prediction(name, l, f, o);
            print_prediction(x[1] + "," + x[0], f, l, o);
        }
        if (o.has("--ticks")) run_adverse(name, l, f, beta, o);
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "etf_quotes: %s\n", e.what());
        return 1;
    }
}
