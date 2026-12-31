// Inbound adapter: from UTC nanoseconds to the engine's clock, nanoseconds since New York midnight of the trade date.
//
// A CME trade date starts the evening before, at 18:00 New York time, so those hours are negative: 18:00 on Sunday is
// -6 h of Monday. The daylight-saving rule is the one in force in the United States since 2007 (second Sunday of March
// to first Sunday of November). It is written out here so that no time-zone database is needed.
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

#include "domain/shared_kernel/types.hpp"

namespace qa::cme {

inline constexpr std::int64_t kNsPerHour = 3'600 * kNsPerSec;
inline constexpr std::int64_t kTradeDateOpens = -6 * kNsPerHour;  // 18:00 the evening before
inline constexpr std::int64_t kTradeDateEnds = 17 * kNsPerHour;   // the daily maintenance break

// Hours New York is behind UTC at local noon of `day`. The change happens at 2:00 on a Sunday, when CME is closed.
[[nodiscard]] constexpr int new_york_offset_hours(std::chrono::year_month_day day) noexcept {
    using namespace std::chrono;
    const sys_days d{day}, from{day.year() / March / Sunday[2]}, to{day.year() / November / Sunday[1]};
    return d >= from && d < to ? 4 : 5;
}

// UTC time of New York midnight at the start of `day`.
[[nodiscard]] constexpr std::int64_t new_york_midnight(std::chrono::year_month_day day) noexcept {
    const std::int64_t days = std::chrono::sys_days{day}.time_since_epoch().count();
    return (days * 24 + new_york_offset_hours(day)) * kNsPerHour;
}

// The CME trade date a moment belongs to: from 18:00 New York time on it is the next day's.
[[nodiscard]] constexpr std::chrono::year_month_day trade_date(std::int64_t utc_ns) noexcept {
    using namespace std::chrono;
    const auto day_at = [&](int offset) { return year_month_day{floor<days>(sys_time<nanoseconds>{nanoseconds{utc_ns + (6 - offset) * kNsPerHour}})}; };
    return day_at(new_york_offset_hours(day_at(5)));
}

// YYYYMMDD.
[[nodiscard]] constexpr std::optional<std::chrono::year_month_day> parse_date(std::string_view s) noexcept {
    using namespace std::chrono;
    if (s.size() != 8) return std::nullopt;
    unsigned v = 0;
    for (const char c : s) { if (c < '0' || c > '9') return std::nullopt; v = v * 10 + static_cast<unsigned>(c - '0'); }
    const year_month_day d{year{static_cast<int>(v / 10'000)}, month{v / 100 % 100}, day{v % 100}};
    return d.ok() ? std::optional{d} : std::nullopt;
}

}  // namespace qa::cme
