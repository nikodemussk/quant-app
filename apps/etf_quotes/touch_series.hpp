// One fund's day as a list of touches (best displayed bid and ask), and questions about it at any time.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace qa::etf {

inline constexpr std::int64_t kSecond = 1'000'000'000;
inline constexpr std::int64_t kMinute = 60 * kSecond;

// Prices in USD x 10^4; price 0 = nothing displayed on that side.
struct Touch {
    std::int64_t ts{0};
    std::int32_t bid{0}, bid_qty{0}, ask{0}, ask_qty{0};

    [[nodiscard]] bool valid() const noexcept { return bid > 0 && ask > bid; }
    [[nodiscard]] double mid() const noexcept { return 0.5 * (static_cast<double>(bid) + static_cast<double>(ask)); }
    [[nodiscard]] double spread() const noexcept { return static_cast<double>(ask) - static_cast<double>(bid); }
    // The side an incoming order trades against.
    [[nodiscard]] std::int32_t price_for(bool buy) const noexcept { return buy ? ask : bid; }
    [[nodiscard]] std::int32_t size_for(bool buy) const noexcept { return buy ? ask_qty : bid_qty; }
};

// A displayed order at the touch was executed.
struct Execution {
    std::int64_t ts{0};
    std::int32_t price{0}, qty{0};
    bool resting_buy{false};
};

struct Series {
    std::vector<Touch> touches;  // increasing time, one per timestamp
    std::vector<Execution> executions;
    char listed{'?'};            // Nasdaq's market category: P = NYSE Arca; Q, G, S = Nasdaq

    void set(const Touch& t) {
        if (!touches.empty() && touches.back().ts == t.ts) touches.back() = t;
        else touches.push_back(t);
    }
    // Index of the state after everything stamped at or before `ts`; -1 if there is none.
    [[nodiscard]] std::ptrdiff_t index_at(std::int64_t ts) const noexcept {
        return std::upper_bound(touches.begin(), touches.end(), ts, [](std::int64_t t, const Touch& x) { return t < x.ts; }) - touches.begin() - 1;
    }
    [[nodiscard]] Touch at(std::int64_t ts) const noexcept {
        const auto i = index_at(ts);
        return i < 0 ? Touch{} : touches[static_cast<std::size_t>(i)];
    }
};

// The same as Series::at for questions asked in increasing time.
class Cursor {
public:
    explicit Cursor(const Series& s) : s_(&s) {}
    const Touch& at(std::int64_t ts) noexcept {
        while (next_ < s_->touches.size() && s_->touches[next_].ts <= ts) ++next_;
        return next_ == 0 ? none_ : s_->touches[next_ - 1];
    }

private:
    const Series* s_;
    std::size_t next_{0};
    Touch none_{};
};

}  // namespace qa::etf
