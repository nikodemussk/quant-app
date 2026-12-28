// Multi-symbol synthetic market: one ITCH 5.0 BinaryFILE per symbol, for the demo and for pipeline tests.
//
//   synth_market --root data/synthetic/20190130 [--seed 42] [--rate 1.0] [--symbols ZSIDX,ZSBNK,...]
//
// Writes <root>/<SYM>_ITCH50.bin (mm_engine --root, backtest --portfolio) and <root>/instruments.csv
// (warm path --instruments). All tickers start with ZS and are invented.
//
// THIS IS A TEST FIXTURE, NOT A MARKET. The strategy's PnL on it is not evidence that the strategy makes
// money: the adverse selection, queue sizes and order flow are whatever the constants below say they are.
//
// Model, per symbol:
//  - Latent value = beta x a market factor shared by all symbols + the symbol's own random walk. The index ETF
//    (ZSIDX) follows the factor at once; the others follow a smoothed copy (2 s), and the ETF's
//    book clears stale orders four times as fast, so the ETF leads.
//  - Liquidity providers post at or behind floor(value - h) / ceil(value + h) ticks. h = 0 gives one-tick names
//    with deep queues; larger h gives names that trade wider. Each resting order has a constant cancel hazard.
//  - When value moves through a level, orders there become stale: they are cancelled quickly or sniped.
//  - Market orders arrive at random; a share of them trade toward the latent value.
//  - All rates follow a U shape over the day; volatility is highest at the open.
//  - 08:00-09:30 is a thin premarket; opening and closing cross prints are 'Q' messages.
// Deterministic: same seed, same bytes. A symbol's file does not depend on which other symbols are generated.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr std::int64_t kSec = 1'000'000'000LL;
constexpr double kPremarket = 8 * 3600, kOpen = 9.5 * 3600, kClose = 16 * 3600;
constexpr std::int64_t kTick = 100;  // $0.01 in ITCH price units
constexpr double kStep = 0.1;        // seconds between moves of the latent values

struct Spec {
    const char* sym;
    const char* name;
    double price_usd;
    double beta;
    double idio_daily;    // own volatility per day, as a fraction
    double half_spread;   // h, in ticks
    double adds_per_s;    // limit orders per second at midday
    double cancel_hazard; // per resting order per second at midday
    double trades_per_s;  // market orders per second at midday
    double lots_p;        // order size: geometric lots, larger p = smaller orders
};
// The index ETF comes first: it is the leader in the portfolio backtest.
constexpr std::array<Spec, 8> kSpecs{{
    {"ZSIDX", "Synthetic Index ETF",  60.0, 1.0, 0.0005, 0.0, 9.0, 0.055, 0.30, 0.25},
    {"ZSBNK", "Synthetic Bank",       28.0, 1.1, 0.0080, 0.0, 5.0, 0.040, 0.16, 0.25},
    {"ZSTEL", "Synthetic Telecom",    35.0, 0.6, 0.0070, 0.0, 4.0, 0.035, 0.12, 0.28},
    {"ZSCAR", "Synthetic Motors",      9.0, 1.2, 0.0120, 0.0, 4.0, 0.020, 0.12, 0.18},
    {"ZSOIL", "Synthetic Energy",     45.0, 0.9, 0.0090, 0.0, 4.5, 0.050, 0.15, 0.33},
    {"ZSCHP", "Synthetic Chips",      50.0, 1.5, 0.0120, 0.0, 6.0, 0.060, 0.22, 0.35},
    {"ZSBIO", "Synthetic Biotech",   140.0, 1.0, 0.0140, 0.8, 5.0, 0.090, 0.12, 0.60},
    {"ZSNET", "Synthetic Networks",  180.0, 1.3, 0.0110, 1.4, 6.0, 0.090, 0.15, 0.60},
}};
constexpr double kMarketDaily = 0.009;  // market factor volatility per day

// Own distributions: the std:: ones differ between standard libraries, which would break "same seed, same bytes".
struct Rng {
    std::mt19937_64 g;
    explicit Rng(std::uint64_t seed) : g(seed) {}
    double u() { return static_cast<double>(g() >> 11) * 0x1.0p-53; }
    double expo(double rate) { return -std::log(1.0 - u()) / rate; }
    double normal() { return std::sqrt(-2.0 * std::log(1.0 - u())) * std::cos(6.283185307179586 * u()); }
    int geom(double p, int cap) { int k = 1; while (k < cap && u() > p) ++k; return k; }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(u() * static_cast<double>(n)); }
};

