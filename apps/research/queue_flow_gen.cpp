// Hostile one-tick order flow for testing quoting rules: queue_flow_gen OUT.bin SEED [--hours 6.5] [--key value ...]
//
// apps/synth/synth_gen has passive fills that make money on average, because its queues only grow and its price
// rarely runs over them. Real one-tick names punish fills on thin levels (docs/BACKTEST_RESULTS.md, round 4).
// This generator produces that: a queue-reactive book (after Huang, Lehalle & Rosenbaum 2015) in which
//   - each side adds orders, cancels them (at a rate per resting order, so queues stay bounded) and is hit by
//     market orders, all as Poisson processes;
//   - a hidden pressure s, a mean-reverting process, tilts all three: with s > 0 buyers aggress more, offers are
//     cancelled faster and replenished less. Queues therefore run out in the direction the price is about to go;
//   - a side whose best level empties moves a tick, and the gap is soon filled by the side the pressure favours.
// It is a test fixture, not a market. Its parameters were set on the DEFAULT strategy's markouts only.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {
struct Ord { std::uint64_t id; std::int64_t qty; };
using Queue = std::vector<Ord>;

struct Flow {
    std::mt19937_64 rng;
    std::FILE* out;
    std::map<std::int64_t, Queue> book[2];  // 0 bids, 1 offers; prices in ticks
    std::uint64_t next_id{1};
    std::int64_t now_ns{0};

    double u() { return std::uniform_real_distribution<double>(0, 1)(rng); }
    std::int64_t lots(double p, int cap) { int k = 1; while (k < cap && u() > p) ++k; return 100 * k; }

