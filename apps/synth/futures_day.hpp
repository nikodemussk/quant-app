// A synthetic day of one Treasury future, as the market-by-order records CME data would hold.
//
// What it is for: running the reader, the event source, the engine and the report without buying data. What it is not:
// evidence. Every number below was made up, and a PnL made on it says nothing about a real market.
//
// The model. The market is one tick wide with long queues. A latent value, in ticks, drifts at random. Orders arrive at
// and behind the best prices and get cancelled. Most market orders are uninformed; some traders know the latent value,
// and hit the side it has left behind until that level is gone. A level therefore tends to be taken out completely just
// before the price moves through it, so an order that waits at the back of the queue is mostly filled when it is wrong.
// That is what stops a naive passive quoter from collecting the spread for free.
//
// The records exercise what the real feed does: a snapshot, fills followed by partial cancels or by modifies, icebergs
// that show a new slice, orders that shrink, grow and move, trades against implied liquidity, and a second contract.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "adapters/inbound/cme/dbn.hpp"
#include "adapters/inbound/cme/exchange_day.hpp"
#include "apps/synth/dbn_writer.hpp"
#include "domain/instruments/contract_spec.hpp"

namespace qa::synth {

struct FuturesDayConfig {
    const ContractSpec* contract{find_contract("ZN")};
    std::string symbol{"ZNH6"};
    std::uint32_t instrument{42};
    std::chrono::year_month_day date{std::chrono::year{2026} / 1 / 6};
    std::uint64_t seed{1};
    double start_points{112.0};
    std::int64_t from_ns{-6 * cme::kNsPerHour}, to_ns{17 * cme::kNsPerHour};  // engine time
    double rate{1.0};                 // scales how much happens
    std::int64_t level_target{600};   // contracts a level tends to
    double value_ticks_per_sqrt_s{0.15};
    double informed_per_s{1.5};       // orders a second per tick the value is beyond the touch
};

class FuturesDay {
public:
    explicit FuturesDay(const FuturesDayConfig& cfg)
        : cfg_(cfg), rng_(cfg.seed), midnight_(cme::new_york_midnight(cfg.date)), now_(cfg.from_ns),
          out_(utc(cfg.from_ns), utc(cfg.to_ns), date_number(cfg.date), date_number(next_day(cfg.date)),
               {{cfg.symbol, cfg.instrument}, {std::string(cfg.contract->root) + "Z9", cfg.instrument + 1}}) {
        bid_ = static_cast<std::int64_t>(cfg.start_points * cfg.contract->ticks_per_point);
        ask_ = bid_ + 1;
        value_ = static_cast<double>(bid_) + 0.5;
    }

    std::vector<std::uint8_t> make() {
        snapshot();
        while (now_ < cfg_.to_ns) step();
        return out_.take();
    }

private:
    struct Live { std::uint64_t id; std::int64_t size; std::int64_t hidden; };
    using Level = std::deque<Live>;

    [[nodiscard]] std::uint64_t utc(std::int64_t engine_ns) const { return static_cast<std::uint64_t>(engine_ns + midnight_); }
    static std::chrono::year_month_day next_day(std::chrono::year_month_day d) { return std::chrono::sys_days{d} + std::chrono::days{1}; }
    static std::uint32_t date_number(std::chrono::year_month_day d) {
        return static_cast<std::uint32_t>(static_cast<int>(d.year())) * 10'000 + static_cast<unsigned>(d.month()) * 100 + static_cast<unsigned>(d.day());
    }
    double u() { return std::uniform_real_distribution<double>(0, 1)(rng_); }
    std::int64_t between(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng_); }
    std::int64_t order_size() { return u() < 0.55 ? between(1, 5) : u() < 0.9 ? between(5, 30) : between(30, 150); }

    // ---- records
    void put(char action, char side, std::int64_t tick, std::int64_t size, std::uint64_t id, std::uint8_t flags = 0) {
        cme::MboRecord r;
        r.instrument = cfg_.instrument;
        r.ts_event = utc(now_);
        r.ts_recv = r.ts_event + 90'000;
        r.order_id = id;
        r.price = tick > 0 ? tick * cfg_.contract->tick_nanos() : cme::kUndefPrice;
        r.size = static_cast<std::uint32_t>(size);
        r.flags = flags;
        r.action = action;
        r.side = side;
        r.sequence = ++sequence_;
        pending_.push_back(r);
    }
    void end_event() {  // the last record of the event carries the flag
        if (pending_.empty()) return;
        pending_.back().flags |= cme::kFlagLast;
        for (const auto& r : pending_) out_.record(r);
        pending_.clear();
    }
    static char letter(bool buy) { return buy ? 'B' : 'A'; }