// Position in the trading day, 0 at the open and 1 at the close.
double day_frac(double t) { return std::clamp((t - kOpen) / (kClose - kOpen), 0.0, 1.0); }
// Activity, 1 at midday; about 3 at the open and 3.5 into the close.
double activity(double t) {
    if (t < kOpen) return 0.15;
    const double x = day_frac(t);
    return 1.0 + 2.0 * std::exp(-x / 0.06) + 2.5 * std::exp(-(1.0 - x) / 0.05);
}
double vol_shape(double t) {
    if (t < kOpen) return 0.4;
    const double x = day_frac(t);
    return 0.85 + 1.2 * std::exp(-x / 0.07) + 0.3 * std::exp(-(1.0 - x) / 0.05);
}

const std::size_t kSteps = static_cast<std::size_t>((kClose - kPremarket) / kStep) + 2;

std::vector<double> random_walk(std::uint64_t seed, double daily) {
    Rng r(seed);
    std::vector<double> w(kSteps);
    const double per_step = daily / std::sqrt((kClose - kOpen) / kStep);
    double v = 0;
    for (std::size_t i = 0; i < kSteps; ++i) {
        w[i] = v;
        v += per_step * vol_shape(kPremarket + static_cast<double>(i) * kStep) * r.normal();
    }
    return w;
}

std::uint64_t name_seed(std::uint64_t seed, const char* s) {  // FNV-1a over the ticker
    std::uint64_t h = 1469598103934665603ULL ^ (seed * 0x9E3779B97F4A7C15ULL);
    for (; *s; ++s) h = (h ^ static_cast<std::uint8_t>(*s)) * 1099511628211ULL;
    return h;
}

struct Ord { std::uint64_t id; std::int64_t qty; };
struct Loc { bool buy; std::int64_t px; std::size_t live_idx; };

class Book {
public:
    Book(std::FILE* f, const Spec& s, std::uint16_t locate, std::uint64_t seed)
        : rng(seed), f_(f), spec_(s), locate_(locate), next_id_((std::uint64_t{locate} << 40) + 1) {
        std::memset(stock_, ' ', 8);
        std::memcpy(stock_, s.sym, std::strlen(s.sym));
    }
    Rng rng;
    std::int64_t now{0};
    std::map<std::int64_t, std::deque<Ord>, std::greater<>> bids;  // price in ticks
    std::map<std::int64_t, std::deque<Ord>> asks;
    std::uint64_t messages{0};
    std::int64_t last_trade{0};

    [[nodiscard]] std::size_t live() const { return live_.size(); }

    void system(char code) { std::uint8_t m[12]{}; head(m, 'S'); be16(m + 1, 0); m[11] = static_cast<std::uint8_t>(code); write(m, 12); }
    void directory() {
        std::uint8_t m[39]{}; head(m, 'R'); std::memcpy(m + 11, stock_, 8);
        m[19] = 'Q'; m[20] = 'N'; be32(m + 21, 100); m[25] = 'N'; m[26] = 'C'; m[27] = 'Z'; m[28] = ' '; m[29] = 'T'; m[30] = 'N'; m[31] = 'N'; m[32] = '1';
        write(m, 39);
    }
    void trading() { std::uint8_t m[25]{}; head(m, 'H'); std::memcpy(m + 11, stock_, 8); m[19] = 'T'; std::memset(m + 20, ' ', 5); write(m, 25); }
    void cross(char type, std::int64_t shares, std::int64_t px) {
        std::uint8_t m[40]{}; head(m, 'Q'); be64(m + 11, static_cast<std::uint64_t>(shares)); std::memcpy(m + 19, stock_, 8);
        be32(m + 27, price(px)); be64(m + 31, ++match_); m[39] = static_cast<std::uint8_t>(type); write(m, 40);
    }

    void add(bool buy, std::int64_t px, std::int64_t qty) {
        const std::uint64_t id = next_id_++;
        insert(id, buy, px, qty);
        std::uint8_t m[36]{}; head(m, 'A'); be64(m + 11, id); m[19] = buy ? 'B' : 'S'; be32(m + 20, static_cast<std::uint32_t>(qty));
        std::memcpy(m + 24, stock_, 8); be32(m + 32, price(px)); write(m, 36);
    }
    [[nodiscard]] std::uint64_t random_live() { return live_[rng.below(live_.size())]; }
    [[nodiscard]] Loc where(std::uint64_t id) const { return loc_.at(id); }

