// The lagging-quote rule of docs/ETF.md. etf/domain/lag_rule.py is the same rule written a second time, slowly;
// etf/tests checks that the two agree.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "apps/etf_quotes/touch_series.hpp"

namespace qa::etf {

inline constexpr std::int64_t kBetaFrom = (9 * 60 + 35) * kMinute;
inline constexpr std::int64_t kBetaStep = 30 * kSecond;
inline constexpr int kBetaSamples = 20;
inline constexpr std::int64_t kStart = 10 * 60 * kMinute;
inline constexpr std::int64_t kStop = (15 * 60 + 50) * kMinute;
inline constexpr std::int64_t kForce = (16 * 60) * kMinute - kSecond;
inline constexpr double kTakeFee = 30.0;           // USD x 10^4 a share
inline constexpr double kSecRate = 20.60e-6;       // of a sale's value
inline constexpr double kTaf = 1.95;               // USD x 10^4 a share sold
inline constexpr double kMaxNotional = 50'000e4;

inline double sale_fee(double price) noexcept { return price * kSecRate + kTaf; }

// How the follower's return relates to the leader's: fixed, or estimated from the past of the same day.
class Beta {
public:
    Beta(const Series& leader, const Series& follower, double fixed) : fixed_(fixed) {
        if (fixed != 0.0) return;
        Cursor l(leader), f(follower);
        double xx = 0, xy = 0;
        int n = 0;
        Touch l0 = l.at(kBetaFrom), f0 = f.at(kBetaFrom);
        for (std::int64_t t = kBetaFrom; t < kForce; t += kBetaStep) {
            const Touch l1 = l.at(t), f1 = f.at(t);
            if (t > kBetaFrom && l0.valid() && f0.valid() && l1.valid() && f1.valid()) {
                const double x = l1.mid() / l0.mid() - 1.0, y = f1.mid() / f0.mid() - 1.0;
                xx += x * x;
                xy += x * y;
                ++n;
            }
            l0 = l1;
            f0 = f1;
            by_step_.push_back(n >= kBetaSamples && xy > 0.0 ? xy / xx : 0.0);
        }
    }
    // 0 = not known yet, or not of the expected sign.
    [[nodiscard]] double at(std::int64_t ts) const noexcept {
        if (fixed_ != 0.0) return fixed_;
        if (ts < kBetaFrom || by_step_.empty()) return 0.0;
        return by_step_[std::min(static_cast<std::size_t>((ts - kBetaFrom) / kBetaStep), by_step_.size() - 1)];
    }

private:
    double fixed_;
    std::vector<double> by_step_;
};

struct Gap {
    bool known{false};
    double expected{0}, done{0};
    [[nodiscard]] double value() const noexcept { return expected - done; }
};

inline Gap gap(double beta, const Touch& l0, const Touch& l1, const Touch& f0, const Touch& f1) noexcept {
    if (beta == 0.0 || !l0.valid() || !l1.valid() || !f0.valid() || !f1.valid()) return {};
    return {true, beta * (l1.mid() / l0.mid() - 1.0), f1.mid() / f0.mid() - 1.0};
}

// A moment when the follower lags by at least the cost of one round trip in the follower alone.
struct Signal {
    std::int64_t ts;
    int direction;       // +1 buy the follower
    std::int32_t limit;  // the touch the order is sent at
    std::int32_t want;   // shares
    double hedge_ratio;  // leader shares per follower share
    int hedge_direction;
    double margin_single, margin_pair;  // gap / cost of the round trip
};

inline std::vector<Signal> signals(const Series& leader, const Series& follower, const Beta& beta, std::int64_t window) {
    std::vector<Signal> out;
    Cursor l_now(leader), f_now(follower), l_then(leader), f_then(follower);
    std::size_t i = 0, j = 0;
    Touch l_last, f_last;
    const auto &a = leader.touches, &b = follower.touches;
    while (i < a.size() || j < b.size()) {
        const std::int64_t ts = j == b.size() || (i < a.size() && a[i].ts <= b[j].ts) ? a[i].ts : b[j].ts;
        while (i < a.size() && a[i].ts == ts) ++i;
        while (j < b.size() && b[j].ts == ts) ++j;
        if (ts < kStart) continue;
        if (ts >= kStop) break;
        const Touch l1 = l_now.at(ts), f1 = f_now.at(ts);
        // Decisions happen when a price at either touch changes, not when only a size does.
        const bool changed = l1.bid != l_last.bid || l1.ask != l_last.ask || f1.bid != f_last.bid || f1.ask != f_last.ask;
        l_last = l1;
        f_last = f1;
        if (!changed) continue;
        const double be = beta.at(ts);
        const Gap g = gap(be, l_then.at(ts - window), l1, f_then.at(ts - window), f1);
        if (!g.known || g.expected == 0.0) continue;
        const int dir = g.expected > 0 ? 1 : -1;
        if (g.done * dir > 0.5 * g.expected * dir) continue;
        const double worth = std::fabs(g.value()) * f1.mid();
        const double single = f1.spread() + 2 * kTakeFee + sale_fee(f1.mid());
        if (worth < single) continue;
        const double ratio = std::fabs(be) * f1.mid() / l1.mid();
        const double both = single + ratio * (l1.spread() + 2 * kTakeFee + sale_fee(l1.mid()));
        out.push_back({ts, dir, f1.price_for(dir > 0), static_cast<std::int32_t>(kMaxNotional / f1.mid()), ratio, be > 0 ? -dir : dir,
                       worth / single, worth / both});
    }
    return out;
}

// What a day of the rule earned. Money in USD x 10^4.
struct Account {
    std::int64_t cash{0};  // sales less purchases; the result before fees once flat
    double at_mid{0};      // the same trades priced at the mid: the move that was caught, before the spread
    double fees{0};
    std::int64_t shares{0}, forced{0};
    int attempts{0}, round_trips{0};
};

struct Fill {
    std::int64_t ts;
    int leg;        // 0 leader, 1 follower
    std::int64_t signed_qty;
    std::int32_t price;
};

// Taking orders against one fund's displayed size, remembering what we already took.
class Taker {
public:
    Taker(const Series& s, int leg, Account& account, std::vector<Fill>* log) : s_(s), leg_(leg), account_(account), log_(log) {}

