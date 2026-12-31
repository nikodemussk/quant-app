// Inbound adapter: CME market-by-order records (Databento's mbo schema) -> domain market events, for one contract.
//
// The sink is the one the ITCH adapter feeds, and it receives the same calls:
//   on_event(const MarketEvent&)        the event, while the book still shows the state before it
//   on_level_delta(Side, Price, Qty)    the size change at the level it touched
//   on_message_end(Timestamp)           once per exchange event, when the book is consistent again (the "last" flag).
//                                       A sweep through three levels is one event: nobody decides in the middle of it
// A sink may also have on_feed_state(bool healthy, Timestamp).
//
// What each record becomes:
//   A add      Submit
//   C cancel   PartialCancel or Delete of what is left after subtracting fills already applied (below)
//   M modify   smaller at the same price: PartialCancel, the order keeps its place in the queue. Any other change loses
//              the place: Delete, then Submit. For an order not seen before: Submit
//   R clear    the book is emptied and the feed counts as unhealthy until the event ends. No Delete events: nobody
//              cancelled anything, and a Delete would move our own orders forward in the queue
//   F fill     Execute of the resting order. CME data says it twice: the fill, and later in the same event a cancel or
//              modify that takes the filled size off the book. The size is removed here, at the fill, and remembered on
//              the order; the cancel or modify that follows then removes only what goes beyond it
//   T trade    nothing by itself: its fills are the executions. What a trade says was traded beyond the fills of orders
//              in the book (implied orders, the hidden part of an iceberg) becomes one ExecuteHidden when the event ends.
//              A trade without an aggressor side (implied, opening auction) is only counted
//   N none     nothing, but its flags count
// Snapshot records (the state of the book at the start of a file, or after a reset) change levels but are not events:
// those orders arrived long ago, and must not trade with ours as if they arrived now.
//
// Order ids. A CME order keeps its id when a modify sends it to the back of the queue. The engine reads an order id as a
// place in time, so each stay in a queue gets a number of its own here, counted up from 1; that is what sinks see.
//
// Nothing malformed is guessed at: such a record is counted and dropped.
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "adapters/inbound/cme/dbn.hpp"
#include "domain/instruments/contract_spec.hpp"
#include "domain/market_data/market_event.hpp"

namespace qa::cme {

struct FeedCounts {
    std::uint64_t records{0}, other_instruments{0}, events{0};
    std::uint64_t malformed{0};          // no side, no size, unknown action, an id used twice, an aggregated record, no time
    std::uint64_t off_grid{0};           // orders priced off the contract's tick grid: most likely the wrong contract
    std::uint64_t unknown_orders{0};     // cancels and fills of orders never seen
    std::uint64_t clock_steps_back{0};   // records stamped earlier than the one before; they get that one's time
    std::uint64_t snapshot_orders{0}, clears{0}, lost_packets{0};
    std::uint64_t traded{0}, filled{0};  // contracts: in trade records with an aggressor, in fills of known orders
    std::uint64_t traded_without_side{0};
};

template <class Sink>
class MboEventSource {
public:
    // `midnight` is the UTC time of New York midnight of the trade date (exchange_day.hpp).
    MboEventSource(Sink& sink, const ContractSpec& contract, std::uint32_t instrument, std::int64_t midnight,
                   std::size_t expected_orders = 1 << 14)
        : sink_(sink), contract_(contract), instrument_(instrument), midnight_(midnight) { orders_.reserve(expected_orders); }

    // Returns false when the record was malformed.
    bool on_record(const MboRecord& r) {
        ++counts_.records;
        if (r.instrument != instrument_) { ++counts_.other_instruments; return true; }
        if (!advance_clock(r)) { ++counts_.malformed; return false; }
        const bool good = apply(r);
        if (!good) ++counts_.malformed;
        // A reset and the snapshot after it are the cure, even when they still carry the flag.
        if ((r.flags & kFlagMaybeBadBook) != 0 && (r.flags & kFlagSnapshot) == 0 && r.action != 'R') distrust_book();
        event_open_ = true;
        if ((r.flags & kFlagLast) != 0) end_event();
        return good;
    }

    // At the end of the data: the last event may lack its end.
    void finish() { if (event_open_) end_event(); }

