// Instruments context: what one futures contract is, and how its quotes become engine prices.
//
// The engine knows one kind of price: a whole number of 1/10,000 USD per unit of quantity. A futures contract fits
// that without any new arithmetic when the unit is one contract and the price is the contract's full VALUE:
//     price = quote in points x USD per point x 10,000        ZN at 110-16.5 = 110.515625 points = $110,515.625
// Every tick is then a whole number (ZN: 1/64 point = $15.625 = 156,250), so cash, fees and PnL stay exact integers.
//
// Conversions never round. A quote that is not on the contract's tick grid is refused: it means the wrong contract,
// a spread, or damaged data, and none of those may trade as if it were this contract.
//
// Sources and what could not be confirmed: docs/FUTURES.md.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "domain/shared_kernel/types.hpp"

namespace qa {

// How the exchange shares an incoming order among the resting orders at one price.
enum class MatchingRule : std::uint8_t {
    Fifo,             // first come, first served
    SplitFifoProRata  // part by time, part in proportion to size
};

struct ContractSpec {
    std::string_view root;    // Globex product code, without month and year
    std::string_view name;
    std::int64_t point_value_usd{0};
    std::int32_t ticks_per_point{0};
    std::string_view months;  // delivery month codes that are listed
    MatchingRule matching{MatchingRule::Fifo};
    std::int64_t fee_e4{0};   // USD x 10^4 per contract and side: exchange, clearing and NFA fee; no broker commission

    static constexpr std::int64_t kNanosPerPoint = 1'000'000'000;
    static constexpr std::int64_t kMaxPoints = 1'000;  // far beyond any bond price; keeps hostile input inside 64 bits