    // Filled at once or cancelled. limit 0 = any price.
    std::int32_t take(std::int64_t ts, bool buy, std::int32_t want, std::int32_t limit = 0) {
        const auto i = s_.index_at(ts);
        if (i < 0 || want <= 0) return 0;
        const Touch& t = s_.touches[static_cast<std::size_t>(i)];
        Taken& taken = taken_[buy];
        update(taken, buy, i);
        if (!t.valid()) return 0;
        const std::int32_t px = t.price_for(buy);
        if (limit != 0 && (buy ? px > limit : px < limit)) return 0;
        auto it = std::find_if(taken.levels.begin(), taken.levels.end(), [&](const auto& x) { return x.first == px; });
        const std::int32_t q = std::min(want, t.size_for(buy) - (it == taken.levels.end() ? 0 : it->second));
        if (q <= 0) return 0;
        if (it == taken.levels.end()) taken.levels.emplace_back(px, q);
        else it->second += q;
        book(ts, buy, q, px, t.mid());
        return q;
    }
    // Marketable until done, once a second, but not at or after `until`. Returns the time of the last fill.
    std::int64_t work(std::int64_t ts, std::int64_t until, bool buy, std::int32_t& left) {
        std::int64_t last = ts;
        for (; left > 0 && ts < until; ts += kSecond)
            if (const auto q = take(ts, buy, left)) { left -= q; last = ts; }
        return last;
    }
    void force(bool buy, std::int32_t left) {
        auto i = s_.index_at(kForce);
        while (i > 0 && !s_.touches[static_cast<std::size_t>(i)].valid()) --i;
        const Touch& t = s_.touches[static_cast<std::size_t>(i)];
        account_.forced += left;
        book(kForce, buy, left, t.price_for(buy), t.mid());
    }

private:
    struct Taken {
        std::vector<std::pair<std::int32_t, std::int32_t>> levels;  // price, shares we took that the record still shows
        std::ptrdiff_t seen{-1};
    };

    // A level that shrinks below what we took, or empties (the touch moved past it), gives new shares again.
    void update(Taken& taken, bool buy, std::ptrdiff_t now) {
        for (auto k = taken.seen + 1; k <= now && !taken.levels.empty(); ++k) {
            const Touch& t = s_.touches[static_cast<std::size_t>(k)];
            const std::int32_t px = t.price_for(buy), size = t.size_for(buy);
            std::erase_if(taken.levels, [&](const auto& x) { return px == 0 || (buy ? x.first < px : x.first > px); });
            for (auto& [p, q] : taken.levels) if (p == px) q = std::min(q, size);
        }
        taken.seen = now;
    }
    void book(std::int64_t ts, bool buy, std::int32_t q, std::int32_t px, double mid) {
        const std::int64_t signed_qty = buy ? q : -q;
        account_.cash -= signed_qty * px;
        account_.at_mid -= static_cast<double>(signed_qty) * mid;
        account_.fees += q * (kTakeFee + (buy ? 0.0 : sale_fee(px)));
        account_.shares += q;
        if (log_ != nullptr) log_->push_back({ts, leg_, signed_qty, px});
    }

    const Series& s_;
    int leg_;
    Account& account_;
    std::vector<Fill>* log_;
    Taken taken_[2];
};

struct Setting {
    double margin;
    std::int64_t hold;
    bool pair;
    std::int64_t latency;
};

inline Account trade(const Series& leader, const Series& follower, const std::vector<Signal>& sig, const Setting& s,
                     std::vector<Fill>* log = nullptr) {
    Account account;
    Taker l(leader, 0, account, log), f(follower, 1, account, log);
    std::int64_t busy = -1;  // no decision at or before this time
    for (const Signal& x : sig) {
        if (x.ts <= busy || (s.pair ? x.margin_pair : x.margin_single) < s.margin) continue;
        ++account.attempts;
        const std::int64_t entry = x.ts + s.latency;
        busy = entry;
        const bool buy = x.direction > 0;
        const std::int32_t held = f.take(entry, buy, x.want, x.limit);
        if (held == 0) continue;
        ++account.round_trips;
        const std::int64_t exit = entry + s.hold + s.latency;
        const auto hedge = s.pair ? static_cast<std::int32_t>(std::floor(x.hedge_ratio * held + 0.5)) : 0;
        std::int32_t missing = hedge;
        const bool hedge_buy = x.hedge_direction > 0;
        l.work(entry + s.latency, exit, hedge_buy, missing);
        std::int32_t f_left = held, l_left = hedge - missing;
        busy = f.work(exit, kForce, !buy, f_left);
        busy = std::max(busy, l.work(exit, kForce, !hedge_buy, l_left));
        if (f_left > 0) f.force(!buy, f_left);
        if (l_left > 0) l.force(!hedge_buy, l_left);
        if (f_left > 0 || l_left > 0) break;
    }
    return account;
}

}  // namespace qa::etf
