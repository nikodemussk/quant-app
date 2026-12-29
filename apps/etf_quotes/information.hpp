// What the leader's last move says: sums for a regression, and the worth of resting orders by signal (docs/ETF.md, part B).
#pragma once

#include <array>
#include <cstdint>

#include "apps/etf_quotes/lag_rule.hpp"

namespace qa::etf {

// y = follower's next return, a = leader's last return, b = follower's last return.
struct Sums {
    std::int64_t n{0};
    double yy{0}, aa{0}, bb{0}, ab{0}, ay{0}, by{0};
};

inline Sums prediction(const Series& leader, const Series& follower, std::int64_t horizon) {
    Sums s;
    Cursor l0(leader), l1(leader), f0(follower), f1(follower), f2(follower);
    for (std::int64_t t = kStart; t < kStop; t += kSecond / 100) {
        const Touch &a0 = l0.at(t - horizon), &a1 = l1.at(t), &b0 = f0.at(t - horizon), &b1 = f1.at(t), &b2 = f2.at(t + horizon);
        if (!a0.valid() || !a1.valid() || !b0.valid() || !b1.valid() || !b2.valid()) continue;
        const double a = a1.mid() / a0.mid() - 1.0, b = b1.mid() / b0.mid() - 1.0, y = b2.mid() / b1.mid() - 1.0;
        ++s.n;
        s.yy += y * y; s.aa += a * a; s.bb += b * b; s.ab += a * b; s.ay += a * y; s.by += b * y;
    }
    return s;
}

// Shares executed against resting orders and what they were worth `kMarkout` later, before the rebate (USD x 10^4).
struct Resting {
    std::int64_t shares{0};
    double worth{0};
};
inline constexpr std::int64_t kMarkout = 10 * kSecond;
inline constexpr std::int64_t kCancelTime = 200'000;
inline constexpr double kTick = 100.0;

// [0] every execution, [1 + i] those whose quote the gap over `window` spoke against by at least ticks[i].
template <std::size_t N>
std::array<Resting, N + 1> adverse_selection(const Series& leader, const Series& follower, const Beta& beta, std::int64_t window,
                                             const std::array<double, N>& ticks) {
    std::array<Resting, N + 1> out{};
    Cursor l0(leader), l1(leader), f0(follower), f1(follower), after(follower);
    for (const Execution& e : follower.executions) {
        if (e.ts < kStart || e.ts >= kStop) continue;
        const Touch& later = after.at(e.ts + kMarkout);
        if (!later.valid()) continue;
        const double worth = (e.resting_buy ? 1.0 : -1.0) * (later.mid() - e.price) * e.qty;
        const std::int64_t seen = e.ts - kCancelTime;
        const Touch& now = f1.at(seen);
        const Gap g = gap(beta.at(seen), l0.at(seen - window), l1.at(seen), f0.at(seen - window), now);
        const double against = g.known ? (e.resting_buy ? -1.0 : 1.0) * g.value() * now.mid() / kTick : 0.0;
        const auto add = [&](Resting& r) { r.shares += e.qty; r.worth += worth; };
        add(out[0]);
        for (std::size_t i = 0; i < N; ++i) if (against >= ticks[i]) add(out[i + 1]);
    }
    return out;
}

}  // namespace qa::etf