    // ---- the book
    Level& level(bool buy, std::int64_t tick) { return (buy ? bids_ : asks_)[tick]; }
    std::int64_t depth(bool buy, std::int64_t tick) {
        auto& side = buy ? bids_ : asks_;
        const auto it = side.find(tick);
        std::int64_t q = 0;
        if (it != side.end()) for (const auto& o : it->second) q += o.size;
        return q;
    }
    void rest(bool buy, std::int64_t tick, std::int64_t size, std::uint8_t flags = 0) {
        const std::uint64_t id = 6'400'000'000'000ull + ++last_id_;
        const std::int64_t hidden = u() < 0.03 ? size * between(1, 4) : 0;
        level(buy, tick).push_back(Live{id, size, hidden});
        put('A', letter(buy), tick, size, id, flags);
    }

    void snapshot() {
        put('R', 'N', 0, 0, 0, cme::kFlagSnapshot | cme::kFlagBadRecvTime);
        for (std::int64_t away = 0; away < kLevels; ++away)
            for (const bool buy : {true, false}) {
                const std::int64_t tick = buy ? bid_ - away : ask_ + away;
                while (depth(buy, tick) < cfg_.level_target) rest(buy, tick, order_size(), cme::kFlagSnapshot | cme::kFlagBadRecvTime);
            }
        end_event();
    }

    // The best price is the nearest level with orders in it; a side that ran dry is quoted again six ticks out.
    void find_best(bool buy) {
        std::int64_t& best = buy ? bid_ : ask_;
        for (std::int64_t n = 0; depth(buy, best) == 0; ++n) {
            if (n == kLevels) { rest(buy, best, order_size()); return; }
            best += buy ? -1 : 1;
        }
    }