    // The engine's time of the latest record.
    [[nodiscard]] Timestamp now() const noexcept { return now_; }
    // The engine's time of a record that has not been applied yet; none when it carries no usable time.
    [[nodiscard]] std::optional<std::int64_t> time_of(const MboRecord& r) const noexcept {
        // A snapshot repeats when each order arrived, days ago perhaps. What happens now is that we receive it.
        const std::uint64_t t = (r.flags & kFlagSnapshot) != 0 && r.ts_recv != kUndefTime ? r.ts_recv : r.ts_event;
        constexpr std::uint64_t kLimit = std::uint64_t{1} << 62;
        if (t >= kLimit) return std::nullopt;
        const std::int64_t ns = static_cast<std::int64_t>(t) - midnight_;
        return ns < -kFarthest || ns > kFarthest ? std::nullopt : std::optional{ns};
    }
    [[nodiscard]] const FeedCounts& counts() const noexcept { return counts_; }
    [[nodiscard]] std::size_t live_orders() const noexcept { return orders_.size(); }

private:
    static constexpr std::int64_t kFarthest = 40 * 86'400 * kNsPerSec;  // no file for one day reaches further
    static constexpr std::size_t kMaxTradePrices = 256;                 // in one event

    struct RestingOrder {
        std::uint64_t place;    // the number of its present stay in the queue
        Price price;
        std::int64_t size;      // what is left on the book, fills taken off
        std::int64_t unsettled; // filled, but the cancel or modify that says so has not come yet
        Side side;
    };
    struct Traded { Side resting; Price price; std::int64_t unexplained; };

    bool advance_clock(const MboRecord& r) noexcept {
        const auto t = time_of(r);
        if (!t) return false;
        if (started_ && *t < now_.ns) ++counts_.clock_steps_back;
        else now_ = Timestamp{*t};
        started_ = true;
        return true;
    }

    bool apply(const MboRecord& r) {
        if ((r.flags & (kFlagTopOfBook | kFlagLevel)) != 0 && r.action != 'R' && r.action != 'N') return false;
        switch (r.action) {
            case 'A': return add(r);
            case 'C': return cancel(r);
            case 'M': return modify(r);
            case 'F': return fill(r);
            case 'T': return trade(r);
            case 'R': clear(); return true;
            case 'N': return true;
            default: return false;
        }
    }

    [[nodiscard]] static std::optional<Side> side_of(char c) noexcept {
        return c == 'B' ? std::optional{Side::Buy} : c == 'A' ? std::optional{Side::Sell} : std::nullopt;
    }
    [[nodiscard]] static bool usable(std::uint32_t size) noexcept { return size != 0 && size != kUndefSize; }

    // The price of an order on the book. Off the grid means this is not the contract we were told it is.
    [[nodiscard]] std::optional<Price> order_price(std::int64_t nanos) noexcept {
        const auto p = nanos == kUndefPrice ? std::nullopt : contract_.price_from_nanos(nanos);
        if (!p && nanos != kUndefPrice) ++counts_.off_grid;
        return p;
    }

    bool add(const MboRecord& r) {
        const auto side = side_of(r.side);
        if (!side || !usable(r.size) || orders_.contains(r.order_id)) return false;
        const auto px = order_price(r.price);
        if (!px) return false;
        RestingOrder& o = orders_[r.order_id];
        o = RestingOrder{0, *px, 0, 0, *side};
        join_queue(o, *px, r.size, (r.flags & kFlagSnapshot) != 0);
        return true;
    }

    bool cancel(const MboRecord& r) {
        if (r.size == 0) return false;
        const auto it = orders_.find(r.order_id);
        if (it == orders_.end()) { ++counts_.unknown_orders; return true; }
        RestingOrder& o = it->second;
        const std::int64_t asked = r.size == kUndefSize ? o.size + o.unsettled : std::int64_t{r.size};
        const std::int64_t settled = std::min(asked, o.unsettled);
        o.unsettled -= settled;
        take_off(o, std::min(asked - settled, o.size));
        if (o.size == 0) orders_.erase(it);
        return true;
    }

    bool modify(const MboRecord& r) {
        if (r.size == kUndefSize) return false;
        const auto it = orders_.find(r.order_id);
        if (it == orders_.end()) return add(r);
        const auto px = order_price(r.price);
        const auto side = side_of(r.side);
        if (!px || (side && *side != it->second.side)) return false;
        RestingOrder& o = it->second;
        o.unsettled = 0;  // a modify states the new size outright, fills included
        if (*px == o.price && r.size <= o.size) {
            take_off(o, o.size - r.size);
        } else {
            take_off(o, o.size);
            if (r.size > 0) join_queue(o, *px, r.size, false);
        }
        if (o.size == 0) orders_.erase(it);
        return true;
    }

