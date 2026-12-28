// OUCH 4.2 messages beyond Enter Order: Replace and Cancel encoders (client -> exchange) and the decoder for
// everything the exchange sends back. Layouts written from the published specification; confirm them in the
// exchange's certification environment before any real use.
// The decoder accepts a message only if its length matches its type exactly and every field is in range.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

#include "adapters/inbound/itch/itch50.hpp"
#include "adapters/outbound/ouch/ouch42.hpp"

namespace qa::ouch {

inline constexpr std::size_t kReplaceLen = 47, kCancelLen = 19;
inline constexpr std::int64_t kMaxShares = 999'999;
inline constexpr std::int64_t kMaxPrice = 1'999'999'900;  // $199,999.99

inline void put_token(std::uint8_t* p, std::uint64_t id) noexcept {
    std::memset(p, ' ', 14);
    for (int i = 13; i >= 0; --i) { p[i] = static_cast<std::uint8_t>('0' + id % 10); id /= 10; if (id == 0) break; }
}
// Our tokens are decimal numbers, right-aligned. 0 = not one of ours.
[[nodiscard]] inline std::uint64_t get_token(const std::uint8_t* p) noexcept {
    std::size_t i = 0;
    while (i < 14 && p[i] == ' ') ++i;
    std::uint64_t v = 0;
    for (; i < 14; ++i) {
        if (p[i] < '0' || p[i] > '9') return 0;
        v = v * 10 + (p[i] - '0');
    }
    return v;
}

inline std::array<std::uint8_t, kReplaceLen> encode_replace(std::uint64_t old_token, std::uint64_t new_token, Qty shares, Price px) noexcept {
    std::array<std::uint8_t, kReplaceLen> m{};
    m[0] = 'U';
    put_token(&m[1], old_token);
    put_token(&m[15], new_token);
    put_be32(&m[29], static_cast<std::uint32_t>(shares.v));
    put_be32(&m[33], static_cast<std::uint32_t>(px.v));
    put_be32(&m[37], 99'998);
    m[41] = 'Y';
    m[42] = 'N';
    put_be32(&m[43], 0);
    return m;
}
// shares = what should remain; 0 cancels the whole order.
inline std::array<std::uint8_t, kCancelLen> encode_cancel(std::uint64_t token, Qty shares = Qty{0}) noexcept {
    std::array<std::uint8_t, kCancelLen> m{};
    m[0] = 'X';
    put_token(&m[1], token);
    put_be32(&m[15], static_cast<std::uint32_t>(shares.v));
    return m;
}

struct Inbound {
    enum class Type : std::uint8_t { System, Accepted, Replaced, Canceled, Executed, Broken, Rejected, CancelPending, CancelRejected, Other };
    Type type{Type::Other};
    std::uint64_t ts_ns{0};
    std::uint64_t token{0};
    std::uint64_t previous_token{0};  // Replaced
    Side side{Side::Buy};
    Qty shares{};                     // accepted / now outstanding / executed / cancelled
    Price price{};
    char code{0};                     // reason, liquidity flag, event or order state
    std::uint64_t match{0};
};

[[nodiscard]] inline std::optional<Inbound> decode(const std::uint8_t* m, std::size_t len) noexcept {
    using T = Inbound::Type;
    if (len < 10) return std::nullopt;
    Inbound r;
    r.ts_ns = itch::be64(m + 1);
    auto printable = [](std::uint8_t c) { return c > 0x20 && c < 0x7F; };
    auto shares = [&](std::size_t at, bool zero_ok = false) {
        r.shares = Qty{itch::be32(m + at)};
        return r.shares.v <= kMaxShares && (r.shares.v > 0 || zero_ok);
    };
    auto price = [&](std::size_t at) { r.price = Price{itch::be32(m + at)}; return r.price.v > 0 && r.price.v <= kMaxPrice; };
    auto side = [&](std::size_t at) {
        const char c = static_cast<char>(m[at]);
        r.side = c == 'B' ? Side::Buy : Side::Sell;
        return c == 'B' || c == 'S' || c == 'T' || c == 'E';  // sell, sell short, sell short exempt
    };
    auto finish = [&](T t, bool ok) -> std::optional<Inbound> {
        r.type = t;
        if (!ok || (t != T::System && r.token == 0)) return std::nullopt;
        return r;
    };
    if (m[0] != 'S') { if (len < 23) return std::nullopt; r.token = get_token(m + 9); }
    switch (static_cast<char>(m[0])) {
        case 'S': r.code = static_cast<char>(m[9]); return finish(T::System, len == 10 && printable(m[9]));
        case 'A':
            if (len != 66) return std::nullopt;
            r.code = static_cast<char>(m[64]);  // 'L' live, 'D' dead
            return finish(T::Accepted, side(23) && shares(24) && price(36) && (r.code == 'L' || r.code == 'D'));
        case 'U':
            if (len != 80) return std::nullopt;
            r.code = static_cast<char>(m[64]);
            r.previous_token = get_token(m + 65);
            return finish(T::Replaced, side(23) && shares(24, true) && price(36) && (r.code == 'L' || r.code == 'D') && r.previous_token != 0);
        case 'C': return len == 28 ? (r.code = static_cast<char>(m[27]), finish(T::Canceled, shares(23) && printable(m[27]))) : std::nullopt;
        case 'D':  // cancelled by self-match prevention: same leading fields
            return len == 37 ? (r.code = static_cast<char>(m[27]), finish(T::Canceled, shares(23) && printable(m[27]))) : std::nullopt;
        case 'E':
            if (len != 40) return std::nullopt;
            r.code = static_cast<char>(m[31]);
            r.match = itch::be64(m + 32);
            return finish(T::Executed, shares(23) && price(27) && printable(m[31]));
        case 'B':
            if (len != 32) return std::nullopt;
            r.match = itch::be64(m + 23);
            r.code = static_cast<char>(m[31]);
            return finish(T::Broken, printable(m[31]));
        case 'J': return len == 24 ? (r.code = static_cast<char>(m[23]), finish(T::Rejected, printable(m[23]))) : std::nullopt;
        case 'P': return finish(T::CancelPending, len == 23);
        case 'I': return finish(T::CancelRejected, len == 23);
        case 'T': return finish(T::Other, len == 36);  // priority update: nothing to do
        default: return std::nullopt;
    }
}
// Liquidity flags that mean we took: 'R' removed. Everything else is treated as added; the mapping to fees
// belongs to the exchange's current fee schedule.
[[nodiscard]] inline bool removed_liquidity(char flag) noexcept { return flag == 'R'; }

}  // namespace qa::ouch