    static void be(std::uint8_t* p, std::uint64_t v, int n) { for (int i = n - 1; i >= 0; --i) { p[i] = std::uint8_t(v); v >>= 8; } }
    void write(char type, std::uint8_t* m, std::size_t len) {
        m[0] = std::uint8_t(type); be(m + 1, 1, 2); be(m + 3, 0, 2); be(m + 5, std::uint64_t(now_ns), 6);
        std::uint8_t pre[2]; be(pre, len, 2);
        std::fwrite(pre, 1, 2, out); std::fwrite(m, 1, len, out);
    }
    std::int64_t best(int side) const { return side == 0 ? book[0].rbegin()->first : book[1].begin()->first; }
    void add(int side, std::int64_t px, std::int64_t qty) {
        const std::uint64_t id = next_id++;
        book[side][px].push_back({id, qty});
        std::uint8_t m[36]{}; be(m + 11, id, 8); m[19] = side == 0 ? 'B' : 'S'; be(m + 20, std::uint64_t(qty), 4);
        std::memcpy(m + 24, "SYNTH   ", 8); be(m + 32, std::uint64_t(px * 100), 4); write('A', m, 36);
    }
    void cancel(int side, std::int64_t px, std::size_t i) {
        auto it = book[side].find(px);
        std::uint8_t m[19]{}; be(m + 11, it->second[i].id, 8); write('D', m, 19);
        it->second.erase(it->second.begin() + std::ptrdiff_t(i));
        if (it->second.empty()) book[side].erase(it);
    }
    // An aggressor takes up to qty at the best price only (like most real orders in one-tick names).
    void hit(int side, std::int64_t qty) {
        const std::int64_t px = best(side);
        Queue& q = book[side][px];
        while (qty > 0 && !q.empty()) {
            const std::int64_t take = std::min(qty, q.front().qty);
            std::uint8_t m[31]{}; be(m + 11, q.front().id, 8); be(m + 19, std::uint64_t(take), 4); be(m + 23, next_id, 8); write('E', m, 31);
            qty -= take;
            if ((q.front().qty -= take) == 0) q.erase(q.begin());
        }
        if (q.empty()) book[side].erase(px);
    }
};
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: queue_flow_gen OUT.bin SEED [--hours 6.5] [--add ..] [--cancel ..] [--market ..] [--tilt ..] [--tau ..]\n"); return 1; }
    std::map<std::string, double> a{{"--hours", 6.5}, {"--add", 3.0}, {"--cancel", 0.12}, {"--market", 0.5}, {"--tilt", 0.8}, {"--tau", 5.0}, {"--gap", 20.0}};
    for (int i = 3; i + 1 < argc; i += 2) {
        if (!a.count(argv[i])) { std::fprintf(stderr, "unknown option %s\n", argv[i]); return 1; }
        a[argv[i]] = std::stod(argv[i + 1]);
    }
    Flow f;
    f.rng.seed(std::stoull(argv[2]));
    f.out = std::fopen(argv[1], "wb");
    if (!f.out) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    f.now_ns = 34'200LL * 1'000'000'000LL;
    { std::uint8_t m[39]{}; std::memcpy(m + 11, "SYNTH   ", 8); m[19] = 'Q'; f.write('R', m, 39); }
    constexpr int kDepth = 5;
    for (int d = 0; d < 8; ++d) for (int n = 0; n < 8; ++n) { f.add(0, 5000 - d, f.lots(0.5, 8)); f.add(1, 5001 + d, f.lots(0.5, 8)); }
    const std::int64_t end = f.now_ns + std::int64_t(a["--hours"] * 3600e9);
    const double add = a["--add"], cxl = a["--cancel"], mkt = a["--market"], tilt = a["--tilt"], tau = a["--tau"], gap = a["--gap"];
    std::normal_distribution<double> z;
    double s = 0;  // pressure: stationary standard deviation 1, relaxation time tau seconds
    while (true) {
        // Keep kDepth levels on both sides, so a side can never be empty.
        for (int side = 0; side < 2; ++side)
            while (f.book[side].size() < kDepth) {
                const std::int64_t far = side == 0 ? f.book[0].begin()->first - 1 : f.book[1].rbegin()->first + 1;
                for (int n = 0; n < 4; ++n) f.add(side, far, f.lots(0.5, 8));
            }
        const std::int64_t bb = f.best(0), ba = f.best(1);
        const bool wide = ba - bb > 1;
        // Rates per second. side 0 is favoured when s > 0.
        const double up = std::exp(tilt * s), dn = 1.0 / up;
        double rate[2][3];  // add, cancel, hit
        std::size_t n[2]{0, 0};
        for (int side = 0; side < 2; ++side) {
            int l = 0;
            if (side == 0) for (auto it = f.book[0].rbegin(); it != f.book[0].rend() && l < kDepth; ++it, ++l) n[0] += it->second.size();
            else for (auto it = f.book[1].begin(); it != f.book[1].end() && l < kDepth; ++it, ++l) n[1] += it->second.size();
            const double fav = side == 0 ? up : dn, against = side == 0 ? dn : up;
            rate[side][0] = add * kDepth * std::sqrt(fav);
            rate[side][1] = cxl * double(n[side]) * std::sqrt(against);
            rate[side][2] = mkt * against;
        }
        const double g0 = wide ? gap * up / (up + dn) : 0.0, g1 = wide ? gap * dn / (up + dn) : 0.0;
        double total = g0 + g1;
        for (auto& r : rate) for (double x : r) total += x;
        const double dt = std::exponential_distribution<double>(total)(f.rng);
        f.now_ns += std::max<std::int64_t>(1, std::int64_t(dt * 1e9));
        if (f.now_ns >= end) break;
        const double decay = std::exp(-dt / tau);
        s = s * decay + std::sqrt(1 - decay * decay) * z(f.rng);
        double x = f.u() * total;
        if (x < g0) { f.add(0, bb + 1, f.lots(0.4, 10)); continue; }
        x -= g0;
        if (x < g1) { f.add(1, ba - 1, f.lots(0.4, 10)); continue; }
        x -= g1;
        for (int side = 0; side < 2; ++side) {
            const std::int64_t top = side == 0 ? bb : ba, step = side == 0 ? -1 : 1;
            if (x < rate[side][0]) { f.add(side, top + step * std::int64_t(f.u() * kDepth), f.lots(0.5, 10)); break; }
            x -= rate[side][0];
            if (x < rate[side][1]) {
                std::size_t k = std::size_t(f.u() * double(n[side]));
                auto pick = [&](std::int64_t px, const Queue& q) { if (k < q.size()) { f.cancel(side, px, k); return true; } k -= q.size(); return false; };
                if (side == 0) { for (auto it = f.book[0].rbegin(); it != f.book[0].rend(); ++it) if (pick(it->first, it->second)) break; }
                else for (auto it = f.book[1].begin(); it != f.book[1].end(); ++it) if (pick(it->first, it->second)) break;
                break;
            }
            x -= rate[side][1];
            if (x < rate[side][2]) { f.hit(side, f.lots(0.3, 20)); break; }
            x -= rate[side][2];
        }
    }
    std::fclose(f.out);
    return 0;
}
