// Shared kernel: the value types every bounded context speaks.
// All trivially copyable, 8 bytes or less, no allocation, no I/O.
#pragma once

#include <compare>
#include <cstdint>
#include <limits>

namespace qa {

// Price as an integer count of 1/10,000 of the currency unit.
// Matches Nasdaq ITCH and LOBSTER (USD x 10^4). Never a double on the order path.
struct Price {
    std::int64_t v{0};

    constexpr Price() = default;
    constexpr explicit Price(std::int64_t raw) noexcept : v(raw) {}
    constexpr auto operator<=>(const Price&) const = default;

    friend constexpr Price operator+(Price a, Price b) noexcept { return Price{a.v + b.v}; }
    friend constexpr Price operator-(Price a, Price b) noexcept { return Price{a.v - b.v}; }
    friend constexpr Price operator*(Price a, std::int64_t k) noexcept { return Price{a.v * k}; }

    [[nodiscard]] constexpr double dollars() const noexcept { return static_cast<double>(v) / 10'000.0; }
    static constexpr Price none() noexcept { return Price{std::numeric_limits<std::int64_t>::min()}; }
    [[nodiscard]] constexpr bool is_none() const noexcept { return v == std::numeric_limits<std::int64_t>::min(); }
};

// Quantity in shares. Always a whole number of lots when it leaves the system.
struct Qty {
    std::int64_t v{0};

    constexpr Qty() = default;
    constexpr explicit Qty(std::int64_t raw) noexcept : v(raw) {}
    constexpr auto operator<=>(const Qty&) const = default;

    friend constexpr Qty operator+(Qty a, Qty b) noexcept { return Qty{a.v + b.v}; }
    friend constexpr Qty operator-(Qty a, Qty b) noexcept { return Qty{a.v - b.v}; }
    [[nodiscard]] constexpr bool is_zero() const noexcept { return v == 0; }
};

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept { return s == Side::Buy ? Side::Sell : Side::Buy; }
[[nodiscard]] constexpr int sign(Side s) noexcept { return s == Side::Buy ? +1 : -1; }

struct InstrumentId {
    std::uint32_t v{0};
    constexpr auto operator<=>(const InstrumentId&) const = default;
};

struct OrderId {
    std::uint64_t v{0};
    constexpr auto operator<=>(const OrderId&) const = default;
};

// Nanoseconds. In replay: since midnight of the session date; live: since the UTC epoch.
struct Timestamp {
    std::int64_t ns{0};
    constexpr auto operator<=>(const Timestamp&) const = default;
    friend constexpr Timestamp operator+(Timestamp t, std::int64_t d) noexcept { return Timestamp{t.ns + d}; }
    [[nodiscard]] constexpr double seconds() const noexcept { return static_cast<double>(ns) * 1e-9; }
};

inline constexpr std::int64_t kNsPerUs = 1'000;
inline constexpr std::int64_t kNsPerMs = 1'000'000;
inline constexpr std::int64_t kNsPerSec = 1'000'000'000;

}  // namespace qa