    void cancel(std::uint64_t id, bool may_be_partial) {
        const Loc l = loc_.at(id);
        Ord& o = find(id, l);
        if (may_be_partial && o.qty > 100 && rng.u() < 0.1) {
            const std::int64_t cut = 100 * std::max<std::int64_t>(1, o.qty / 200);
            o.qty -= cut;
            std::uint8_t m[23]{}; head(m, 'X'); be64(m + 11, id); be32(m + 19, static_cast<std::uint32_t>(cut)); write(m, 23);
            return;
        }
        erase(id, l);
        std::uint8_t m[19]{}; head(m, 'D'); be64(m + 11, id); write(m, 19);
    }
    void replace(std::uint64_t id, std::int64_t px) {
        const Loc l = loc_.at(id);
        const std::int64_t qty = find(id, l).qty;
        erase(id, l);
        const std::uint64_t nid = next_id_++;
        insert(nid, l.buy, px, qty);
        std::uint8_t m[35]{}; head(m, 'U'); be64(m + 11, id); be64(m + 19, nid); be32(m + 27, static_cast<std::uint32_t>(qty)); be32(m + 31, price(px)); write(m, 35);
    }

    // Market order: hits resting orders first in, first out, through at most `max_levels` prices. Never empties a side.
    void take(bool buy, std::int64_t qty, int max_levels) {
        if (rng.u() < 0.06) {  // a hidden order at the touch absorbs it
            const std::int64_t px = buy ? asks.begin()->first : bids.begin()->first;
            std::uint8_t m[44]{}; head(m, 'P'); m[19] = buy ? 'S' : 'B'; be32(m + 20, static_cast<std::uint32_t>(qty));
            std::memcpy(m + 24, stock_, 8); be32(m + 32, price(px)); be64(m + 36, ++match_); write(m, 44);
            return;
        }
        if (buy) sweep(asks, qty, max_levels); else sweep(bids, qty, max_levels);
    }

private:
    static void be16(std::uint8_t* p, std::uint32_t v) { p[0] = std::uint8_t(v >> 8); p[1] = std::uint8_t(v); }
    static void be32(std::uint8_t* p, std::uint32_t v) { be16(p, v >> 16); be16(p + 2, v & 0xFFFF); }
    static void be48(std::uint8_t* p, std::uint64_t v) { be16(p, std::uint32_t(v >> 32) & 0xFFFF); be32(p + 2, std::uint32_t(v)); }
    static void be64(std::uint8_t* p, std::uint64_t v) { be32(p, std::uint32_t(v >> 32)); be32(p + 4, std::uint32_t(v)); }
    static std::uint32_t price(std::int64_t ticks) { return static_cast<std::uint32_t>(ticks * kTick); }
    void head(std::uint8_t* m, char type) { m[0] = std::uint8_t(type); be16(m + 1, locate_); be48(m + 5, std::uint64_t(now)); }
    void write(const std::uint8_t* m, std::size_t n) {
        std::uint8_t pre[2]; be16(pre, std::uint32_t(n));
        std::fwrite(pre, 1, 2, f_); std::fwrite(m, 1, n, f_);
        ++messages;
    }
    void insert(std::uint64_t id, bool buy, std::int64_t px, std::int64_t qty) {
        if (buy) bids[px].push_back(Ord{id, qty}); else asks[px].push_back(Ord{id, qty});
        loc_[id] = Loc{buy, px, live_.size()};
        live_.push_back(id);
    }
    std::deque<Ord>& queue(const Loc& l) { return l.buy ? bids.find(l.px)->second : asks.find(l.px)->second; }
    Ord& find(std::uint64_t id, const Loc& l) {
        auto& q = queue(l);
        return *std::find_if(q.begin(), q.end(), [&](const Ord& o) { return o.id == id; });
    }
    void forget(std::uint64_t id) {
        const auto it = loc_.find(id);
        const std::size_t i = it->second.live_idx;
        live_[i] = live_.back();
        loc_[live_[i]].live_idx = i;
        live_.pop_back();
        loc_.erase(id);
    }
    void erase(std::uint64_t id, const Loc& l) {
        auto& q = queue(l);
        q.erase(std::find_if(q.begin(), q.end(), [&](const Ord& o) { return o.id == id; }));
        if (q.empty()) { if (l.buy) bids.erase(l.px); else asks.erase(l.px); }
        forget(id);
    }
    template <class Side>
    void sweep(Side& side, std::int64_t qty, int max_levels) {
        for (int lvl = 0; lvl < max_levels && qty > 0 && side.size() > 1; ++lvl) {
            const auto it = side.begin();
            auto& q = it->second;
            while (qty > 0 && !q.empty()) {
                Ord& o = q.front();
                const std::int64_t n = std::min(qty, o.qty);
                std::uint8_t m[31]{}; head(m, 'E'); be64(m + 11, o.id); be32(m + 19, std::uint32_t(n)); be64(m + 23, ++match_); write(m, 31);
                last_trade = it->first;
                qty -= n;
                o.qty -= n;
                if (o.qty == 0) { forget(o.id); q.pop_front(); }
            }
            if (q.empty()) side.erase(it);
        }
    }