    [[nodiscard]] constexpr Price tick() const noexcept { return Price{point_value_usd * 10'000 / ticks_per_point}; }
    [[nodiscard]] constexpr std::int64_t tick_nanos() const noexcept { return kNanosPerPoint / ticks_per_point; }
    [[nodiscard]] constexpr double tick_value_usd() const noexcept { return tick().dollars(); }

    // A tick must be a whole number of price units and of billionths of a point, or nothing here would be exact.
    [[nodiscard]] constexpr bool exact() const noexcept {
        return point_value_usd > 0 && ticks_per_point > 0 && ticks_per_point % 32 == 0 &&
               point_value_usd * 10'000 % ticks_per_point == 0 && kNanosPerPoint % ticks_per_point == 0;
    }

    [[nodiscard]] constexpr std::optional<Price> price_from_ticks(std::int64_t ticks) const noexcept {
        if (ticks <= 0 || ticks > kMaxPoints * ticks_per_point) return std::nullopt;
        return Price{ticks * tick().v};
    }
    [[nodiscard]] constexpr std::optional<std::int64_t> ticks_of(Price p) const noexcept {
        if (p.v <= 0 || p.v % tick().v != 0) return std::nullopt;
        return p.v / tick().v;
    }

    // A quote in billionths of a point, the way market data files carry it: 110.015625 is 110,015,625,000.
    [[nodiscard]] constexpr std::optional<Price> price_from_nanos(std::int64_t nanos) const noexcept {
        if (nanos <= 0 || nanos % tick_nanos() != 0) return std::nullopt;
        return price_from_ticks(nanos / tick_nanos());
    }
    [[nodiscard]] constexpr std::optional<std::int64_t> nanos_from_price(Price p) const noexcept {
        const auto t = ticks_of(p);
        if (!t || *t > kMaxPoints * ticks_per_point) return std::nullopt;
        return *t * tick_nanos();
    }

    // The quote as traders write it: points, a dash, 32nds in two digits, and then the part of a 32nd as its first
    // decimal digit (1/8 = 1, 1/4 = 2, 3/8 = 3, 1/2 = 5, 5/8 = 6, 3/4 = 7, 7/8 = 8). 110-165 is 110 + 16.5/32.
    [[nodiscard]] std::optional<Price> price_from_quote(std::string_view q) const noexcept {
        const std::size_t dash = q.find_first_of("-'");
        if (dash == std::string_view::npos || dash == 0 || dash > 4) return std::nullopt;
        const std::string_view tail = q.substr(dash + 1);
        if (tail.size() != 2 && tail.size() != 3) return std::nullopt;
        std::int64_t points = 0, n32 = 0;
        for (const char c : q.substr(0, dash)) { if (!digit(c)) return std::nullopt; points = points * 10 + (c - '0'); }
        for (const char c : tail.substr(0, 2)) { if (!digit(c)) return std::nullopt; n32 = n32 * 10 + (c - '0'); }
        const int eighths = tail.size() == 3 ? eighths_of(tail[2]) : 0;
        if (n32 >= 32 || eighths < 0) return std::nullopt;
        const std::int64_t in_256ths = (points * 32 + n32) * 8 + eighths;
        if (in_256ths * ticks_per_point % 256 != 0) return std::nullopt;
        return price_from_ticks(in_256ths * ticks_per_point / 256);
    }
    [[nodiscard]] std::optional<std::string> quote_from_price(Price p) const {
        const auto t = ticks_of(p);
        if (!t || *t > kMaxPoints * ticks_per_point || 256 % ticks_per_point != 0) return std::nullopt;
        const std::int64_t in_256ths = *t * (256 / ticks_per_point), n32 = in_256ths / 8 % 32;
        std::string s = std::to_string(in_256ths / 256) + '-';
        s += static_cast<char>('0' + n32 / 10);
        s += static_cast<char>('0' + n32 % 10);
        s += kEighths[static_cast<std::size_t>(in_256ths % 8)];
        return s;
    }

    // Is this the exchange's symbol of one outright delivery month (ZNH6, ZNH26)? Spreads and options are not.
    [[nodiscard]] constexpr bool is_outright(std::string_view symbol) const noexcept {
        if (!symbol.starts_with(root)) return false;
        const std::string_view rest = symbol.substr(root.size());
        if (rest.size() < 2 || rest.size() > 3 || months.find(rest[0]) == std::string_view::npos) return false;
        for (const char c : rest.substr(1)) if (!digit(c)) return false;
        return true;
    }

private:
    static constexpr std::string_view kEighths = "01235678";
    static constexpr bool digit(char c) noexcept { return c >= '0' && c <= '9'; }
    static constexpr int eighths_of(char c) noexcept {
        const auto i = kEighths.find(c);
        return i == std::string_view::npos ? -1 : static_cast<int>(i);
    }
};

inline constexpr std::string_view kQuarterly = "HMUZ", kMonthly = "FGHJKMNQUVXZ";

// One line per product. TBA futures have one product per mortgage coupon: 50U is the 5.0% coupon.
inline constexpr std::array kContracts{
    ContractSpec{"ZT", "2-Year T-Note", 2'000, 256, kQuarterly, MatchingRule::SplitFifoProRata, 6'700},
    ContractSpec{"ZF", "5-Year T-Note", 1'000, 128, kQuarterly, MatchingRule::Fifo, 6'700},
    ContractSpec{"ZN", "10-Year T-Note", 1'000, 64, kQuarterly, MatchingRule::Fifo, 8'200},
    ContractSpec{"TN", "Ultra 10-Year T-Note", 1'000, 64, kQuarterly, MatchingRule::Fifo, 8'200},
    ContractSpec{"ZB", "T-Bond", 1'000, 32, kQuarterly, MatchingRule::Fifo, 8'900},
    ContractSpec{"UB", "Ultra T-Bond", 1'000, 32, kQuarterly, MatchingRule::Fifo, 9'700},
    ContractSpec{"20U", "30-Year UMBS TBA 2.0%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"25U", "30-Year UMBS TBA 2.5%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"30U", "30-Year UMBS TBA 3.0%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"35U", "30-Year UMBS TBA 3.5%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"40U", "30-Year UMBS TBA 4.0%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"45U", "30-Year UMBS TBA 4.5%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"50U", "30-Year UMBS TBA 5.0%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"55U", "30-Year UMBS TBA 5.5%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"60U", "30-Year UMBS TBA 6.0%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"65U", "30-Year UMBS TBA 6.5%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
    ContractSpec{"70U", "30-Year UMBS TBA 7.0%", 1'000, 128, kMonthly, MatchingRule::Fifo, 7'200},
};

static_assert([] { for (const auto& c : kContracts) if (!c.exact()) return false; return true; }(),
              "every contract's tick must be a whole number of price units");

// The product of a root (ZN) or of one of its delivery months (ZNH6); nullptr when it is neither.
[[nodiscard]] constexpr const ContractSpec* find_contract(std::string_view symbol) noexcept {
    for (const auto& c : kContracts) if (symbol == c.root || c.is_outright(symbol)) return &c;
    return nullptr;
}

}  // namespace qa
