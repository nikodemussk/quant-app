// Inbound adapter: LOBSTER message + orderbook files (Nasdaq data rebuilt from TotalView-ITCH).
// The CSVs are decoded once at load into flat binary arrays, as an SBE journal would hold them,
// so replay and benchmarks time the trading path rather than text parsing.
//
// Message file columns: time(s after midnight), type, order id, size, price(USD x 10^4), direction(1 buy, -1 sell)
//   type 1 submit, 2 partial cancel, 3 delete, 4 visible execution, 5 hidden execution, 6 cross, 7 halt
// Orderbook file columns, per level: ask price, ask size, bid price, bid size
#pragma once

#include <array>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "domain/market_data/market_event.hpp"
#include "domain/shared_kernel/types.hpp"

namespace qa::lobster {

inline constexpr int kMaxLevels = 10;

// LOBSTER's message types map one-to-one onto the domain's market events.
using EventType = MarketEventType;
using Event = MarketEvent;

struct Snapshot {
    std::array<Price, kMaxLevels> ask_px{}, bid_px{};
    std::array<Qty, kMaxLevels> ask_q{}, bid_q{};
};

struct Day {
    std::vector<Event> events;
    std::vector<Snapshot> books;  // books[i] = state after events[i]
    int levels{0};
    std::string symbol;
};

namespace detail {

inline bool parse_i64(const char*& p, const char* end, std::int64_t& out) {
    auto r = std::from_chars(p, end, out);
    if (r.ec != std::errc{}) return false;
    p = r.ptr;
    if (p < end && *p == ',') ++p;
    return true;
}

// "34200.004241176" -> nanoseconds, exact (no floating point).
inline bool parse_time_ns(const char*& p, const char* end, std::int64_t& ns) {
    std::int64_t secs = 0;
    auto r = std::from_chars(p, end, secs);
    if (r.ec != std::errc{}) return false;
    p = r.ptr;
    std::int64_t frac = 0;
    int digits = 0;
    if (p < end && *p == '.') {
        ++p;
        while (p < end && *p >= '0' && *p <= '9') {
            if (digits < 9) { frac = frac * 10 + (*p - '0'); ++digits; }
            ++p;
        }
    }
    while (digits < 9) { frac *= 10; ++digits; }
    ns = secs * kNsPerSec + frac;
    if (p < end && *p == ',') ++p;
    return true;
}

}  // namespace detail

// Empty LOBSTER levels carry dummy prices (+/-9999999999) and size 0.
[[nodiscard]] inline bool is_empty_level(Price px, Qty q) noexcept {
    return q.v <= 0 || px.v >= 9'999'999'999LL || px.v <= -9'999'999'999LL;
}

inline Day load(const std::string& message_csv, const std::string& orderbook_csv, int levels, std::string symbol = {}) {
    if (levels < 1 || levels > kMaxLevels) throw std::invalid_argument("levels must be 1..10");
    std::ifstream mf(message_csv), of(orderbook_csv);
    if (!mf) throw std::runtime_error("cannot open " + message_csv);
    if (!of) throw std::runtime_error("cannot open " + orderbook_csv);

    Day day;
    day.levels = levels;
    day.symbol = std::move(symbol);
    day.events.reserve(1 << 20);
    day.books.reserve(1 << 20);

    std::string ml, ol;
    std::size_t line = 0;
    while (std::getline(mf, ml)) {
        if (!std::getline(of, ol)) throw std::runtime_error("orderbook file shorter than message file");
        ++line;
        if (!ml.empty() && ml.back() == '\r') ml.pop_back();
        if (!ol.empty() && ol.back() == '\r') ol.pop_back();

        const char* p = ml.data();
        const char* e = p + ml.size();
        std::int64_t ts = 0, type = 0, id = 0, size = 0, px = 0, dir = 0;
        if (!detail::parse_time_ns(p, e, ts) || !detail::parse_i64(p, e, type) || !detail::parse_i64(p, e, id) ||
            !detail::parse_i64(p, e, size) || !detail::parse_i64(p, e, px) || !detail::parse_i64(p, e, dir))
            throw std::runtime_error("bad message line " + std::to_string(line));
        day.events.push_back(Event{Timestamp{ts}, static_cast<EventType>(type), dir == 1 ? Side::Buy : Side::Sell,
                                   Price{px}, Qty{size}, static_cast<std::uint64_t>(id)});

        Snapshot s;
        const char* q = ol.data();
        const char* qe = q + ol.size();
        for (int l = 0; l < levels; ++l) {
            std::int64_t ap = 0, as = 0, bp = 0, bs = 0;
            if (!detail::parse_i64(q, qe, ap) || !detail::parse_i64(q, qe, as) || !detail::parse_i64(q, qe, bp) ||
                !detail::parse_i64(q, qe, bs))
                throw std::runtime_error("bad orderbook line " + std::to_string(line));
            s.ask_px[static_cast<std::size_t>(l)] = Price{ap};
            s.ask_q[static_cast<std::size_t>(l)] = Qty{as};
            s.bid_px[static_cast<std::size_t>(l)] = Price{bp};
            s.bid_q[static_cast<std::size_t>(l)] = Qty{bs};
        }
        day.books.push_back(s);
    }
    return day;
}

// Emit the level changes between two snapshots to a sink with on_level(Side, Price, Qty).
// Both sides are sorted (asks ascending, bids descending), so this is a merge, O(levels).
template <class Sink>
inline void apply_diff(const Snapshot& prev, const Snapshot& cur, int levels, Sink& sink) noexcept {
    // Compact each side to its non-empty levels first, so an empty slot anywhere in a row
    // (not only at the tail) can never truncate the merge.
    auto side_diff = [&](const auto& ppx, const auto& pq, const auto& cpx, const auto& cq, Side side, bool ascending) {
        std::array<std::pair<Price, Qty>, kMaxLevels> p{}, c{};
        int np = 0, nc = 0;
        for (int k = 0; k < levels; ++k) {
            const auto u = static_cast<std::size_t>(k);
            if (!is_empty_level(ppx[u], pq[u])) p[static_cast<std::size_t>(np++)] = {ppx[u], pq[u]};
            if (!is_empty_level(cpx[u], cq[u])) c[static_cast<std::size_t>(nc++)] = {cpx[u], cq[u]};
        }
        int i = 0, j = 0;
        while (i < np || j < nc) {
            const auto& [a, aq] = p[static_cast<std::size_t>(i < np ? i : 0)];
            const auto& [b, bq] = c[static_cast<std::size_t>(j < nc ? j : 0)];
            if (i < np && j < nc && a == b) {
                if (aq != bq) sink.on_level(side, b, bq);
                ++i; ++j;
            } else if (i < np && (j >= nc || (ascending ? a < b : a > b))) {
                sink.on_level(side, a, Qty{0});  // level gone (or fell out of the visible depth)
                ++i;
            } else {
                sink.on_level(side, b, bq);
                ++j;
            }
        }
    };
    side_diff(prev.ask_px, prev.ask_q, cur.ask_px, cur.ask_q, Side::Sell, true);
    side_diff(prev.bid_px, prev.bid_q, cur.bid_px, cur.bid_q, Side::Buy, false);
}

[[nodiscard]] inline Snapshot empty_snapshot() noexcept {
    Snapshot s;
    for (int l = 0; l < kMaxLevels; ++l) {
        s.ask_px[static_cast<std::size_t>(l)] = Price{9'999'999'999LL};
        s.bid_px[static_cast<std::size_t>(l)] = Price{-9'999'999'999LL};
    }
    return s;
}

}  // namespace qa::lobster
