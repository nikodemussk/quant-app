#include <array>
// Domain and adapter tests: pure, fast, deterministic.
#include <gtest/gtest.h>

#include <random>
#include <unordered_map>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/lobster/lobster.hpp"
#include "adapters/inbound/moldudp64/moldudp64.hpp"
#include "adapters/outbound/journal/journal.hpp"
#include "adapters/outbound/ouch/ouch42.hpp"
#include "adapters/outbound/sim_venue/sim_venue.hpp"
#include "apps/simulation/replay.hpp"
#include "application/market_maker.hpp"
#include "domain/pricing/signal.hpp"
#include "domain/quoting/toxicity.hpp"
#include "platform/spsc_ring.hpp"

using namespace qa;

// ---------------------------------------------------------------- order book
TEST(OrderBook, TracksBestLevelsAsLevelsComeAndGo) {
    OrderBook b(Price{100});
    b.set_level(Side::Buy, Price{100'000}, Qty{300});
    b.set_level(Side::Buy, Price{99'900}, Qty{200});
    b.set_level(Side::Sell, Price{100'200}, Qty{100});
    b.set_level(Side::Sell, Price{100'100}, Qty{400});
    auto t = b.top();
    EXPECT_EQ(t.bid, Price{100'000});
    EXPECT_EQ(t.ask, Price{100'100});
    EXPECT_EQ(t.ask_qty, Qty{400});
    b.set_level(Side::Sell, Price{100'100}, Qty{0});
    b.set_level(Side::Buy, Price{100'000}, Qty{0});
    t = b.top();
    EXPECT_EQ(t.bid, Price{99'900});
    EXPECT_EQ(t.ask, Price{100'200});
}

TEST(OrderBook, RecentresWhenPriceWalksOutOfTheWindow) {
    OrderBook b(Price{100}, 64);
    b.set_level(Side::Buy, Price{100'000}, Qty{100});
    b.set_level(Side::Buy, Price{100'000 + 100 * 200}, Qty{500});  // 200 ticks away: outside a 64-tick window
    EXPECT_EQ(b.top().bid, Price{120'000});
    EXPECT_EQ(b.level(Side::Buy, Price{120'000}), Qty{500});
    EXPECT_EQ(b.level(Side::Buy, Price{100'000}), Qty{100});  // the old level is kept, not dropped
    b.set_level(Side::Buy, Price{120'000}, Qty{0});
    EXPECT_EQ(b.top().bid, Price{100'000});
}

TEST(OrderBook, FarStubQuotesNeverDisturbTheLevelsNearTheTouch) {
    // Pre-market style: a stub ask at $199,999.99 and a stub bid at $0.01 around a real $140 market.
    OrderBook b(Price{100});
    b.set_level(Side::Buy, Price{1'400'000}, Qty{300});
    b.set_level(Side::Sell, Price{1'400'100}, Qty{200});
    b.set_level(Side::Sell, Price{1'999'999'900}, Qty{100});
    b.set_level(Side::Buy, Price{100}, Qty{100});
    b.set_level(Side::Buy, Price{1'400'000}, Qty{400});
    EXPECT_EQ(b.top().bid, Price{1'400'000});
    EXPECT_EQ(b.top().bid_qty, Qty{400});
    EXPECT_EQ(b.top().ask, Price{1'400'100});
    b.set_level(Side::Sell, Price{1'400'100}, Qty{0});  // real asks gone: the stub becomes the touch
    EXPECT_EQ(b.top().ask, Price{1'999'999'900});
    EXPECT_EQ(b.level(Side::Buy, Price{100}), Qty{100});
    EXPECT_EQ(b.overflow_levels(), 2u);
}

TEST(OrderBook, NextLevelSkipsGapsAndReachesTheOverflow) {
    OrderBook b(Price{100}, 64);
    b.set_level(Side::Buy, Price{100'000}, Qty{100});
    b.set_level(Side::Buy, Price{99'700}, Qty{200});
    b.set_level(Side::Buy, Price{10'000}, Qty{300});      // far below: overflow
    b.set_level(Side::Sell, Price{100'100}, Qty{100});
    b.set_level(Side::Sell, Price{100'400}, Qty{50});
    EXPECT_EQ(b.next_level(Side::Buy, Price{100'000}).first, Price{99'700});
    EXPECT_EQ(b.next_level(Side::Buy, Price{99'700}).first, Price{10'000});
    EXPECT_TRUE(b.next_level(Side::Buy, Price{10'000}).first.is_none());
    EXPECT_EQ(b.next_level(Side::Sell, Price{100'100}).first, Price{100'400});
    EXPECT_EQ(b.next_level(Side::Sell, Price{100'100}).second, Qty{50});
}

// ---------------------------------------------------------------- L3 order store
TEST(OrderStore, MatchesStdUnorderedMapUnderRandomChurn) {
    OrderStore s(1 << 12);
    std::unordered_map<std::uint64_t, std::int64_t> ref;
    std::mt19937_64 rng(7);
    for (int i = 0; i < 200'000; ++i) {
        const std::uint64_t id = 1 + rng() % 3000;
        if (rng() % 3 == 0) { s.erase(id); ref.erase(id); }
        else {
            const std::int64_t q = static_cast<std::int64_t>(rng() % 1000);
            ASSERT_TRUE(s.insert(VenueOrder{id, 1, static_cast<std::uint32_t>(q), Side::Buy, 1}));
            ref[id] = q;
        }
    }
    EXPECT_EQ(s.size(), ref.size());
    for (auto& [id, q] : ref) { auto* o = s.find(id); ASSERT_NE(o, nullptr); EXPECT_EQ(o->qty().v, q); }
}

// ---------------------------------------------------------------- order state machine
TEST(OrderStateMachine, AllowsTheLifecycleAndRejectsIllegalMoves) {
    Order o;
    EXPECT_TRUE(o.transition(OrderState::PendingNew));
    EXPECT_TRUE(o.transition(OrderState::Live));
    EXPECT_TRUE(o.transition(OrderState::PartiallyFilled));
    EXPECT_TRUE(o.transition(OrderState::PendingCancel));
    EXPECT_TRUE(o.transition(OrderState::Cancelled));
    EXPECT_FALSE(o.transition(OrderState::Live));  // a cancelled order can't come back to life
    EXPECT_EQ(o.state, OrderState::Cancelled);
    Order f;
    (void)f.transition(OrderState::PendingNew);
    (void)f.transition(OrderState::Live);
    (void)f.transition(OrderState::Filled);
    EXPECT_FALSE(f.transition(OrderState::PendingCancel));
}

// ---------------------------------------------------------------- quoting
TEST(Quoter, StaysOnTickGridNeverCrossesAndSkewsAgainstInventory) {
    QuotePolicy p;
    Quoter q(p);
    q.set_tick(Price{100});
    BookTop top{Price{100'000}, Qty{500}, Price{100'300}, Qty{500}};
    const FairValue fv = microprice(top);
    const QuoteCoefficients c{200.0, 150.0};
    const auto flat = q.decide(fv, top, Qty{0}, c);
    ASSERT_TRUE(flat.bid.active());
    ASSERT_TRUE(flat.ask.active());
    EXPECT_EQ(flat.bid.price.v % 100, 0);
    EXPECT_EQ(flat.ask.price.v % 100, 0);
    EXPECT_LT(flat.bid.price, top.ask);
    EXPECT_GT(flat.ask.price, top.bid);
    const auto longq = q.decide(fv, top, Qty{500}, c);  // long inventory: both quotes move down
    EXPECT_LE(longq.bid.price, flat.bid.price);
    EXPECT_LE(longq.ask.price, flat.ask.price);
    const auto maxed = q.decide(fv, top, p.max_position, c);  // at the limit: no more buying
    EXPECT_FALSE(maxed.bid.active());
    EXPECT_TRUE(maxed.ask.active());
    const auto near = q.decide(fv, top, Qty{p.max_position.v - 7}, c);  // 7 shares of room: less than a lot
    EXPECT_FALSE(near.bid.active());
    EXPECT_EQ(near.ask.qty.v % p.lot.v, 0);
}

TEST(ToxicityMonitor, PausesAfterAWindowOfLosingFillsAndResumesAfterTheCoolOff) {
    ToxicityPolicy p;
    p.enabled = true;
    p.window_fills = 3;
    p.pause_ns = 10 * kNsPerSec;
    p.rebate_per_share = 20;
    ToxicityMonitor m(p);
    // Three bids filled at 100.00, mid 1 s later at 99.99: -100 + 20 rebate = -80 per share, toxic.
    for (int i = 0; i < 3; ++i) m.on_fill(Timestamp{i * kNsPerMs}, Side::Buy, Price{1'000'000}, Qty{100});
    EXPECT_FALSE(m.update(Timestamp{500 * kNsPerMs}, 999'900));  // horizons not reached: nothing scored yet
    EXPECT_TRUE(m.update(Timestamp{2 * kNsPerSec}, 999'900));
    EXPECT_TRUE(m.update(Timestamp{11 * kNsPerSec}, 999'900));   // still cooling off
    EXPECT_FALSE(m.update(Timestamp{13 * kNsPerSec}, 999'900));  // resumed with a fresh window
    EXPECT_EQ(m.pauses(), 1);
}

// ---------------------------------------------------------------- risk
TEST(PreTradeRisk, EachCheckFiresInOrder) {
    RiskLimits lim;
    lim.max_msgs_per_second = 2;
    lim.max_position = Qty{1000};
    PreTradeRisk r(lim, Price{100});
    const Order none{};
    const Timestamp t{kNsPerSec};
    auto order = [](std::int64_t px, std::int64_t q, Side s = Side::Buy) { return NewOrder{OrderId{1}, {}, s, Price{px}, Qty{q}, false}; };
    EXPECT_EQ(r.check(order(100'050, 100), 100'000, Qty{0}, none, t), RiskVerdict::BadTick);
    EXPECT_EQ(r.check(order(100'000, 150), 100'000, Qty{0}, none, t), RiskVerdict::BadLot);
    EXPECT_EQ(r.check(order(200'000, 100), 100'000, Qty{0}, none, t), RiskVerdict::Collar);
    EXPECT_EQ(r.check(order(100'000, 100), 100'000, Qty{1000}, none, t), RiskVerdict::Position);
    Order ask_resting;
    ask_resting.side = Side::Sell; ask_resting.price = Price{100'000}; ask_resting.state = OrderState::Live;
    EXPECT_EQ(r.check(order(100'000, 100), 100'000, Qty{0}, ask_resting, t), RiskVerdict::SelfTrade);
    EXPECT_EQ(r.check(order(100'000, 100), 100'000, Qty{0}, none, t), RiskVerdict::Ok);
    EXPECT_EQ(r.check(order(100'000, 100), 100'000, Qty{0}, none, t), RiskVerdict::Ok);
    EXPECT_EQ(r.check(order(100'000, 100), 100'000, Qty{0}, none, t), RiskVerdict::Throttle);
    r.kill_switch().trip();
    EXPECT_EQ(r.check(order(100'000, 100), 100'000, Qty{0}, none, Timestamp{10 * kNsPerSec}), RiskVerdict::KillSwitch);
}

TEST(PreTradeRisk, APositionBeyondTheLimitMayOnlyGetSmaller) {
    RiskLimits lim;
    lim.max_position = Qty{1000};
    lim.max_order_qty = Qty{5000};
    PreTradeRisk r(lim, Price{100});
    auto check = [&](Side s, std::int64_t q, std::int64_t position) {
        return r.check(NewOrder{OrderId{1}, {}, s, Price{100'000}, Qty{q}, false}, 100'000, Qty{position}, Order{}, Timestamp{kNsPerSec});
    };
    for (const int way : {1, -1}) {
        const Side down = way > 0 ? Side::Sell : Side::Buy, up = way > 0 ? Side::Buy : Side::Sell;
        EXPECT_EQ(check(down, 200, way * 2000), RiskVerdict::Ok);        // 1800: still too large, but smaller
        EXPECT_EQ(check(down, 2000, way * 2000), RiskVerdict::Ok);       // flat
        EXPECT_EQ(check(up, 100, way * 2000), RiskVerdict::Position);
        EXPECT_EQ(check(down, 3100, way * 2000), RiskVerdict::Position);  // too large on the other side
        EXPECT_EQ(check(down, 3900, way * 2000), RiskVerdict::Position);
    }
}

// ---------------------------------------------------------------- ITCH 5.0
namespace {
struct BookSink {
    OrderBook book{Price{100}};
    int messages = 0;
    std::int64_t traded = 0;
    std::vector<MarketEventType> events;
    void on_event(const MarketEvent& e) noexcept {
        events.push_back(e.type);
        if (e.type == MarketEventType::Execute) traded += e.qty.v;
    }
    void on_level_delta(Side s, Price p, Qty d) noexcept { book.add(s, p, d); }
    void on_message_end(Timestamp) noexcept { ++messages; }
};
void be16(std::uint8_t* p, std::uint32_t v) { p[0] = std::uint8_t(v >> 8); p[1] = std::uint8_t(v); }
void be32(std::uint8_t* p, std::uint32_t v) { p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v); }
void be64(std::uint8_t* p, std::uint64_t v) { be32(p, std::uint32_t(v >> 32)); be32(p + 4, std::uint32_t(v)); }
std::vector<std::uint8_t> msg(char type, std::size_t len) {
    std::vector<std::uint8_t> m(len, 0);
    m[0] = std::uint8_t(type); be16(&m[1], 7);
    return m;
}
}  // namespace

TEST(Itch50, BuildsTheBookFromAddExecuteCancelReplaceDelete) {
    BookSink sink;
    itch::EventSource<BookSink> b(sink, 1024);
    auto add = [&](std::uint64_t ref, char side, std::uint32_t qty, std::uint32_t px) {
        auto m = msg('A', 36); be64(&m[11], ref); m[19] = std::uint8_t(side); be32(&m[20], qty);
        std::memcpy(&m[24], "AAPL    ", 8); be32(&m[32], px);
        ASSERT_TRUE(b.on_message(m.data(), m.size()));
    };
    add(1, 'B', 300, 5'800'000);
    add(2, 'B', 200, 5'800'000);
    add(3, 'S', 100, 5'801'000);
    EXPECT_EQ(sink.book.top().bid_qty, Qty{500});
    auto e = msg('E', 31); be64(&e[11], 1); be32(&e[19], 100);
    ASSERT_TRUE(b.on_message(e.data(), e.size()));
    EXPECT_EQ(sink.book.top().bid_qty, Qty{400});
    EXPECT_EQ(sink.traded, 100);
    auto x = msg('X', 23); be64(&x[11], 2); be32(&x[19], 200);
    ASSERT_TRUE(b.on_message(x.data(), x.size()));
    EXPECT_EQ(sink.book.top().bid_qty, Qty{200});
    auto u = msg('U', 35); be64(&u[11], 3); be64(&u[19], 4); be32(&u[27], 700); be32(&u[31], 5'802'000);
    ASSERT_TRUE(b.on_message(u.data(), u.size()));
    EXPECT_EQ(sink.book.top().ask, Price{5'802'000});
    EXPECT_EQ(sink.book.top().ask_qty, Qty{700});
    auto d = msg('D', 19); be64(&d[11], 1);
    ASSERT_TRUE(b.on_message(d.data(), d.size()));
    EXPECT_TRUE(sink.book.top().bid.is_none());
    EXPECT_EQ(b.live_orders(), 1u);
    // A replace is reported as a delete followed by a submit (priority is lost).
    // Events: 3 submits, execute, partial cancel, replace (delete + submit), delete.
    ASSERT_EQ(sink.events.size(), 8u);
    EXPECT_EQ(sink.events[4], MarketEventType::PartialCancel);
    EXPECT_EQ(sink.events[5], MarketEventType::Delete);
    EXPECT_EQ(sink.events[6], MarketEventType::Submit);
}

TEST(Itch50, RejectsTruncatedMessages) {
    BookSink sink;
    itch::EventSource<BookSink> b(sink, 1024);
    auto m = msg('A', 20);
    EXPECT_FALSE(b.on_message(m.data(), m.size()));
}

// ---------------------------------------------------------------- LOBSTER
TEST(Lobster, DiffEmitsOnlyChangedLevels) {
    lobster::Snapshot a = lobster::empty_snapshot(), b = lobster::empty_snapshot();
    a.ask_px[0] = Price{101}; a.ask_q[0] = Qty{100}; a.ask_px[1] = Price{102}; a.ask_q[1] = Qty{200};
    a.bid_px[0] = Price{100}; a.bid_q[0] = Qty{300};
    b = a;
    b.ask_px[0] = Price{102}; b.ask_q[0] = Qty{250};  // 101 gone, 102 changed
    b.ask_px[1] = Price{103}; b.ask_q[1] = Qty{50};   // 103 new
    struct S { std::vector<std::tuple<Side, std::int64_t, std::int64_t>> out; void on_level(Side s, Price p, Qty q) { out.emplace_back(s, p.v, q.v); } } s;
    lobster::apply_diff(a, b, 10, s);
    ASSERT_EQ(s.out.size(), 3u);
    EXPECT_EQ(s.out[0], std::make_tuple(Side::Sell, std::int64_t{101}, std::int64_t{0}));
    EXPECT_EQ(s.out[1], std::make_tuple(Side::Sell, std::int64_t{102}, std::int64_t{250}));
    EXPECT_EQ(s.out[2], std::make_tuple(Side::Sell, std::int64_t{103}, std::int64_t{50}));
}

TEST(Lobster, DiffSurvivesAnEmptyLevelMidRow) {
    lobster::Snapshot a = lobster::empty_snapshot();
    a.ask_px[0] = Price{101}; a.ask_q[0] = Qty{100}; a.ask_px[1] = Price{102}; a.ask_q[1] = Qty{200};
    lobster::Snapshot b = a;
    b.ask_q[0] = Qty{0};  // best level reported with size 0: must not wipe the levels behind it
    struct S { OrderBook book{Price{1}}; void on_level(Side s, Price p, Qty q) { book.set_level(s, p, q); } } s;
    lobster::apply_diff(lobster::empty_snapshot(), a, 10, s);
    lobster::apply_diff(a, b, 10, s);
    EXPECT_EQ(s.book.top().ask, Price{102});
    EXPECT_EQ(s.book.top().ask_qty, Qty{200});
}

// ---------------------------------------------------------------- simulated venue
TEST(SimVenue, FillsOnlyAfterTheQueueAheadIsConsumed) {
    SimVenueConfig cfg;
    cfg.order_latency_ns = 0;
    cfg.report_latency_ns = 0;
    SimVenue v(cfg);
    v.on_level(Side::Buy, Price{100'000}, Qty{300});
    v.on_level(Side::Sell, Price{100'100}, Qty{300});
    v.send(NewOrder{OrderId{1}, {}, Side::Buy, Price{100'000}, Qty{100}, false}, Timestamp{1});
    v.advance_to(Timestamp{1});
    std::vector<ExecutionReport> reps;
    auto grab = [&](const ExecutionReport& r) { reps.push_back(r); };
    v.on_event(lobster::Event{Timestamp{2}, lobster::EventType::Execute, Side::Buy, Price{100'000}, Qty{200}, 9});
    v.deliver(Timestamp{2}, grab);
    ASSERT_EQ(reps.size(), 1u);
    EXPECT_EQ(reps[0].type, ExecType::Ack);
    v.on_event(lobster::Event{Timestamp{3}, lobster::EventType::Execute, Side::Buy, Price{100'000}, Qty{150}, 9});
    v.deliver(Timestamp{3}, grab);
    ASSERT_EQ(reps.size(), 2u);
    EXPECT_EQ(reps[1].type, ExecType::Fill);
    EXPECT_EQ(reps[1].qty, Qty{50});  // 300 ahead, 350 executed: 50 reached us
    EXPECT_FALSE(reps[1].removed_liquidity);
}

TEST(OrderBook, OffGridPricesNeverShareASlot) {
    OrderBook b(Price{100});
    b.add(Side::Buy, Price{1'000'000}, Qty{100});   // $100.00
    b.add(Side::Buy, Price{1'000'050}, Qty{300});   // $100.005, a half-penny price
    b.add(Side::Buy, Price{999'900}, Qty{200});     // $99.99
    EXPECT_EQ(b.level(Side::Buy, Price{1'000'000}), Qty{100});
    EXPECT_EQ(b.level(Side::Buy, Price{1'000'050}), Qty{300});
    EXPECT_EQ(b.top().bid, Price{1'000'050});
    EXPECT_EQ(b.next_level(Side::Buy, Price{1'000'050}).first, Price{1'000'000});
    EXPECT_EQ(b.next_level(Side::Buy, Price{1'000'000}).first, Price{999'900});
    b.add(Side::Buy, Price{1'000'050}, Qty{-300});
    EXPECT_EQ(b.top().bid, Price{1'000'000});
}

TEST(Itch50, MalformedAddsAreRejectedWholeAndLeaveNoTrace) {
    struct Count {
        int events{0}, deltas{0};
        void on_event(const MarketEvent&) { ++events; }
        void on_level_delta(Side, Price, Qty) { ++deltas; }
        void on_message_end(Timestamp) {}
    } sink;
    itch::EventSource<Count> src(sink);
    auto add = [](std::uint64_t ref) {
        std::array<std::uint8_t, itch::kLenAddOrder> m{};
        m[0] = 'A';
        for (int i = 0; i < 8; ++i) m[11 + i] = static_cast<std::uint8_t>(ref >> (56 - 8 * i));
        m[19] = 'B';
        m[23] = 100;           // 100 shares
        m[34] = 0x27; m[35] = 0x10;  // price 10000 = $1.00
        return m;
    };
    auto a1 = add(7);
    EXPECT_TRUE(src.on_message(a1.data(), a1.size()));
    EXPECT_FALSE(src.on_message(a1.data(), a1.size()));  // the same reference twice
    auto a0 = add(0);
    EXPECT_FALSE(src.on_message(a0.data(), a0.size()));  // reference 0 is reserved
    EXPECT_EQ(sink.events, 1);
    EXPECT_EQ(sink.deltas, 1);
    EXPECT_EQ(src.live_orders(), 1u);
}

namespace moldtest {
struct Log {
    std::vector<int> got;
    int gaps{0}, recovered{0};
    void on_message(const std::uint8_t* m, std::size_t, Timestamp) { got.push_back(m[0]); }
    void on_gap(std::uint64_t, std::uint64_t, Timestamp) { ++gaps; }
    void on_recovered(Timestamp) { ++recovered; }
    void on_unrecoverable(Timestamp) {}
};
struct Rewind {  // message n is the single byte n
    std::uint64_t first{0}, count{0};
    std::int64_t due{0};
    void request(std::uint64_t f, std::uint64_t c, Timestamp now) { first = f; count = c; due = now.ns + 100; }
    bool ready(Timestamp now) const { return now.ns >= due; }
    template <class F> bool fetch(F&& d) {
        for (auto s = first; s < first + count; ++s) { const std::uint8_t b = static_cast<std::uint8_t>(s); d(s, &b, 1); }
        return true;
    }
};
std::vector<std::uint8_t> packet(std::uint64_t seq, std::initializer_list<int> msgs) {
    std::vector<std::uint8_t> p(20, 0);
    std::memcpy(p.data(), "SESSION001", 10);
    for (int i = 0; i < 8; ++i) p[10 + i] = static_cast<std::uint8_t>(seq >> (56 - 8 * i));
    p[19] = static_cast<std::uint8_t>(msgs.size());
    for (int m : msgs) { p.push_back(0); p.push_back(1); p.push_back(static_cast<std::uint8_t>(m)); }
    return p;
}
}  // namespace moldtest

TEST(MoldUdp64, DropsDuplicatesHoldsAfterAGapAndRecoversInOrder) {
    using namespace moldtest;
    Log log;
    Rewind rw;
    mold::Session<Log, Rewind> s(log, rw);
    auto feed = [&](std::uint64_t seq, std::initializer_list<int> m, std::int64_t t) { auto p = packet(seq, m); s.on_packet(p.data(), p.size(), Timestamp{t}); };
    feed(1, {1, 2}, 10);
    feed(1, {1, 2}, 11);        // the same packet from the B line
    feed(2, {2, 3}, 12);        // partial overlap: only 3 is new
    feed(6, {6, 7}, 20);        // 4 and 5 lost: gap, 6 and 7 held
    EXPECT_EQ(log.gaps, 1);
    EXPECT_FALSE(s.healthy());
    feed(8, {8}, 50);           // still waiting for the rewinder (due at 120)
    EXPECT_EQ(log.got, (std::vector<int>{1, 2, 3}));
    feed(9, {9}, 200);          // the answer has arrived: 4 5, then the held 6 7 8, then 9
    EXPECT_TRUE(s.healthy());
    EXPECT_EQ(log.recovered, 1);
    EXPECT_EQ(log.got, (std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8, 9}));
    EXPECT_EQ(s.stats().duplicates, 3u);
}

TEST(MarketMaker, FeedGapPullsQuotesUntilRecovered) {
    SimVenueConfig vc;
    vc.order_latency_ns = 0;
    vc.report_latency_ns = 0;
    SimVenue venue(vc);
    SimClock clock;
    MemoryJournal journal;
    MarketMakerConfig cfg;
    cfg.initial_var_per_sec = 1e4;
    cfg.book_includes_own_orders = false;
    ReplayMarketMaker mm(cfg, venue, clock, journal);
    auto level = [&](Side s, std::int64_t px, std::int64_t q) { venue.on_level(s, Price{px}, Qty{q}); mm.on_level(s, Price{px}, Qty{q}); };
    auto step = [&](std::int64_t t) {
        mm.on_book_changed(Timestamp{t});
        venue.advance_to(Timestamp{t});
        venue.deliver(Timestamp{t}, [&](const ExecutionReport& r) { mm.on(r); });
    };
    level(Side::Buy, 1'000'000, 5'000);
    level(Side::Sell, 1'000'100, 5'000);
    mm.on_timer(Timestamp{1});
    step(1);
    ASSERT_TRUE(mm.bid().working() && mm.ask().working());
    mm.on_feed_state(false, Timestamp{2});            // FeedGapDetected
    step(2);
    EXPECT_FALSE(mm.bid().working());
    EXPECT_FALSE(mm.ask().working());
    level(Side::Buy, 1'000'000, 6'000);               // book updates keep arriving (held messages, recovery)
    step(3);
    EXPECT_FALSE(mm.bid().working());                  // ... but nothing is quoted on an untrusted book
    mm.on_feed_state(true, Timestamp{4});
    step(4);
    EXPECT_TRUE(mm.bid().working() && mm.ask().working());
}

// The error behind every profit reported before 30 December 2026: an order displayed at our price that trades at a better
// one (ITCH 'C') never reached us, and older orders in front of us stay where they are.
TEST(SimVenue, ATradeAtABetterPriceThanOursDoesNotFillUs) {
    for (const Side side : {Side::Buy, Side::Sell}) for (const bool legacy : {false, true}) {
        SimVenueConfig cfg;
        cfg.order_latency_ns = cfg.report_latency_ns = 0;
        cfg.legacy_fills = legacy;
        SimVenue v(cfg);
        const std::int64_t up = side == Side::Buy ? 100 : -100;  // towards the other side
        const Price px{100'000}, better{px.v + up}, worse{px.v - up};
        std::int64_t filled = 0;
        const auto collect = [&](std::int64_t t) { v.advance_to(Timestamp{t}); v.deliver(Timestamp{t}, [&](const ExecutionReport& r) { if (r.type == ExecType::Fill) filled += r.qty.v; }); return filled; };
        const auto trade = [&](std::int64_t t, Price shown, std::uint64_t id, Price at) {
            v.on_event(MarketEvent{Timestamp{t}, MarketEventType::Execute, side, shown, Qty{100}, id, at});
            v.on_level_delta(side, shown, Qty{-100});
            return collect(t);
        };
        v.on_level(side == Side::Buy ? Side::Sell : Side::Buy, Price{px.v + 3 * up}, Qty{300});
        v.on_event(MarketEvent{Timestamp{1}, MarketEventType::Submit, side, px, Qty{300}, 1});
        v.on_level_delta(side, px, Qty{300});
        v.send(NewOrder{OrderId{7}, {}, side, px, Qty{500}, false}, Timestamp{2});
        v.advance_to(Timestamp{2});
        v.on_event(MarketEvent{Timestamp{3}, MarketEventType::Submit, side, px, Qty{400}, 2});  // behind us
        v.on_level_delta(side, px, Qty{400});
        EXPECT_EQ(trade(4, px, 2, better), legacy ? 100 : 0);
        if (legacy) continue;
        EXPECT_DOUBLE_EQ(v.true_queue_ahead(OrderId{7}), 300);
        EXPECT_EQ(trade(5, px, 1, better), 0);  // one in front of us left this way
        EXPECT_DOUBLE_EQ(v.true_queue_ahead(OrderId{7}), 200);
        EXPECT_EQ(trade(6, px, 2, Price::none()), 100);  // an ordinary trade behind us would have been ours
        EXPECT_EQ(trade(7, worse, 3, px), 200);           // displayed behind our price, traded at it: ours too
        const auto hidden = [&](std::int64_t t, Price at) {  // the message always says buy
            v.on_event(MarketEvent{Timestamp{t}, MarketEventType::ExecuteHidden, Side::Buy, at, Qty{100}, 0});
            return collect(t);
        };
        EXPECT_EQ(hidden(8, better), 200);
        EXPECT_EQ(hidden(9, px), 200);     // others are displayed at our price: it can't have come before all of us
        EXPECT_EQ(hidden(10, worse), 300);
    }
}

TEST(SimVenue, FifoQueueOnlyMovesForOrdersThatWereAheadOfUs) {
    SimVenueConfig cfg;
    cfg.order_latency_ns = 0;
    cfg.report_latency_ns = 0;
    SimVenue v(cfg);
    std::vector<ExecutionReport> reps;
    auto grab = [&](const ExecutionReport& r) { reps.push_back(r); };
    const Price px{100'000};
    // Two orders rest at our price before we join (A: 200, B: 100), so 300 shares are ahead of us.
    v.on_event(MarketEvent{Timestamp{1}, MarketEventType::Submit, Side::Buy, px, Qty{200}, 1});
    v.on_level_delta(Side::Buy, px, Qty{200});
    v.on_event(MarketEvent{Timestamp{1}, MarketEventType::Submit, Side::Buy, px, Qty{100}, 2});
    v.on_level_delta(Side::Buy, px, Qty{100});
    v.on_level(Side::Sell, Price{100'100}, Qty{300});
    v.send(NewOrder{OrderId{7}, {}, Side::Buy, px, Qty{100}, false}, Timestamp{2});
    v.advance_to(Timestamp{2});
    // C joins behind us. Its cancel must not move us forward (pro rata would have).
    v.on_event(MarketEvent{Timestamp{3}, MarketEventType::Submit, Side::Buy, px, Qty{500}, 3});
    v.on_level_delta(Side::Buy, px, Qty{500});
    v.on_event(MarketEvent{Timestamp{4}, MarketEventType::PartialCancel, Side::Buy, px, Qty{400}, 3});
    v.on_level_delta(Side::Buy, px, Qty{-400});
    // A cancels: 100 still ahead (B). B trades: we are at the front, nothing filled yet.
    v.on_event(MarketEvent{Timestamp{5}, MarketEventType::Delete, Side::Buy, px, Qty{200}, 1});
    v.on_level_delta(Side::Buy, px, Qty{-200});
    v.on_event(MarketEvent{Timestamp{6}, MarketEventType::Execute, Side::Buy, px, Qty{100}, 2});
    v.on_level_delta(Side::Buy, px, Qty{-100});
    v.deliver(Timestamp{6}, grab);
    ASSERT_EQ(reps.size(), 1u);  // just the ack
    // The engine now executes C, which joined after us: in reality that trade would have been ours.
    v.on_event(MarketEvent{Timestamp{7}, MarketEventType::Execute, Side::Buy, px, Qty{60}, 3});
    v.deliver(Timestamp{7}, grab);
    ASSERT_EQ(reps.size(), 2u);
    EXPECT_EQ(reps[1].type, ExecType::Fill);
    EXPECT_EQ(reps[1].qty, Qty{60});
}

TEST(Quoter, ThinTouchRuleStepsBackOrPullsButNeverStrandsInventory) {
    QuotePolicy p;
    p.min_level_qty = 1000;
    p.pull_imbalance = 2.0;
    const BookTop top{Price{100'000}, Qty{300}, Price{100'100}, Qty{300}};  // both sides thin
    const FairValue fv = microprice(top);
    const QuoteCoefficients c{0.0, 50.0};
    auto make = [&](bool step_back, bool exempt) {
        QuotePolicy x = p;
        x.thin_step_back = step_back;
        x.thin_exempt_reducing = exempt;
        Quoter q(x);
        q.set_tick(Price{100});
        return q;
    };
    const auto pulled = make(false, false).decide(fv, top, Qty{0}, c);
    EXPECT_FALSE(pulled.bid.active());
    EXPECT_FALSE(pulled.ask.active());
    const auto back = make(true, false).decide(fv, top, Qty{0}, c);
    EXPECT_EQ(back.bid.price, Price{99'900});   // one tick behind the thin level
    EXPECT_EQ(back.ask.price, Price{100'200});
    const auto short_pos = make(false, true).decide(fv, top, Qty{-200}, c);
    EXPECT_TRUE(short_pos.bid.active());   // short: the bid reduces risk, so it stays
    EXPECT_FALSE(short_pos.ask.active());
}

TEST(SignalFeatures, SignsFollowTheFlow) {
    SignalFeatures f;
    const Price tick{100};
    BookTop t{Price{100'000}, Qty{500}, Price{100'100}, Qty{500}};
    f.on_book(Timestamp{kNsPerSec}, t, 1500, 1500, tick);
    EXPECT_DOUBLE_EQ(f.values()[kImb1], 0.0);
    // Bids added at the touch: OFI and imbalance go positive.
    t.bid_qty = Qty{900};
    f.on_book(Timestamp{kNsPerSec + 1000}, t, 1900, 1500, tick);
    EXPECT_GT(f.values()[kOfiFast], 0.0);
    EXPECT_GT(f.values()[kImb1], 0.0);
    // A resting offer is lifted: buyer-initiated, trade flow positive.
    f.on_market_event(MarketEvent{Timestamp{kNsPerSec + 2000}, MarketEventType::Execute, Side::Sell, t.ask, Qty{300}, 1});
    t.ask_qty = Qty{200};
    f.on_book(Timestamp{kNsPerSec + 3000}, t, 1900, 1200, tick);
    EXPECT_GT(f.values()[kTfiFast], 0.0);
    const double tfi = f.values()[kTfiFast];
    // Ten seconds of quiet: the 1 s flow decays to almost nothing, the 10 s one to about e^-1.
    const double slow = f.values()[kTfiSlow];
    f.on_book(Timestamp{11 * kNsPerSec + 3000}, t, 1900, 1200, tick);
    EXPECT_LT(f.values()[kTfiFast], tfi * 1e-3);
    EXPECT_NEAR(f.values()[kTfiSlow], slow * std::exp(-1.0), slow * 0.05);  // the depth normaliser drifts a little too
    // A model reads the features linearly and is clamped.
    SignalModel m;
    m.weights[kImb1] = 100.0;
    EXPECT_DOUBLE_EQ(m.predict_ticks(f.values()), m.clamp_ticks);
}

TEST(SimVenue, ImpactModelMakesDisplacedSizeAbsorbTheNextAggressor) {
    auto run = [](double half_life) {
        SimVenueConfig cfg;
        cfg.order_latency_ns = 0;
        cfg.report_latency_ns = 0;
        cfg.impact_half_life_s = half_life;
        SimVenue v(cfg);
        std::int64_t filled = 0;
        auto grab = [&](const ExecutionReport& r) { if (r.type == ExecType::Fill) filled += r.qty.v; };
        const Price px{100'000};
        v.on_level(Side::Sell, Price{100'100}, Qty{500});
        // We are alone at the bid; two orders join behind us and are hit by aggressors, 100 shares each.
        v.send(NewOrder{OrderId{1}, {}, Side::Buy, px, Qty{100}, false}, Timestamp{1});
        v.advance_to(Timestamp{1});
        for (std::uint64_t id : {10ull, 11ull}) {
            v.on_event(MarketEvent{Timestamp{2}, MarketEventType::Submit, Side::Buy, px, Qty{100}, id});
            v.on_level_delta(Side::Buy, px, Qty{100});
        }
        v.on_event(MarketEvent{Timestamp{3}, MarketEventType::Execute, Side::Buy, px, Qty{100}, 10});  // would have been ours
        v.on_level_delta(Side::Buy, px, Qty{-100});
        // We rejoin at once. In the recording order 11 is the only one left and trades next; with us there,
        // order 10 never traded, so it and order 11 are both ahead of our new order.
        v.send(NewOrder{OrderId{2}, {}, Side::Buy, px, Qty{100}, false}, Timestamp{4});
        v.advance_to(Timestamp{4});
        v.on_event(MarketEvent{Timestamp{5}, MarketEventType::Execute, Side::Buy, px, Qty{100}, 11});
        v.on_level_delta(Side::Buy, px, Qty{-100});
        // A third order joins behind and is hit.
        v.on_event(MarketEvent{Timestamp{6}, MarketEventType::Submit, Side::Buy, px, Qty{100}, 12});
        v.on_level_delta(Side::Buy, px, Qty{100});
        v.on_event(MarketEvent{Timestamp{7}, MarketEventType::Execute, Side::Buy, px, Qty{100}, 12});
        v.deliver(Timestamp{10}, grab);
        return filled;
    };
    EXPECT_EQ(run(0.0), 200);     // no impact: the rejoined order is filled by the third aggressor
    EXPECT_EQ(run(3600.0), 100);  // impact: that aggressor is absorbed by the size we displaced
}

TEST(SimVenue, MarketableOrderTakesLiquidityAtBookPrices) {
    SimVenueConfig cfg;
    cfg.order_latency_ns = 0;
    cfg.report_latency_ns = 0;
    SimVenue v(cfg);
    v.on_level(Side::Sell, Price{100'100}, Qty{100});
    v.on_level(Side::Sell, Price{100'200}, Qty{500});
    v.send(NewOrder{OrderId{5}, {}, Side::Buy, Price{100'200}, Qty{300}, true}, Timestamp{1});
    v.advance_to(Timestamp{1});
    std::vector<ExecutionReport> reps;
    v.deliver(Timestamp{1}, [&](const ExecutionReport& r) { reps.push_back(r); });
    ASSERT_EQ(reps.size(), 3u);  // accepted, then two executions; fully filled, so no IOC cancel
    EXPECT_EQ(reps[0].type, ExecType::Ack);
    EXPECT_EQ(reps[1].price, Price{100'100});
    EXPECT_EQ(reps[1].qty, Qty{100});
    EXPECT_EQ(reps[2].price, Price{100'200});
    EXPECT_EQ(reps[2].qty, Qty{200});
    EXPECT_TRUE(reps[2].removed_liquidity);
}

TEST(MarketMaker, AnOrderThatTradesOnArrivalDoesNotTripTheKillSwitch) {
    // Our bid reaches the venue after the ask has dropped to it: it takes liquidity at once.
    SimVenueConfig vc;
    vc.order_latency_ns = 0;
    vc.report_latency_ns = 0;
    SimVenue venue(vc);
    SimClock clock;
    MemoryJournal journal;
    MarketMakerConfig cfg;
    cfg.initial_var_per_sec = 1e4;
    ReplayMarketMaker mm(cfg, venue, clock, journal);
    auto level = [&](Side s, std::int64_t px, std::int64_t q) { venue.on_level(s, Price{px}, Qty{q}); mm.on_level(s, Price{px}, Qty{q}); };
    level(Side::Buy, 1'000'000, 500);
    level(Side::Sell, 1'000'200, 500);
    mm.on_timer(Timestamp{1});
    mm.on_book_changed(Timestamp{1});      // quotes go out (bid around 1'000'000)
    const Price bid = mm.bid().price;
    level(Side::Sell, 1'000'200, 0);
    level(Side::Sell, bid.v, 50);          // the ask moves onto our bid before the order arrives
    venue.advance_to(Timestamp{2});
    venue.deliver(Timestamp{2}, [&](const ExecutionReport& r) { mm.on(r); });
    EXPECT_FALSE(mm.killed());
    EXPECT_EQ(mm.position().shares(), Qty{50});
    EXPECT_EQ(mm.bid().state, OrderState::PartiallyFilled);
}

// ---------------------------------------------------------------- OUCH
TEST(Ouch42, EncodesFieldsAtSpecOffsets) {
    ouch::EnterOrderEncoder enc("AAPL", "QAPP");
    std::array<std::uint8_t, ouch::kEnterOrderLen> out{};
    enc.encode(NewOrder{OrderId{12345}, {}, Side::Sell, Price{5'801'200}, Qty{300}, false}, out.data());
    EXPECT_EQ(out[0], 'O');
    EXPECT_EQ(std::string(reinterpret_cast<char*>(&out[10]), 5), "12345");
    EXPECT_EQ(out[15], 'S');
    EXPECT_EQ(itch::be32(&out[16]), 300u);
    EXPECT_EQ(std::string(reinterpret_cast<char*>(&out[20]), 4), "AAPL");
    EXPECT_EQ(itch::be32(&out[28]), 5'801'200u);
}

// ---------------------------------------------------------------- SPSC ring
TEST(SpscRing, PreservesOrderAcrossThreads) {
    static SpscRing<std::uint64_t, 1024> ring;
    constexpr std::uint64_t N = 2'000'000;
    std::thread producer([] { for (std::uint64_t i = 0; i < N; ++i) while (!ring.try_push(i)) {} });
    std::uint64_t expect = 0, v = 0;
    while (expect < N) if (ring.try_pop(v)) { ASSERT_EQ(v, expect); ++expect; }
    producer.join();
}

// ---------------------------------------------------------------- market maker + replay (golden)
namespace {
lobster::Day tiny_day() {
    // A two-sided book that trades back and forth: enough for quotes, fills and a flatten.
    lobster::Day d;
    d.levels = 1;
    d.symbol = "TEST";
    lobster::Snapshot s = lobster::empty_snapshot();
    std::int64_t t = (9 * 3600 + 30 * 60) * kNsPerSec;
    std::mt19937_64 rng(3);
    std::int64_t bid = 1'000'000;
    for (int i = 0; i < 20'000; ++i) {
        t += 300 * kNsPerMs;
        const int r = static_cast<int>(rng() % 10);
        if (r == 0) bid += 100; else if (r == 1) bid -= 100;
        s.bid_px[0] = Price{bid}; s.bid_q[0] = Qty{500};
        s.ask_px[0] = Price{bid + 200}; s.ask_q[0] = Qty{500};
        const bool buy_side = rng() % 2 == 0;
        d.events.push_back(lobster::Event{Timestamp{t}, lobster::EventType::Execute, buy_side ? Side::Buy : Side::Sell,
                                          buy_side ? Price{bid} : Price{bid + 200}, Qty{600}, static_cast<std::uint64_t>(i)});
        d.books.push_back(s);
    }
    return d;
}
}  // namespace

TEST(Replay, IsDeterministicAndEndsFlatWithAConsistentLedger) {
    const auto day = tiny_day();
    BacktestConfig cfg;
    cfg.mm.initial_var_per_sec = 100.0 * 100.0;
    cfg.session.stop_quoting_ns = (11 * 3600) * kNsPerSec;
    cfg.session.flatten_ns = (11 * 3600 + 30) * kNsPerSec;
    const auto r1 = run_backtest(day, cfg);
    const auto r2 = run_backtest(day, cfg);
    EXPECT_GT(r1.fills, 0);
    EXPECT_EQ(r1.fills, r2.fills);
    EXPECT_DOUBLE_EQ(r1.net_pnl_usd, r2.net_pnl_usd);
    EXPECT_EQ(r1.final_position, 0);
    EXPECT_FALSE(r1.kill_switch);
    EXPECT_LE(r1.max_abs_position, cfg.mm.quote.max_position.v);
    std::int64_t net = 0;
    for (const auto& f : r1.fill_log) net += sign(f.side) * f.qty.v;
    EXPECT_EQ(net, r1.final_position);  // the fill log and the position agree
}
