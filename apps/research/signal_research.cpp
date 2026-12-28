// Signal research: how well do order-book features predict the next few seconds of price movement?
//
//   signal_research --root data/itch/subsets --days 20190730,20190130,20191230
//                   [--symbols AAPL,MSFT,INTC,CSCO,AMD,QQQ] [--lambda 0.01] [--out models/]
//
// For every symbol-day it replays the ITCH subset through the same SignalFeatures class the trading
// engine uses, samples the features every 100 ms from 09:35 to 15:55, and labels each sample with the
// mid change 1 s and 5 s later (in ticks). Then, leaving one day out at a time, it fits a ridge
// regression on the other days and reports out-of-sample fit on the held-out day. It also fits each
// feature set on all days and writes the models.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "adapters/inbound/config/signal_model_file.hpp"
#include "adapters/inbound/itch/itch_events.hpp"
#include "domain/market_data/order_book.hpp"
#include "domain/pricing/signal.hpp"

using namespace qa;
namespace fs = std::filesystem;

namespace {

struct Row {
    std::array<float, kFeatureCount> f;
    float y1, y5;        // forward mid change in ticks
    std::uint8_t symbol;
};

struct Sampler {
    OrderBook book{Price{100}};
    SignalFeatures sig;
    BookTop last{};
    std::vector<std::int64_t> ts;
    std::vector<double> mid;  // ticks
    std::vector<FeatureVector> feats;
    std::int64_t next_sample{(9 * 3600 + 35 * 60) * kNsPerSec};
    const std::int64_t end_ns{(15 * 3600 + 55 * 60) * kNsPerSec};

    void on_event(const MarketEvent& e) noexcept { sig.on_market_event(e); }
    void on_level_delta(Side s, Price p, Qty d) noexcept { book.add(s, p, d); }
    void on_message_end(Timestamp t) {
        const BookTop top = book.top();
        if (!top.two_sided() || top.crossed()) return;
        const bool changed = top.bid != last.bid || top.ask != last.ask || top.bid_qty != last.bid_qty || top.ask_qty != last.ask_qty;
        if (changed) {
            sig.on_book(t, top, depth_n(book, Side::Buy, top.bid, top.bid_qty, 3), depth_n(book, Side::Sell, top.ask, top.ask_qty, 3), Price{100});
            last = top;
        }
        if (t.ns >= next_sample && t.ns <= end_ns && sig.ready()) {
            ts.push_back(t.ns);
            mid.push_back(0.5 * static_cast<double>(top.bid.v + top.ask.v) / 100.0);
            feats.push_back(sig.values());
            while (next_sample <= t.ns) next_sample += 100 * kNsPerMs;
        }
    }
};

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> v;
    std::stringstream ss(s);
    for (std::string t; std::getline(ss, t, ',');) if (!t.empty()) v.push_back(t);
    return v;
}

// Mid change from sample i to the first sample at or after ts[i] + h.
bool label(const Sampler& s, std::size_t i, std::int64_t h, float& out) {
    const auto it = std::lower_bound(s.ts.begin() + static_cast<std::ptrdiff_t>(i), s.ts.end(), s.ts[i] + h);
    if (it == s.ts.end()) return false;
    out = static_cast<float>(s.mid[static_cast<std::size_t>(it - s.ts.begin())] - s.mid[i]);
    return true;
}