    std::FILE* f_;
    const Spec& spec_;
    std::uint16_t locate_;
    std::uint64_t next_id_, match_{0};
    char stock_[8];
    std::unordered_map<std::uint64_t, Loc> loc_;
    std::vector<std::uint64_t> live_;
};

std::uint64_t generate(const std::filesystem::path& file, const Spec& s, std::uint16_t locate, std::uint64_t seed, double rate,
                       const std::vector<double>& market) {
    std::FILE* f = std::fopen(file.string().c_str(), "wb");
    if (f == nullptr) { std::fprintf(stderr, "cannot write %s\n", file.string().c_str()); std::exit(1); }
    const std::vector<double> own = random_walk(name_seed(seed, s.sym), s.idio_daily);
    Book b(f, s, locate, name_seed(seed + 1, s.sym));
    Rng& r = b.rng;
    const bool leader = &s == &kSpecs[0];
    const double follow = leader ? 1.0 : 1.0 - std::exp(-kStep / 2.0);
    const double base = s.price_usd * 100.0;  // ticks
    double seen_market = 0.0;
    const double react = leader ? 4.0 : 1.0;  // how fast stale orders leave
    const double informed = s.half_spread > 0 ? 0.85 : 0.5;  // wide names carry better-informed flow
    std::size_t step = 0;
    double value = base + 0.5;
    auto to_ns = [](double t) { return static_cast<std::int64_t>(t * 1e9); };
    auto best_buy = [&] { return static_cast<std::int64_t>(std::floor(value - s.half_spread)); };
    auto best_sell = [&] { return std::max(best_buy() + 1, static_cast<std::int64_t>(std::ceil(value + s.half_spread))); };
    auto lots = [&] { return 100 * static_cast<std::int64_t>(r.geom(s.lots_p, 30)); };
    // Where a new passive order goes: at or behind the providers' best price, never crossing.
    auto passive_price = [&](bool buy) {
        const std::int64_t back = r.u() < 0.45 ? 0 : r.geom(0.25, 12);
        if (buy) { const std::int64_t p = best_buy() - back; return b.asks.empty() ? p : std::min(p, b.asks.begin()->first - 1); }
        const std::int64_t p = best_sell() + back;
        return b.bids.empty() ? p : std::max(p, b.bids.begin()->first + 1);
    };

    double t = kPremarket;
    b.now = to_ns(t);
    b.system('O'); b.system('S'); b.directory(); b.trading();
    for (int i = 0; i < 60; ++i) { b.add(true, passive_price(true), lots()); b.add(false, passive_price(false), lots()); }
    bool opened = false;
    while (true) {
        const double act = activity(t) * rate;
        // Orders the latent value has moved through by more than a third of a tick.
        std::size_t stale_bids = 0, stale_asks = 0;
        for (const auto& [px, q] : b.bids) { if (static_cast<double>(px) <= value - s.half_spread + 0.35) break; stale_bids += q.size(); }
        for (const auto& [px, q] : b.asks) { if (static_cast<double>(px) >= value + s.half_spread - 0.35) break; stale_asks += q.size(); }
        const double l_add = s.adds_per_s * act;
        const double l_cancel = s.cancel_hazard * act * static_cast<double>(b.live());
        const double l_stale = 1.2 * react * static_cast<double>(stale_bids + stale_asks);
        const double l_trade = s.trades_per_s * act;
        const double l_snipe = stale_bids + stale_asks > 0 ? 0.8 * react : 0.0;
        const double total = l_add + l_cancel + l_stale + l_trade + l_snipe;
        const double grid = kPremarket + static_cast<double>(step + 1) * kStep;
        const double next = t + r.expo(total);
        if (!opened && std::min(next, grid) >= kOpen) {
            opened = true;
            b.now = to_ns(kOpen);
            b.system('Q');
            b.cross('O', 100 * (2000 + static_cast<std::int64_t>(r.below(3000))), b.bids.begin()->first);
        }
        if (next >= grid) {  // the latent value moves first; rates are memoryless, so redraw the wait
            t = grid;
            if (t >= kClose) break;
            ++step;
            seen_market += follow * (market[step] - seen_market);
            value = base * std::exp(s.beta * seen_market + own[step]) + 0.5;
            continue;
        }
        t = next;
        b.now = to_ns(t);
        double x = r.u() * total;
        if ((x -= l_add) < 0 || b.live() < 20 || b.bids.size() < 2 || b.asks.size() < 2) {
            const bool buy = b.bids.size() < 2 ? true : b.asks.size() < 2 ? false : r.u() < 0.5;
            b.add(buy, passive_price(buy), lots());
        } else if ((x -= l_cancel) < 0) {
            const std::uint64_t id = b.random_live();
            const Loc l = b.where(id);
            const std::size_t levels = l.buy ? b.bids.size() : b.asks.size();
            if (r.u() < 0.2) {
                const std::int64_t px = passive_price(l.buy);
                if (px != l.px) { b.replace(id, px); continue; }
            }
            if (levels > 2) b.cancel(id, true);
        } else if ((x -= l_stale) < 0) {
            const bool buy = r.below(stale_bids + stale_asks) < stale_bids;
            // The front level goes first; within it any order may leave.
            const auto& q = buy ? b.bids.begin()->second : b.asks.begin()->second;
            b.cancel(q[r.below(q.size())].id, false);
        } else if ((x -= l_trade) < 0) {
            const double mid = 0.5 * static_cast<double>(b.bids.begin()->first + b.asks.begin()->first);
            const bool buy = r.u() < informed ? value > mid : r.u() < 0.5;
            b.take(buy, 100 * r.geom(0.22, 60), 1);
        } else {
            b.take(stale_asks > 0, 100 * r.geom(0.05, 200), 1);
        }
    }
    b.now = to_ns(kClose);
    b.system('M');
    b.cross('C', 100 * (5000 + static_cast<std::int64_t>(r.below(10000))), b.last_trade);
    b.system('E');
    b.system('C');
    if (std::fclose(f) != 0) { std::fprintf(stderr, "write failed: %s\n", file.string().c_str()); std::exit(1); }
    return b.messages;
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    for (const auto& [k, v] : a)
        if (k != "--root" && k != "--seed" && k != "--rate" && k != "--symbols") { std::fprintf(stderr, "unknown option %s\n", k.c_str()); return 1; }
    if (argc % 2 == 0 || !a.count("--root")) {
        std::fprintf(stderr, "usage: synth_market --root DIR [--seed 42] [--rate 1.0] [--symbols ZSIDX,ZSBNK,...]\n");
        return 1;
    }
    const std::uint64_t seed = a.count("--seed") ? std::stoull(a["--seed"]) : 42;
    const double rate = a.count("--rate") ? std::stod(a["--rate"]) : 1.0;
    if (!(rate > 0 && rate <= 100)) { std::fprintf(stderr, "--rate must be in (0, 100]\n"); return 1; }
    std::vector<std::size_t> pick;
    if (a.count("--symbols")) {
        std::stringstream ss(a["--symbols"]);
        for (std::string t; std::getline(ss, t, ',');) {
            const auto it = std::find_if(kSpecs.begin(), kSpecs.end(), [&](const Spec& s) { return t == s.sym; });
            if (it == kSpecs.end()) { std::fprintf(stderr, "unknown synthetic symbol %s\n", t.c_str()); return 1; }
            pick.push_back(static_cast<std::size_t>(it - kSpecs.begin()));
        }
    } else {
        for (std::size_t i = 0; i < kSpecs.size(); ++i) pick.push_back(i);
    }
    const std::filesystem::path root = a["--root"];
    std::filesystem::create_directories(root);
    const std::vector<double> market = random_walk(name_seed(seed, "MARKET"), kMarketDaily);

    std::FILE* ref = std::fopen((root / "instruments.csv").string().c_str(), "w");
    if (ref == nullptr) { std::fprintf(stderr, "cannot write to %s\n", root.string().c_str()); return 1; }
    std::fprintf(ref, "# Invented instruments written by synth_market.\nsymbol,name,venue,currency,tick,lot,max_gross_usd\n");
    std::uint64_t total = 0;
    for (const std::size_t i : pick) {
        const Spec& s = kSpecs[i];
        const std::uint64_t n = generate(root / (std::string(s.sym) + "_ITCH50.bin"), s, static_cast<std::uint16_t>(i + 1), seed, rate, market);
        std::fprintf(ref, "%s,%s,XNAS,USD,%lld,100,500000\n", s.sym, s.name, static_cast<long long>(kTick));
        std::printf("%-6s %9llu messages\n", s.sym, static_cast<unsigned long long>(n));
        total += n;
    }
    std::fclose(ref);
    std::printf("synthetic market in %s: %llu messages, seed %llu. A test fixture: PnL on it is not evidence of profit.\n",
                root.string().c_str(), static_cast<unsigned long long>(total), static_cast<unsigned long long>(seed));
    return 0;
}
