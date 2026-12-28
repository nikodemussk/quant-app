// Queue value and fee-aware quoting: the estimate, the value model, and that both stay out of the way when off.
#include <gtest/gtest.h>

#include <vector>

#include "adapters/outbound/journal/journal.hpp"
#include "application/market_maker.hpp"
#include "platform/clock.hpp"

using namespace qa;

namespace {
MarketEvent ev(MarketEventType t, Side s, std::int64_t px, std::int64_t q, std::uint64_t id) { return {Timestamp{1}, t, s, Price{px}, Qty{q}, id}; }

struct Gateway {
    std::vector<NewOrder> sent;
    int cancels{0}, replaces{0};
    bool send(const NewOrder& o, Timestamp) noexcept { sent.push_back(o); return true; }
    bool cancel(OrderId, Timestamp) noexcept { ++cancels; return true; }
    bool replace(OrderId, Price, Qty, Timestamp) noexcept { ++replaces; return true; }
};

struct Rig {
    Gateway gw;
    SimClock clock;
    MemoryJournal journal{64};
    MarketMaker<Gateway, SimClock, MemoryJournal> mm;
    explicit Rig(const QuotePolicy& q) : mm([&] { MarketMakerConfig c; c.quote = q; c.book_includes_own_orders = false; return c; }(), gw, clock, journal) {
        level(Side::Buy, 100'000, 1000);
        level(Side::Sell, 100'100, 1000);
        mm.on_book_changed(Timestamp{1});
        for (const auto& o : gw.sent) mm.on(ExecutionReport{Timestamp{2}, o.id, ExecType::Ack, o.side, o.price, o.qty, o.qty, false});
    }
    void level(Side s, std::int64_t px, std::int64_t q) { mm.on_level(s, Price{px}, Qty{q}); }
};
}  // namespace

TEST(QueueTracker, MovesOnlyForOrdersThatWereAheadOfUs) {
    QueueTracker t;
    t.on_joined(OrderId{7}, Side::Buy, Price{100'000}, Qty{1000}, 50);
    t.on_event(ev(MarketEventType::Delete, Side::Buy, 100'000, 300, 40));         // ahead
    EXPECT_EQ(t.ahead(), 700);
    t.on_event(ev(MarketEventType::Delete, Side::Buy, 100'000, 300, 51));         // joined after us
    t.on_event(ev(MarketEventType::Delete, Side::Buy, 99'900, 300, 41));          // another price
    t.on_event(ev(MarketEventType::Execute, Side::Sell, 100'000, 300, 42));       // other side
    EXPECT_EQ(t.ahead(), 700);
    t.on_event(ev(MarketEventType::Execute, Side::Buy, 100'000, 200, 43));
    t.on_event(ev(MarketEventType::PartialCancel, Side::Buy, 100'000, 100, 44));
    EXPECT_EQ(t.ahead(), 400);
    t.on_event(ev(MarketEventType::Execute, Side::Buy, 100'000, 100, 60));        // from behind us: nobody is ahead
    EXPECT_EQ(t.ahead(), 0);
    EXPECT_TRUE(t.tracks(OrderId{7}, Price{100'000}));
    EXPECT_FALSE(t.tracks(OrderId{7}, Price{99'900}));
    EXPECT_FALSE(t.tracks(OrderId{8}, Price{100'000}));
}

TEST(QueueValue, FollowsTheTwoQueueRace) {
    // Front of a 1000-share queue against 1000: fills for sure, clears half the time.
    EXPECT_DOUBLE_EQ(resting_value({0, 1000, 1000}, 50, 20, 100), 70 - 0.5 * 150);
    // At the back a fill means the level cleared, so only fees less the adverse move remain.
    EXPECT_NEAR(resting_value({1000, 1000, 1000}, 50, 20, 100), 0.5 * (20 - 100), 1e-9);
    double last = 1e300;  // the further back, the less it is worth
    for (std::int64_t a = 0; a <= 1000; a += 100) {
        const double v = resting_value({a, 1000, 1000}, 50, 20, 100);
        EXPECT_LT(v, last);
        last = v;
    }
    EXPECT_GT(resting_value({0, 5000, 1000}, 50, 20, 100), resting_value({0, 500, 1000}, 50, 20, 100));  // depth behind protects
    EXPECT_EQ(resting_value({-5, -5, 0}, 50, 20, 100), 20 - 100);  // degenerate input stays finite
}

TEST(Quoter, SaleFeeSitsOnTheSideThatOwesIt) {
    QuotePolicy p;
    p.fee_mode = FeeMode::Opening;
    Quoter q(p);
    q.set_fees({20.0, 20.60e-6, 1.95});
    const double fee = 500'000 * 20.60e-6 + 1.95;  // $50 share: 12.25 price units, 0.12 cents
    EXPECT_NEAR(fee, 12.25, 1e-9);
    EXPECT_DOUBLE_EQ(q.net_fee(Side::Buy, 500'000, Qty{300}), 20 - fee);   // long: buying more adds a sale
    EXPECT_DOUBLE_EQ(q.net_fee(Side::Sell, 500'000, Qty{300}), 20);        // the sale was already owed
    EXPECT_DOUBLE_EQ(q.net_fee(Side::Buy, 500'000, Qty{-300}), 20);
    EXPECT_DOUBLE_EQ(q.net_fee(Side::Sell, 500'000, Qty{-300}), 20 - fee);
    p.fee_mode = FeeMode::AtSale;
    Quoter s(p);
    s.set_fees({20.0, 20.60e-6, 1.95});
    EXPECT_DOUBLE_EQ(s.net_fee(Side::Buy, 500'000, Qty{300}), 20);
    EXPECT_DOUBLE_EQ(s.net_fee(Side::Sell, 500'000, Qty{300}), 20 - fee);
}

TEST(Quoter, RebateKeepsUsAtTheTouchAndFeesPushUsOff) {
    // Fair value 10 units (0.1 tick) under the mid: the bid's distance to it is 40, less than the 50 half-spread.
    const BookTop top{Price{500'000}, Qty{800}, Price{500'100}, Qty{1000}};
    const FairValue fv{500'040.0, -0.11, true};
    const QuoteCoefficients c{0.0, 50.0};
    QuotePolicy p;
    auto bid = [&](FeeMode m, double w) {
        p.fee_mode = m; p.rebate_weight = w;
        Quoter q(p);
        q.set_fees({20.0, 20.60e-6, 1.95});
        return q.decide(fv, top, Qty{-100}, c).bid.price.v;  // short, so a buy owes no sale fee when Opening
    };
    EXPECT_EQ(bid(FeeMode::Off, 1.0), 499'900);
    EXPECT_EQ(bid(FeeMode::Opening, 1.0), 500'000);  // 50 - 20 <= 40
    EXPECT_EQ(bid(FeeMode::Opening, 0.0), 499'900);
}

TEST(MarketMaker, HoldKeepsAValuablePlaceAndTheDefaultGivesItUp) {
    for (bool hold : {false, true}) {
        QuotePolicy q;
        q.queue.hold = hold;
        q.queue.observe = true;
        q.queue.max_behind_ticks = 0;
        Rig r(q);
        ASSERT_EQ(r.gw.sent.size(), 2u);
        EXPECT_EQ(r.mm.queue_ahead(Side::Buy), 1000);
        r.mm.on_market_event(ev(MarketEventType::Submit, Side::Buy, 100'000, 1500, 9));
        r.level(Side::Buy, 100'000, 2500);
        r.mm.on_market_event(ev(MarketEventType::Execute, Side::Buy, 100'000, 1000, 0));  // everyone ahead trades
        r.level(Side::Buy, 100'000, 1500);
        EXPECT_EQ(r.mm.queue_ahead(Side::Buy), 0);
        r.level(Side::Sell, 100'100, 1700);  // slightly offered: fair value dips, and the plain rule steps back
        r.mm.on_book_changed(Timestamp{3});
        EXPECT_EQ(r.gw.replaces, hold ? 0 : 1);
        EXPECT_EQ(r.mm.queue_holds(), hold ? 1 : 0);
        // Our level runs dry: the place is worthless now and must be left in both cases.
        r.level(Side::Buy, 100'000, 0);
        r.level(Side::Buy, 99'900, 1000);
        r.mm.on_book_changed(Timestamp{4});
        EXPECT_EQ(r.gw.replaces, 1);
    }
}

TEST(MarketMaker, GatePullsALosingQuoteButNeverTheReducingSide) {
    QuotePolicy q;
    q.queue.gate = true;
    q.queue.max_loss_ticks = 0.0;
    q.queue.adverse_ticks = 1.0;
    Rig r(q);
    EXPECT_TRUE(r.gw.sent.empty());  // the back of a queue has negative value under this model
    q.queue.max_loss_ticks = 1.0;
    Rig loose(q);
    ASSERT_EQ(loose.gw.sent.size(), 2u);
    const NewOrder b = loose.gw.sent[0];
    ASSERT_EQ(b.side, Side::Buy);
    loose.mm.on(ExecutionReport{Timestamp{3}, b.id, ExecType::Fill, b.side, b.price, b.qty, Qty{0}, false});
    q.queue.max_loss_ticks = 0.0;
    loose.mm.set_quote_policy(q, Timestamp{3});
    loose.mm.on_book_changed(Timestamp{4});
    EXPECT_EQ(loose.gw.sent.size(), 2u);  // no new bid
    EXPECT_EQ(loose.gw.cancels, 0);       // the offer reduces the long position and stays
    EXPECT_TRUE(loose.mm.ask().working() || loose.mm.ask().in_flight());
}