// Ridge regression on standardised features. Returns a model in raw feature units.
SignalModel fit(const std::vector<const Row*>& rows, const std::vector<int>& use, bool five_s, double lambda) {
    const int k = static_cast<int>(use.size());
    std::vector<double> mu(static_cast<std::size_t>(k), 0), sd(static_cast<std::size_t>(k), 0);
    double ybar = 0;
    for (const Row* r : rows) {
        for (int j = 0; j < k; ++j) mu[static_cast<std::size_t>(j)] += r->f[static_cast<std::size_t>(use[static_cast<std::size_t>(j)])];
        ybar += five_s ? r->y5 : r->y1;
    }
    const double n = static_cast<double>(rows.size());
    for (auto& m : mu) m /= n;
    ybar /= n;
    for (const Row* r : rows)
        for (int j = 0; j < k; ++j) {
            const double d = r->f[static_cast<std::size_t>(use[static_cast<std::size_t>(j)])] - mu[static_cast<std::size_t>(j)];
            sd[static_cast<std::size_t>(j)] += d * d;
        }
    for (auto& s : sd) s = std::sqrt(s / n) + 1e-12;
    // A = Z'Z/n + lambda I, b = Z'y/n
    std::vector<double> A(static_cast<std::size_t>(k * k), 0), b(static_cast<std::size_t>(k), 0);
    std::vector<double> z(static_cast<std::size_t>(k));
    for (const Row* r : rows) {
        for (int j = 0; j < k; ++j)
            z[static_cast<std::size_t>(j)] = (r->f[static_cast<std::size_t>(use[static_cast<std::size_t>(j)])] - mu[static_cast<std::size_t>(j)]) / sd[static_cast<std::size_t>(j)];
        const double y = (five_s ? r->y5 : r->y1) - ybar;
        for (int a = 0; a < k; ++a) {
            b[static_cast<std::size_t>(a)] += z[static_cast<std::size_t>(a)] * y;
            for (int c = 0; c < k; ++c) A[static_cast<std::size_t>(a * k + c)] += z[static_cast<std::size_t>(a)] * z[static_cast<std::size_t>(c)];
        }
    }
    for (auto& v : A) v /= n;
    for (auto& v : b) v /= n;
    for (int a = 0; a < k; ++a) A[static_cast<std::size_t>(a * k + a)] += lambda;
    // Gaussian elimination with partial pivoting.
    for (int c = 0; c < k; ++c) {
        int p = c;
        for (int r = c + 1; r < k; ++r) if (std::fabs(A[static_cast<std::size_t>(r * k + c)]) > std::fabs(A[static_cast<std::size_t>(p * k + c)])) p = r;
        for (int j = 0; j < k; ++j) std::swap(A[static_cast<std::size_t>(c * k + j)], A[static_cast<std::size_t>(p * k + j)]);
        std::swap(b[static_cast<std::size_t>(c)], b[static_cast<std::size_t>(p)]);
        for (int r = c + 1; r < k; ++r) {
            const double m = A[static_cast<std::size_t>(r * k + c)] / A[static_cast<std::size_t>(c * k + c)];
            for (int j = c; j < k; ++j) A[static_cast<std::size_t>(r * k + j)] -= m * A[static_cast<std::size_t>(c * k + j)];
            b[static_cast<std::size_t>(r)] -= m * b[static_cast<std::size_t>(c)];
        }
    }
    std::vector<double> beta(static_cast<std::size_t>(k));
    for (int r = k - 1; r >= 0; --r) {
        double s = b[static_cast<std::size_t>(r)];
        for (int j = r + 1; j < k; ++j) s -= A[static_cast<std::size_t>(r * k + j)] * beta[static_cast<std::size_t>(j)];
        beta[static_cast<std::size_t>(r)] = s / A[static_cast<std::size_t>(r * k + r)];
    }
    SignalModel m;
    m.enabled = true;
    m.horizon_s = five_s ? 5.0 : 1.0;
    m.intercept = ybar;
    for (int j = 0; j < k; ++j) {
        const double w = beta[static_cast<std::size_t>(j)] / sd[static_cast<std::size_t>(j)];
        m.weights[static_cast<std::size_t>(use[static_cast<std::size_t>(j)])] = w;
        m.intercept -= w * mu[static_cast<std::size_t>(j)];
    }
    return m;
}

struct Score { double r2{0}, corr{0}, hit{0}, n_hit{0}, up_mean{0}, down_mean{0}; std::size_t n{0}; };