    // One tick wide: whoever is first to quote the gap decides which way the price went.
    void close_gap() {
        find_best(true);
        find_best(false);
        while (ask_ - bid_ > 1) {
            now_ += between(20'000, 3'000'000);
            const bool up = value_ > 0.5 * static_cast<double>(bid_ + ask_) ? u() < 0.95 : u() < 0.05;
            const std::int64_t tick = up ? bid_ + 1 : ask_ - 1;
            for (std::int64_t n = between(3, 8); n > 0; --n) rest(up, tick, order_size());
            (up ? bid_ : ask_) = tick;
            end_event();
        }
        for (const bool buy : {true, false}) {  // the far end of the visible book fills up again
            const std::int64_t tick = buy ? bid_ - kLevels + 1 : ask_ + kLevels - 1;
            if (depth(buy, tick) == 0) { rest(buy, tick, order_size()); end_event(); }
        }
    }

    void sweep(bool buy, std::int64_t size) {
        const bool resting = !buy;
        while (size > 0) {
            const std::int64_t tick = resting ? bid_ : ask_;
            Level& lvl = level(resting, tick);
            std::vector<cme::MboRecord> book_changes;
            const std::int64_t want = std::min(size, depth(resting, tick));
            const std::int64_t implied = u() < 0.03 ? between(1, 10) : 0;
            put('T', letter(buy), tick, want + implied, 0);
            std::int64_t left = want;
            size -= want;
            while (left > 0 && !lvl.empty()) {
                Live& o = lvl.front();
                const std::int64_t q = std::min(left, o.size);
                put('F', letter(resting), tick, q, o.id);
                o.size -= q;
                left -= q;
                const std::size_t mark = pending_.size();
                if (o.size > 0) {  // both ways the feed can say it
                    if (u() < 0.5) put('C', letter(resting), tick, q, o.id); else put('M', letter(resting), tick, o.size, o.id);
                } else if (o.hidden > 0) {
                    Live again{o.id, std::min(o.hidden, q), 0};
                    again.hidden = o.hidden - again.size;
                    put('M', letter(resting), tick, again.size, o.id);
                    lvl.pop_front();
                    lvl.push_back(again);
                } else {
                    put('C', letter(resting), tick, q, o.id);
                    lvl.pop_front();
                }
                book_changes.insert(book_changes.end(), pending_.begin() + static_cast<std::ptrdiff_t>(mark), pending_.end());
                pending_.resize(mark);
            }
            pending_.insert(pending_.end(), book_changes.begin(), book_changes.end());
            if (!lvl.empty()) break;
            (resting ? bids_ : asks_).erase(tick);
            find_best(resting);
        }
        end_event();
        close_gap();
    }

    void cancel_one(bool buy, std::int64_t tick) {
        auto& side = buy ? bids_ : asks_;
        const auto it = side.find(tick);
        if (it == side.end() || it->second.empty()) return;
        Level& lvl = it->second;
        const auto at = static_cast<std::size_t>(between(0, static_cast<std::int64_t>(lvl.size()) - 1));
        Live o = lvl[at];
        const double what = u();
        if (what < 0.08 && o.size > 1) {            // smaller: keeps its place
            o.size = between(1, o.size - 1);
            lvl[at] = o;
            put('M', letter(buy), tick, o.size, o.id);
        } else if (what < 0.12) {                   // larger: to the back
            o.size += between(1, 10);
            lvl.erase(lvl.begin() + static_cast<std::ptrdiff_t>(at));
            lvl.push_back(o);
            put('M', letter(buy), tick, o.size, o.id);
        } else if (what < 0.20 && lvl.size() > 1) { // moves one tick away from the market
            lvl.erase(lvl.begin() + static_cast<std::ptrdiff_t>(at));
            const std::int64_t to = buy ? tick - 1 : tick + 1;
            level(buy, to).push_back(o);
            put('M', letter(buy), to, o.size, o.id);
        } else {
            lvl.erase(lvl.begin() + static_cast<std::ptrdiff_t>(at));
            put('C', letter(buy), tick, o.size, o.id);
        }
        if (lvl.empty()) side.erase(tick);
        end_event();
        close_gap();
    }

    // Busy between 08:20 and 15:00, quiet at night.
    [[nodiscard]] double activity() const {
        const double h = static_cast<double>(now_) / static_cast<double>(cme::kNsPerHour);
        return cfg_.rate * (h >= 8.33 && h < 15.0 ? 1.0 : 0.08);
    }

    void step() {
        const double a = activity();
        const double beyond_ask = std::max(0.0, value_ - static_cast<double>(ask_)), beyond_bid = std::max(0.0, static_cast<double>(bid_) - value_);
        const double informed = std::min(8.0, cfg_.informed_per_s * (beyond_ask + beyond_bid) * 4.0);
        // Per second of a busy hour: quotes, cancels, uninformed and informed market orders, and small events.
        const double add = 6.0 * a, drop = 4.4 * a, noise = 0.06 * a, know = informed * a, odd = 0.05 * a;
        const double total = add + drop + noise + know + odd;
        const double dt = std::min(60.0, -std::log(1.0 - u()) / total);
        now_ += std::max<std::int64_t>(1'000, static_cast<std::int64_t>(dt * 1e9));
        value_ += std::normal_distribution<double>(0, cfg_.value_ticks_per_sqrt_s * std::sqrt(dt * std::min(1.0, a)))(rng_);
        double pick = u() * total;
        if ((pick -= add) < 0) {
            const bool buy = u() < 0.5;
            const std::int64_t away = u() < 0.45 ? 0 : between(1, kLevels - 1), tick = buy ? bid_ - away : ask_ + away;
            if (depth(buy, tick) < 2 * cfg_.level_target) rest(buy, tick, order_size());
            end_event();
        } else if ((pick -= drop) < 0) {
            // Orders on the side the value has left are the ones that go.
            const bool buy = beyond_bid > 0 ? u() < 0.8 : beyond_ask > 0 ? u() < 0.2 : u() < 0.5;
            const std::int64_t away = u() < 0.5 ? 0 : between(1, kLevels - 1);
            cancel_one(buy, buy ? bid_ - away : ask_ + away);
        } else if ((pick -= noise) < 0) {
            sweep(u() < 0.5, order_size());
        } else if ((pick -= know) < 0) {
            sweep(beyond_ask > 0, between(20, 200));
        } else {
            oddity();
        }
    }

    void oddity() {
        const double what = u();
        if (what < 0.3) {
            put('T', 'N', bid_, between(1, 5), 0);       // implied against implied: nobody was the aggressor
        } else if (what < 0.6) {
            put('N', 'N', 0, 0, 0);
        } else {                                         // the next contract trades too
            put('A', 'B', bid_ - 20, 5, 9'000'000'000ull + ++last_id_);
            pending_.back().instrument = cfg_.instrument + 1;
        }
        end_event();
    }

    static constexpr std::int64_t kLevels = 6;
    FuturesDayConfig cfg_;
    std::mt19937_64 rng_;
    std::int64_t midnight_, now_;
    DbnWriter out_;
    std::map<std::int64_t, Level> bids_, asks_;
    std::int64_t bid_{0}, ask_{0};
    double value_{0};
    std::vector<cme::MboRecord> pending_;
    std::uint64_t last_id_{0};
    std::uint32_t sequence_{0};
};

}  // namespace qa::synth