    bool fill(const MboRecord& r) {
        if (!usable(r.size)) return false;
        const auto it = orders_.find(r.order_id);
        if (it == orders_.end()) { ++counts_.unknown_orders; return true; }  // its trade record accounts for it
        RestingOrder& o = it->second;
        const std::int64_t q = std::min(std::int64_t{r.size}, o.size);
        if (q == 0) return true;
        sink_.on_event(MarketEvent{now_, MarketEventType::Execute, o.side, o.price, Qty{q}, o.place});
        sink_.on_level_delta(o.side, o.price, Qty{-q});
        o.size -= q;
        o.unsettled += q;
        counts_.filled += static_cast<std::uint64_t>(q);
        explain(o.side, o.price, -q);
        return true;
    }

    bool trade(const MboRecord& r) {
        if (!usable(r.size)) return false;
        const auto aggressor = side_of(r.side);
        if (!aggressor) { counts_.traded_without_side += r.size; return true; }
        counts_.traded += r.size;
        // The legs of a spread can trade between two ticks of the outright. Such a price says nothing about this book.
        if (const auto px = contract_.price_from_nanos(r.price)) explain(opposite(*aggressor), *px, r.size);
        return true;
    }

    void explain(Side resting, Price px, std::int64_t q) {
        for (auto& t : traded_) if (t.resting == resting && t.price == px) { t.unexplained += q; return; }
        if (traded_.size() < kMaxTradePrices) traded_.push_back(Traded{resting, px, q});
    }

    void clear() {
        ++counts_.clears;
        feed_state(false);
        std::map<std::pair<Side, std::int64_t>, std::int64_t> levels;
        for (const auto& [_, o] : orders_) levels[{o.side, o.price.v}] += o.size;
        for (const auto& [at, size] : levels) if (size > 0) sink_.on_level_delta(at.first, Price{at.second}, Qty{-size});
        orders_.clear();
        traded_.clear();
        rebuilding_ = true;
        distrusted_ = false;
    }

    // Lost packets cannot be asked for again in a recording. Only a reset makes the book right.
    void distrust_book() {
        ++counts_.lost_packets;
        if (!distrusted_) feed_state(false);
        distrusted_ = true;
    }

    void join_queue(RestingOrder& o, Price px, std::int64_t size, bool snapshot) {
        o.place = ++last_place_;
        o.price = px;
        o.size = size;
        if (snapshot) ++counts_.snapshot_orders;
        else sink_.on_event(MarketEvent{now_, MarketEventType::Submit, o.side, px, Qty{size}, o.place});
        sink_.on_level_delta(o.side, px, Qty{size});
    }

    void take_off(RestingOrder& o, std::int64_t q) {
        if (q <= 0) return;
        sink_.on_event(MarketEvent{now_, q == o.size ? MarketEventType::Delete : MarketEventType::PartialCancel, o.side, o.price, Qty{q}, o.place});
        sink_.on_level_delta(o.side, o.price, Qty{-q});
        o.size -= q;
    }

    void end_event() {
        for (const auto& t : traded_)
            if (t.unexplained > 0) sink_.on_event(MarketEvent{now_, MarketEventType::ExecuteHidden, t.resting, t.price, Qty{t.unexplained}, 0});
        traded_.clear();
        if (rebuilding_ && !distrusted_) feed_state(true);
        rebuilding_ = false;
        event_open_ = false;
        ++counts_.events;
        sink_.on_message_end(now_);
    }

    void feed_state(bool healthy) {
        if constexpr (requires(Sink& s, Timestamp t) { s.on_feed_state(true, t); }) sink_.on_feed_state(healthy, now_);
    }

    Sink& sink_;
    ContractSpec contract_;
    std::uint32_t instrument_;
    std::int64_t midnight_;
    std::unordered_map<std::uint64_t, RestingOrder> orders_;
    std::vector<Traded> traded_;  // in the open event: traded minus filled, by price
    std::uint64_t last_place_{0};
    Timestamp now_{};
    bool started_{false}, event_open_{false}, rebuilding_{false}, distrusted_{false};
    FeedCounts counts_;
};

}  // namespace qa::cme