Score score(const std::vector<const Row*>& rows, const SignalModel& m, bool five_s) {
    double sy = 0, sp = 0, syy = 0, spp = 0, syp = 0, sse = 0, hit = 0, nh = 0, up = 0, nup = 0, dn = 0, ndn = 0;
    for (const Row* r : rows) {
        FeatureVector f{};
        for (int j = 0; j < kFeatureCount; ++j) f[static_cast<std::size_t>(j)] = r->f[static_cast<std::size_t>(j)];
        const double p = m.predict_ticks(f), y = five_s ? r->y5 : r->y1;
        sy += y; sp += p; syy += y * y; spp += p * p; syp += y * p; sse += (y - p) * (y - p);
        if (std::fabs(p) >= 0.25 && y != 0) { nh += 1; hit += (p > 0) == (y > 0); }
        if (p >= 0.25) { up += y; nup += 1; }
        if (p <= -0.25) { dn += y; ndn += 1; }
    }
    const double n = static_cast<double>(rows.size());
    Score s;
    s.n = rows.size();
    const double vy = syy / n - (sy / n) * (sy / n), vp = spp / n - (sp / n) * (sp / n);
    s.r2 = 1.0 - (sse / n) / vy;
    s.corr = (syp / n - (sy / n) * (sp / n)) / std::sqrt(vy * vp + 1e-18);
    s.hit = nh > 0 ? hit / nh : 0;
    s.n_hit = nh;
    s.up_mean = nup > 0 ? up / nup : 0;
    s.down_mean = ndn > 0 ? dn / ndn : 0;
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const fs::path root = a.count("--root") ? a["--root"] : "data/itch/subsets";
    const auto days = split(a.count("--days") ? a["--days"] : "20190730,20190130,20191230");
    const auto syms = split(a.count("--symbols") ? a["--symbols"] : "AAPL,MSFT,INTC,CSCO,AMD,QQQ");
    const double lambda = a.count("--lambda") ? std::stod(a["--lambda"]) : 0.01;
    const fs::path out = a.count("--out") ? a["--out"] : "models";
    fs::create_directories(out);

    // ---- build the sample sets per day
    std::map<std::string, std::vector<Row>> by_day;
    for (const auto& d : days) {
        for (std::size_t si = 0; si < syms.size(); ++si) {
            const fs::path file = root / d / (syms[si] + "_ITCH50.bin");
            Sampler s;
            itch::EventSource<Sampler> src(s);
            itch::read_binary_file(file.string(), [&](const std::uint8_t* m, std::size_t n) { src.on_message(m, n); });
            auto& rows = by_day[d];
            for (std::size_t i = 0; i < s.ts.size(); ++i) {
                Row r{};
                if (!label(s, i, kNsPerSec, r.y1) || !label(s, i, 5 * kNsPerSec, r.y5)) continue;
                for (int j = 0; j < kFeatureCount; ++j) r.f[static_cast<std::size_t>(j)] = static_cast<float>(s.feats[i][static_cast<std::size_t>(j)]);
                r.symbol = static_cast<std::uint8_t>(si);
                rows.push_back(r);
            }
            std::fprintf(stderr, "%s %-5s %zu samples\n", d.c_str(), syms[si].c_str(), s.ts.size());
        }
    }

    // ---- univariate correlations, all days pooled
    std::printf("\nUnivariate correlation with the 5 s forward mid change (all days pooled):\n");
    for (int j = 0; j < kFeatureCount; ++j) {
        std::vector<const Row*> all;
        for (auto& [d, rows] : by_day) for (auto& r : rows) all.push_back(&r);
        SignalModel m;
        m.clamp_ticks = 1e9;
        m.weights[static_cast<std::size_t>(j)] = 1.0;
        std::printf("  %-14s corr %+.3f\n", kFeatureNames[j], score(all, m, true).corr);
    }

    // ---- leave-one-day-out
    const std::vector<std::pair<std::string, std::vector<int>>> sets = {
        {"imbalance only", {kImb1}},
        {"book (imb1, imb1_one_tick, imb3, spread)", {kImb1, kImb1OneTick, kImb3, kSpreadExtra}},
        {"microprice only", {kMicroDev}},
        {"imbalance + microprice", {kImb1, kMicroDev}},
        {"all features", {kImb1, kImb1OneTick, kImb3, kOfiFast, kOfiSlow, kTfiFast, kTfiSlow, kMomentum, kSpreadExtra, kMicroDev}},
    };
    for (bool five_s : {false, true}) {
        std::printf("\nHorizon %s: out-of-sample (each day predicted by a model fitted on the other days)\n", five_s ? "5 s" : "1 s");
        std::printf("  %-42s %-9s %8s %7s %7s %10s %10s\n", "feature set", "test day", "R2", "corr", "hit", "y|pred>+.25", "y|pred<-.25");
        for (const auto& [name, use] : sets) {
            for (const auto& test : days) {
                std::vector<const Row*> train, tst;
                for (auto& [d, rows] : by_day) for (auto& r : rows) (d == test ? tst : train).push_back(&r);
                const SignalModel m = fit(train, use, five_s, lambda);
                const Score sc = score(tst, m, five_s);
                std::printf("  %-42s %-9s %8.4f %7.3f %7.3f %10.3f %10.3f\n", name.c_str(), test.c_str(), sc.r2, sc.corr, sc.hit,
                            sc.up_mean, sc.down_mean);
                if (name == "all features") {
                    config::save_signal_model((out / ("signal_" + std::string(five_s ? "5s" : "1s") + "_without_" + test + ".txt")).string(), m,
                                              "ridge on all features, fitted without " + test);
                }
            }
        }
        // Final model on all days (frozen for the fresh-day test).
        std::vector<const Row*> all;
        for (auto& [d, rows] : by_day) for (auto& r : rows) all.push_back(&r);
        const SignalModel m = fit(all, sets.back().second, five_s, lambda);
        config::save_signal_model((out / ("signal_" + std::string(five_s ? "5s" : "1s") + "_all_days.txt")).string(), m,
                                  "ridge on all features, fitted on " + a["--days"]);
        std::printf("  coefficients on all days (ticks per unit):");
        for (int j = 0; j < kFeatureCount; ++j) std::printf(" %s=%+.4f", kFeatureNames[j], m.weights[static_cast<std::size_t>(j)]);
        std::printf("\n");
    }
    return 0;
}
