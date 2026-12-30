// Live symbol selection, the index hedge, the closing auction, and the two safety rules: nothing in flight outlives
// a "stop quoting", and a killed engine sends nothing on a schedule.
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

#include <random>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "application/portfolio_coordinator.hpp"
#include "adapters/inbound/itch/recording.hpp"
#include "apps/simulation/replay.hpp"
#include "domain/quoting/restrictions.hpp"

using namespace qa;

namespace {
constexpr std::int64_t kBid = 100'000, kAsk = 100'100;
Timestamp us(std::int64_t v) { return Timestamp{v * kNsPerUs}; }
constexpr std::int64_t hms(int h, int m, int s) { return (h * 3600LL + m * 60 + s) * kNsPerSec; }

struct Rig {
    SimVenue venue;
    SimClock clock;
    MemoryJournal journal{1024};
    MarketMaker<SimVenue, SimClock, MemoryJournal> mm;
    explicit Rig(MarketMakerConfig c = config(), SimVenueConfig v = {}) : venue(v), mm(c, venue, clock, journal) {
        level(Side::Buy, kBid, 1000);
        level(Side::Sell, kAsk, 1000);
    }
    static MarketMakerConfig config() { MarketMakerConfig c; c.book_includes_own_orders = false; c.strict_pull = true; c.risk.max_msgs_per_second = 100'000; c.risk.max_order_qty = Qty{2000}; return c; }
    void level(Side s, std::int64_t px, std::int64_t q) { venue.on_level(s, Price{px}, Qty{q}); mm.on_level(s, Price{px}, Qty{q}); }
    void run(Timestamp t) { venue.advance_to(t); venue.deliver(t, [this](const ExecutionReport& r) { mm.on(r); }); }
    void trade(Side resting, std::int64_t px, std::int64_t q, Timestamp t) { run(t); venue.on_event({t, MarketEventType::Execute, resting, Price{px}, Qty{q}, 999}); run(us(t.ns / 1000 + 100)); }
    // A position of `n` lots of 200, bought through the market maker's own bid.
    std::int64_t buy(Timestamp t) {
        mm.on_book_changed(t);
        run(us(t.ns / 1000 + 100));
        trade(Side::Buy, kBid - 100, 200, us(t.ns / 1000 + 200));  // trades through our bid
        return mm.position().shares().v;
    }
};
std::size_t count(const Rig& r, JournalKind k) {
    std::size_t n = 0;
    for (const auto& e : r.journal.events()) n += e.kind == k;
    return n;
}
}  // namespace

TEST(StrictPull, CancelFollowsAnOrderInFlight) {
    Rig r;
    r.mm.on_book_changed(us(1'000));  // both quotes are on their way
    r.mm.enable(false, us(1'010));
    EXPECT_EQ(count(r, JournalKind::CancelSent), 2u);
    r.run(us(1'060));  // latency 50 us: the orders arrived at 1050, the cancels at 1060
    EXPECT_EQ(r.venue.resting(), 0u);
    r.run(us(2'000));
    r.mm.on_book_changed(us(2'000));
    EXPECT_EQ(count(r, JournalKind::CancelSent), 2u);  // one cancel per order is enough
    EXPECT_TRUE(r.mm.bid().free() && r.mm.ask().free());
    EXPECT_FALSE(r.mm.killed());
}

TEST(StrictPull, WithoutItTheOrderStaysAtTheVenue) {  // the behaviour the flag exists to remove
    auto c = Rig::config();
    c.strict_pull = false;
    Rig r(c);
    r.mm.on_book_changed(us(1'000));
    r.mm.enable(false, us(1'010));
    r.run(us(5'000));
    r.level(Side::Buy, kBid, 900);
    r.mm.on_book_changed(us(5'000));
    r.run(us(9'000));
    EXPECT_EQ(r.venue.resting(), 2u);
}

TEST(LimitLowered, PullsWhatCouldPassItAtOnce) {
    for (const bool strict : {false, true}) for (const bool in_flight : {false, true}) {
        auto c = Rig::config();
        c.strict_pull = strict;
        c.count_in_flight = true;
        c.quote.quote_qty = Qty{400};
        Rig r(c);
        r.mm.on_book_changed(us(1'000));
        if (!in_flight) { r.run(us(1'200)); ASSERT_EQ(r.venue.resting(), 2u); }
        const Timestamp t = us(in_flight ? 1'010 : 1'200);
        auto lim = r.mm.config().risk;
        lim.max_position = Qty{500};  // 400 still fits: nothing happens
        r.mm.set_risk_limits(lim, t);
        EXPECT_EQ(count(r, JournalKind::CancelSent), 0u);
        lim.max_position = Qty{200};  // the quoting limit stays at 2,000
        r.mm.set_risk_limits(lim, t);
        EXPECT_EQ(count(r, JournalKind::CancelSent), 2u);  // no book update was needed
        r.run(us(2'000));
        EXPECT_EQ(r.venue.resting(), 0u);
        r.mm.on_book_changed(us(2'000));
        r.run(us(3'000));
        EXPECT_EQ(r.mm.bid().leaves.v, 200);  // quoting goes on, in the size that fits
        EXPECT_EQ(r.mm.ask().leaves.v, 200);
        EXPECT_FALSE(r.mm.killed());
    }
}

TEST(LimitLowered, ATooLargePositionIsWorkedDown) {
    Rig r;
    std::int64_t t = 1'000, pos = 0;
    for (; pos < 800; t += 1'000) pos = r.buy(us(t));
    auto lim = r.mm.config().risk;
    lim.max_position = Qty{200};
    r.mm.set_risk_limits(lim, us(t));
    for (int i = 0; i < 20; ++i, t += 1'000) {
        r.run(us(t));
        r.mm.on_book_changed(us(t));
        r.trade(Side::Sell, kAsk + 200, 200, us(t + 200));
        EXPECT_LE(r.mm.position().shares().v, pos);
        pos = r.mm.position().shares().v;
    }
    EXPECT_LE(pos, 200);
    EXPECT_GE(pos, -200);
    EXPECT_FALSE(r.mm.killed());
}

// The two gaps the TLA+ model found (docs/FORMAL.md), with the check that closes them and without it.
TEST(CountInFlight, AFillThatCrossesAReplaceCannotPassTheLimit) {
    for (const bool on : {false, true}) {
        auto c = Rig::config();
        c.count_in_flight = on;
        c.quote.max_position = c.risk.max_position = c.quote.quote_qty = Qty{200};
        Rig r(c);
        r.level(Side::Sell, kAsk, 0);
        r.level(Side::Sell, kAsk + 200, 1000);
        r.mm.on_book_changed(us(1'000));
        r.run(us(1'200));
        r.mm.on_book_changed(us(1'200));  // 200 bid at kBid
        ASSERT_TRUE(r.mm.bid().working());
        r.level(Side::Buy, kBid + 100, 1000);
        r.mm.on_book_changed(us(1'300));  // should move up
        EXPECT_EQ(r.mm.bid().state, on ? OrderState::PendingCancel : OrderState::PendingReplace);
        r.venue.on_event({us(1'310), MarketEventType::Execute, Side::Buy, Price{kBid - 100}, Qty{100}, 999});  // half of it fills on the way
        r.run(us(1'400));
        r.trade(Side::Buy, kBid, 200, us(1'600));
        EXPECT_EQ(r.mm.position().shares().v, on ? 100 : 300);
        EXPECT_EQ(r.mm.held_back() > 0, on);
        EXPECT_FALSE(r.mm.killed());
    }
}

TEST(CountInFlight, QuotesWaitForAFlattenThatHasNotReported) {
    for (const bool on : {false, true}) {
        auto c = Rig::config();
        c.count_in_flight = on;
        Rig r(c);
        ASSERT_GT(r.buy(us(1'000)), 0);
        r.run(us(2'000));
        r.mm.enable(false, us(2'000));
        r.run(us(2'200));
        ASSERT_TRUE(r.mm.flatten(us(2'200)));  // a sell that takes every price near the touch
        r.mm.enable(true, us(2'201));
        r.mm.on_book_changed(us(2'202));       // the operator changes their mind while it is on its way
        EXPECT_EQ(r.mm.bid().in_flight(), !on);
        r.run(us(2'600));
        r.mm.on_book_changed(us(2'600));
        r.run(us(3'000));
        EXPECT_TRUE(r.mm.bid().working());     // and quotes come back once it is done
        EXPECT_FALSE(r.mm.killed());
    }
}

TEST(CountInFlight, AnAskWaitsForABidOnItsWayToTheSamePrice) {
    for (const bool on : {false, true}) {
        auto c = Rig::config();
        c.count_in_flight = on;
        Rig r(c);
        r.level(Side::Sell, kAsk, 0);
        r.level(Side::Sell, kAsk + 200, 1000);
        r.mm.on_book_changed(us(1'000));
        r.run(us(1'200));
        r.level(Side::Buy, kBid + 100, 1000);
        r.mm.on_book_changed(us(1'300));  // the bid leaves for kBid + 100
        ASSERT_EQ(r.mm.bid().state, OrderState::PendingReplace);
        r.level(Side::Buy, kBid + 100, 0);
        r.level(Side::Sell, kBid + 100, 1000);
        r.mm.on_book_changed(us(1'320));  // and the ask wants the same price
        EXPECT_EQ(r.mm.ask().state, on ? OrderState::PendingCancel : OrderState::PendingReplace);
        // Nothing is stuck afterwards: both sides quote again, apart from each other.
        for (int i = 0; i < 4; ++i) { r.run(us(1'500 + 200 * i)); r.mm.on_book_changed(us(1'500 + 200 * i)); }
        r.run(us(3'000));
        if (on) { ASSERT_TRUE(r.mm.bid().working() && r.mm.ask().working()); EXPECT_LT(r.mm.bid().price, r.mm.ask().price); }
        EXPECT_FALSE(r.mm.killed());
    }
}

TEST(StrictPull, QuotingAllowedAgainBeforeTheCancelLands) {
    Rig r;
    r.mm.on_book_changed(us(1'000));
    r.run(us(1'100));
    r.level(Side::Buy, kBid, 0);  // the touch drops: the bid is re-priced
    r.level(Side::Buy, kBid - 100, 1000);
    r.mm.on_book_changed(us(1'200));
    ASSERT_EQ(r.mm.bid().state, OrderState::PendingReplace);
    r.mm.on_feed_state(false, us(1'210));
    r.mm.on_feed_state(true, us(1'220));
    r.run(us(1'275));  // "replaced" is in, "cancelled" is not
    r.mm.on_book_changed(us(1'276));
    r.run(us(1'400));
    r.mm.on_book_changed(us(1'400));
    r.run(us(1'600));
    EXPECT_FALSE(r.mm.killed());
    EXPECT_EQ(r.venue.resting(), 2u);  // and it quotes again
}

TEST(StrictPull, RandomStopsNeverLeaveAnythingResting) {
    std::mt19937_64 rng(7);
    for (int how = 0; how < 4; ++how) {
        Rig r;
        std::int64_t t = 1'000;
        for (int i = 0; i < 2'000; ++i) {
            for (int k = 0; k < 6; ++k) {  // a moving market with orders in every state
                t += static_cast<std::int64_t>(rng() % 60);
                r.run(us(t));
                r.level(Side::Buy, kBid, rng() % 3 ? 100 * static_cast<std::int64_t>(1 + rng() % 9) : 0);
                r.level(Side::Buy, kBid - 100, 500);
                r.level(Side::Sell, kAsk, rng() % 3 ? 100 * static_cast<std::int64_t>(1 + rng() % 9) : 0);
                r.level(Side::Sell, kAsk + 100, 500);
                r.mm.on_book_changed(us(t));
            }
            switch (how) {
                case 0: r.mm.enable(false, us(t)); break;
                case 1: r.mm.on_feed_state(false, us(t)); break;
                case 2: r.mm.trip_kill_switch(us(t)); break;
                default: r.mm.set_overlay(2, 0.0, us(t));
            }
            r.run(us(t + 50));  // one order latency later
            ASSERT_EQ(r.venue.resting(), 0u) << "stop " << how << " round " << i;
            t += 300;
            r.mm.on_book_changed(us(t));
            r.run(us(t));
            ASSERT_EQ(r.venue.resting(), 0u);
            if (how != 2) { ASSERT_FALSE(r.mm.killed()) << "stop " << how << " round " << i; }
            r.mm.enable(true, us(t));
            r.mm.on_feed_state(true, us(t));
            r.mm.set_overlay(0, 0.0, us(t));
            if (how == 2) r.mm.rearm_kill_switch(us(t));
        }
        EXPECT_GT(r.mm.orders_sent(), 2'000);
    }
}

namespace {
// Buys 200 at 15:58, then the kill switch trips. Returns the position after stepping the clock through `until`.
std::int64_t killed_session(bool flatten_when_killed, std::int64_t rearm_at, std::int64_t until) {
    BacktestConfig cfg;
    cfg.session.flatten_when_killed = flatten_when_killed;
    ReplaySession s(cfg);
    s.on_level(Side::Buy, Price{kBid}, Qty{1000});
    s.on_level(Side::Buy, Price{kBid - 100}, Qty{1000});
    s.on_level(Side::Sell, Price{kAsk}, Qty{1000});
    std::int64_t t = hms(15, 58, 0);
    s.on_message_end(Timestamp{t});
    s.on_message_end(Timestamp{t + kNsPerSec});
    s.on_event({Timestamp{t + 2 * kNsPerSec}, MarketEventType::Execute, Side::Buy, Price{kBid - 100}, Qty{200}, 5});
    s.on_message_end(Timestamp{t + 3 * kNsPerSec});
    EXPECT_EQ(s.market_maker().position().shares().v, 200);
    s.market_maker().trip_kill_switch(Timestamp{t + 3 * kNsPerSec});
    for (t += 4 * kNsPerSec; t <= until; t += kNsPerSec) {
        if (t == rearm_at) s.market_maker().rearm_kill_switch(Timestamp{t});
        s.on_message_end(Timestamp{t});
        s.pump(Timestamp{t + kNsPerMs});
    }
    return s.market_maker().position().shares().v;
}
}  // namespace

TEST(ScheduledFlatten, PolicyWhileKilled) {
    EXPECT_EQ(killed_session(true, 0, hms(15, 59, 50)), 0);     // the backtest's behaviour
    EXPECT_EQ(killed_session(false, 0, hms(16, 5, 0)), 200);    // a killed engine sends nothing by itself
    EXPECT_EQ(killed_session(false, hms(15, 59, 45), hms(15, 59, 50)), 0);  // re-armed in time: the schedule catches up
    EXPECT_EQ(killed_session(false, hms(16, 1, 0), hms(16, 5, 0)), 200);    // re-armed after the close: it does not
}

// A kill while the scheduled flatten waits for its cancels takes it back; an engine that may flatten while killed goes on.
TEST(ScheduledFlatten, AKillWhileItWaitsDoesNotStopIt) {
    for (const bool when_killed : {true, false}) {
        BacktestConfig b;
        b.mm = Rig::config();
        b.session.start_quoting_ns = us(500).ns;
        b.session.stop_quoting_ns = b.session.flatten_ns = us(5'000).ns;
        b.session.flatten_when_killed = when_killed;
        ReplaySession s(b);
        const auto message = [&](long t) { s.pump(us(t)); s.on_message_end(us(t)); };
        s.on_level(Side::Buy, Price{kBid}, Qty{1000});
        s.on_level(Side::Sell, Price{kAsk}, Qty{1000});
        message(1'000); message(1'150);
        s.on_event({us(1'200), MarketEventType::Execute, Side::Buy, Price{kBid - 100}, Qty{200}, 999});
        message(1'300); message(4'990);
        ASSERT_EQ(s.market_maker().position().shares().v, 200);
        message(5'000);
        ASSERT_TRUE(s.market_maker().flattening());
        s.market_maker().trip_kill_switch(us(5'010));
        for (long t = 5'100; t < 9'000; t += 100) message(t);
        EXPECT_EQ(s.market_maker().position().shares().v, when_killed ? 0 : 200);
    }
}

TEST(ScheduledFlatten, OperatorFlattenWorksWhileKilled) {
    Rig r;
    ASSERT_EQ(r.buy(us(1'000)), 200);
    r.mm.trip_kill_switch(us(2'000));
    EXPECT_FALSE(r.mm.flatten(us(2'100)));  // first the ask has to come back
    r.run(us(2'500));
    r.run(us(3'000));
    EXPECT_EQ(r.mm.position().shares().v, 0);
}

TEST(Flatten, WaitsForOurQuotesAndNeverSellsTwice) {
    for (const bool strict : {false, true}) for (const int filled : {0, 100, 200}) for (const bool in_flight : {false, true}) {
        auto c = Rig::config();
        c.strict_pull = strict;
        Rig r(c);
        ASSERT_EQ(r.buy(us(1'000)), 200);
        r.run(us(2'000));
        ASSERT_TRUE(r.mm.ask().working());
        if (in_flight) { r.level(Side::Sell, kAsk, 0); r.level(Side::Sell, kAsk + 200, 1000); r.mm.on_book_changed(us(2'095)); }
        const auto orders = count(r, JournalKind::OrderSent);
        r.mm.enable(false, us(2'100));
        EXPECT_FALSE(r.mm.flatten(us(2'100)));
        EXPECT_TRUE(r.mm.flattening());
        r.mm.on_book_changed(us(2'101));
        EXPECT_EQ(count(r, JournalKind::OrderSent), orders);
        r.venue.advance_to(us(2'110));  // the ask trades while its cancel is on the way
        if (filled > 0) r.venue.on_event({us(2'110), MarketEventType::Execute, Side::Sell, Price{kAsk + 900}, Qty{filled}, 999});
        r.run(us(2'500));
        r.run(us(3'000));
        EXPECT_EQ(r.mm.position().shares().v, 0) << strict << filled << in_flight;
        EXPECT_EQ(r.venue.resting(), 0u);
        EXPECT_FALSE(r.mm.flattening());
        EXPECT_EQ(count(r, JournalKind::OrderSent), orders + (filled < 200));
    }
}

TEST(Flatten, NeedsOnlyTheSideItTradesWithAndWaitsForIt) {
    for (const bool bids : {true, false}) {
        Rig r;
        ASSERT_EQ(r.buy(us(1'000)), 200);
        r.run(us(2'000));
        const Price gone{bids ? kAsk : kBid};
        r.level(bids ? Side::Sell : Side::Buy, gone.v, 0);
        r.mm.enable(false, us(2'100));
        (void)r.mm.flatten(us(2'100));
        r.run(us(2'500));
        r.run(us(3'000));
        EXPECT_EQ(r.mm.position().shares().v, bids ? 0 : 200);
        EXPECT_EQ(r.mm.flattening(), !bids);
        r.level(bids ? Side::Sell : Side::Buy, gone.v, 1000);
        r.mm.on_book_changed(us(4'000));
        r.run(us(4'500));
        EXPECT_EQ(r.mm.position().shares().v, 0);
        EXPECT_FALSE(r.mm.flattening());
    }
}

TEST(Flatten, WhatAThinBookLeavesGoesWhenTheTouchMovesAndNotForever) {
    Rig r;
    ASSERT_EQ(r.buy(us(1'000)), 200);
    r.run(us(2'000));
    r.level(Side::Buy, kBid, 0);
    r.level(Side::Buy, kBid - 100, 1);
    r.mm.enable(false, us(2'100));
    (void)r.mm.flatten(us(2'100));
    const auto orders = count(r, JournalKind::OrderSent);
    for (int i = 1; i <= 20; ++i) {
        r.run(us(2'100 + i * 1'000));
        r.level(Side::Buy, kBid - 100, 1 + i % 2);
        r.mm.on_book_changed(us(2'200 + i * 1'000));
    }
    EXPECT_GT(r.mm.position().shares().v, 0);
    EXPECT_FALSE(r.mm.flattening());
    EXPECT_EQ(count(r, JournalKind::OrderSent), orders + decltype(Rig::mm)::kFlattenTries);
}

TEST(Flatten, AHedgeInFlightIsPartOfWhatGoes) {
    auto c = Rig::config();
    c.count_in_flight = true;
    c.hedge_max_position = Qty{2'000};
    Rig r(c);
    ASSERT_EQ(r.buy(us(1'000)), 200);
    r.mm.enable(false, us(1'500));  // a hedge must not meet our own quotes
    r.run(us(2'000));
    r.mm.enable(true, us(2'000));
    ASSERT_TRUE(r.mm.hedge(500, us(2'000)));
    r.mm.enable(false, us(2'010));
    (void)r.mm.flatten(us(2'010));
    r.run(us(2'500));
    r.run(us(3'000));
    EXPECT_EQ(r.mm.position().shares().v, 0);
    EXPECT_EQ(r.mm.hedge_shares(), 0);
}

TEST(Flatten, IsTakenBackByEnableAndByKill) {
    for (const bool kill : {false, true}) {
        Rig r;
        ASSERT_EQ(r.buy(us(1'000)), 200);
        r.mm.enable(false, us(2'000));
        EXPECT_FALSE(r.mm.flatten(us(2'000)));
        if (kill) r.mm.trip_kill_switch(us(2'010)); else r.mm.enable(true, us(2'010));
        r.run(us(2'500));
        r.run(us(3'000));
        EXPECT_EQ(r.mm.position().shares().v, 200);
        EXPECT_FALSE(r.mm.flattening());
    }
}

TEST(Flatten, TheLossLimitDoesNotTakeItBack) {
    auto c = Rig::config();
    c.max_loss_usd = 0.0001;
    c.fees.maker_fee_e4 = 100;
    Rig r(c);
    r.mm.on_book_changed(us(1'000));
    r.run(us(1'100));
    r.mm.enable(false, us(1'200));
    EXPECT_FALSE(r.mm.flatten(us(1'200)));  // both quotes rest, no position yet
    r.venue.on_event({us(1'210), MarketEventType::Execute, Side::Buy, Price{kBid - 100}, Qty{100}, 999});
    r.run(us(1'600));
    r.run(us(2'000));
    EXPECT_TRUE(r.mm.killed());
    EXPECT_EQ(r.mm.position().shares().v, 0);
}

TEST(KillSwitch, CountsEveryKillAlsoWhileKilled) {
    Rig r;
    EXPECT_EQ(r.mm.kills(), 0u);
    r.mm.trip_kill_switch(us(1'000));
    r.mm.trip_kill_switch(us(1'001));
    r.mm.rearm_kill_switch(us(1'002));
    EXPECT_EQ(r.mm.kills(), 2u);
}

TEST(NameSelector, HysteresisCoolOffAndMarkouts) {
    SelectionPolicy p;
    p.enabled = true; p.half_life_s = 0.001; p.min_fills = 3; p.cooloff_ns = 100 * kNsPerSec; p.warmup_ns = 10 * kNsPerSec;
    NameSelector s(p);
    auto at = [&](std::int64_t sec, double spread, double depth = 1000, double mid = 100'050) { return s.observe(Timestamp{sec * kNsPerSec}, spread, depth, mid, 100); };
    EXPECT_FALSE(at(1, 1.0));    // still watching
    EXPECT_TRUE(at(12, 1.0));
    EXPECT_TRUE(at(13, 1.5));    // between the limits: no change
    EXPECT_FALSE(at(14, 2.0));
    EXPECT_FALSE(at(50, 1.0));   // cooling off
    EXPECT_FALSE(at(115, 1.5));  // cooled off, but not good enough to come back
    EXPECT_TRUE(at(116, 1.0));
    EXPECT_FALSE(at(117, 1.0, 200));  // thin queue
    EXPECT_TRUE(at(300, 1.0));
    for (int i = 0; i < 3; ++i) s.on_fill(Timestamp{301 * kNsPerSec}, Side::Buy, Price{100'100}, Qty{100}, 20);
    EXPECT_TRUE(at(305, 1.0));   // 4 s after the fills: not scored yet
    EXPECT_EQ(s.scored(), 0);
    EXPECT_FALSE(at(306, 1.0));  // bought 100100, now 100050, +20 rebate: -0.3 ticks a share
}

TEST(NameSelector, PriceLimit) {
    SelectionPolicy p;
    p.enabled = true; p.cooloff_ns = 10 * kNsPerSec; p.warmup_ns = kNsPerSec; p.max_price = 500'000;  // $50
    NameSelector s(p);
    auto at = [&](std::int64_t sec, double mid) { return s.observe(Timestamp{sec * kNsPerSec}, 1.0, 1000, mid, 100); };
    EXPECT_FALSE(at(1, 400'000));
    EXPECT_TRUE(at(3, 400'000));
    EXPECT_TRUE(at(4, 499'000));   // under the limit: stays
    EXPECT_FALSE(at(5, 500'100));
    EXPECT_FALSE(at(30, 499'000)); // cooled off, but not 5% below
    EXPECT_TRUE(at(31, 470'000));
}

TEST(MoneySizing, LimitFollowsThePrice) {
    auto c = Rig::config();
    c.max_position_usd = 5'000;  // the rig trades around $10: 500 shares
    Rig r(c);
    r.mm.on_book_changed(us(1'000));
    EXPECT_TRUE(r.mm.bid().free());  // not sized yet
    r.mm.on_timer(us(2'000));
    EXPECT_EQ(r.mm.position_limit().v, 400);  // $10.005: 499 shares, whole lots only
    for (int i = 0; i < 20; ++i) {  // sell through every price our bid could stand at, again and again
        r.mm.on_book_changed(us(10'000 + i * 10'000));
        r.run(us(10'100 + i * 10'000));
        r.trade(Side::Buy, kBid - 1'000, 200, us(10'200 + i * 10'000));
    }
    EXPECT_EQ(r.mm.position().shares().v, 400);
}

TEST(MoneySizing, LessThanOneLotNeverOpens) {
    auto c = Rig::config();
    c.max_position_usd = 900;
    Rig r(c);
    r.mm.on_book_changed(us(1'000));
    r.mm.on_timer(us(2'000));
    r.mm.on_book_changed(us(3'000));
    EXPECT_TRUE(r.mm.bid().free() && r.mm.ask().free());
}

TEST(StopLoss, StopsAddingButStillReduces) {
    auto c = Rig::config();
    c.stop_loss_usd = 5;
    Rig r(c);
    ASSERT_EQ(r.buy(us(1'000)), 200);
    EXPECT_FALSE(r.mm.stopped_for_the_day());
    r.level(Side::Buy, kBid, 0);
    r.level(Side::Sell, kAsk, 0);
    r.level(Side::Buy, kBid - 1'000, 1000);  // ten cents lower: about $20 lost
    r.level(Side::Sell, kAsk - 1'000, 1000);
    r.mm.on_book_changed(us(5'000));
    r.mm.on_timer(us(6'000));
    EXPECT_TRUE(r.mm.stopped_for_the_day());
    EXPECT_FALSE(r.mm.killed());
    for (int i = 7; i < 12; ++i) { r.mm.on_book_changed(us(i * 1'000)); r.mm.on_timer(us(i * 1'000 + 500)); r.run(us(i * 1'000 + 900)); }
    EXPECT_FALSE(r.mm.bid().working());
    ASSERT_TRUE(r.mm.ask().working());
    EXPECT_EQ(r.mm.ask().leaves.v, 200);
}

TEST(NameSelector, UnselectedNameOnlyUnwinds) {
    auto c = Rig::config();
    c.selection.enabled = true;
    c.selection.warmup_ns = kNsPerSec;
    Rig r(c);
    r.mm.on_book_changed(us(1'000));
    EXPECT_TRUE(r.mm.bid().free());  // not selected yet: no quote at all
    r.mm.on_timer(us(2'000));
    r.mm.on_timer(us(1'100'000));
    ASSERT_EQ(r.buy(us(1'200'000)), 200);
    r.level(Side::Sell, kAsk, 0);
    r.level(Side::Sell, kAsk + 400, 1000);  // the spread blows out
    for (int i = 2; i < 400; ++i) r.mm.on_timer(us(i * 1'000'000));
    ASSERT_FALSE(r.mm.selector().on());
    r.mm.on_book_changed(us(400'000'000));
    r.run(us(400'001'000));
    r.mm.on_book_changed(us(400'002'000));
    r.run(us(400'003'000));
    EXPECT_FALSE(r.mm.bid().working());
    ASSERT_TRUE(r.mm.ask().working());
    EXPECT_EQ(r.mm.ask().leaves.v, 200);  // exactly the inventory
}

TEST(Hedge, Band) {
    const HedgePolicy p{50'000, 10'000};
    EXPECT_EQ(hedge_trade_usd(p, 50'000), 0);
    EXPECT_EQ(hedge_trade_usd(p, 60'000), -50'000);
    EXPECT_EQ(hedge_trade_usd(p, -60'000), 50'000);
    EXPECT_EQ(hedge_trade_usd(HedgePolicy{}, 1e9), 0);
    EXPECT_EQ(hedge_trade_usd(p, std::nan("")), 0);
}

TEST(Hedge, GoesThroughRiskAndNeverMeetsOurOwnQuote) {
    auto c = Rig::config();
    c.hedge_max_position = Qty{500};
    Rig r(c);
    r.mm.on_book_changed(us(1'000));
    r.run(us(1'100));
    ASSERT_TRUE(r.mm.ask().working());
    EXPECT_FALSE(r.mm.hedge(700, us(1'200)));  // our own ask is in the way: it goes first
    EXPECT_EQ(r.mm.ask().state, OrderState::PendingCancel);
    r.run(us(1'400));
    r.mm.on_book_changed(us(1'400));
    EXPECT_TRUE(r.mm.ask().free());            // and does not come back meanwhile
    EXPECT_TRUE(r.mm.hedge(700, us(1'400)));
    r.run(us(1'600));
    EXPECT_EQ(r.mm.hedge_shares(), 500);       // its own limit
    EXPECT_EQ(r.mm.position().shares().v, 500);
    EXPECT_NEAR(r.mm.position().fees_usd(), 500 * 0.0030, 1e-9);
    EXPECT_FALSE(r.mm.hedge(100, us(1'700)));
    (void)r.mm.hedge(0, us(1'700));
    r.mm.on_book_changed(us(1'800));
    r.run(us(1'900));
    EXPECT_TRUE(r.mm.ask().working());         // the hedge is not inventory: quoting is two-sided again
    r.mm.trip_kill_switch(us(2'000));
    r.run(us(2'200));
    EXPECT_FALSE(r.mm.hedge(-300, us(2'200)));
    r.run(us(2'400));
    EXPECT_EQ(r.mm.hedge_shares(), 500);
}

TEST(Hedge, OffUnlessTheInstrumentHasALimit) {
    Rig r;
    r.mm.on_book_changed(us(1'000));
    EXPECT_FALSE(r.mm.hedge(500, us(1'100)));
    EXPECT_FALSE(r.mm.hedge(500, us(1'300)));
    EXPECT_EQ(count(r, JournalKind::CancelSent), 0u);
}

TEST(Auction, CapFeeAndFallback) {
    auto c = Rig::config();
    SimVenueConfig v;
    v.close_participation = 0.1;
    Rig r(c, v);
    ASSERT_EQ(r.buy(us(1'000)), 200);
    const double fees = r.mm.position().fees_usd();
    EXPECT_TRUE(r.mm.send_on_close(150, us(2'000)));
    EXPECT_EQ(r.mm.closing_shares(), -100);  // whole lots only
    EXPECT_FALSE(r.mm.flatten(us(3'000)));   // sells what was not committed, once the quotes are back
    r.run(us(3'500));
    r.run(us(4'000));
    EXPECT_EQ(r.mm.position().shares().v, 100);
    r.run(us(5'000));
    const double before = r.mm.position().fees_usd();
    r.venue.on_cross({us(6'000), 'O', Price{kBid}, Qty{100'000}});  // not the closing cross
    r.venue.on_cross({us(6'000), 'C', Price{kBid + 50}, Qty{700}});  // 10% of 700 = 70 shares for us
    r.run(us(7'000));
    EXPECT_EQ(r.mm.position().shares().v, 30);
    EXPECT_EQ(r.mm.closing_shares(), 0);
    EXPECT_GT(before, fees);
    const double reg = static_cast<double>(FeeSchedule{}.regulatory_e4(Side::Sell, Price{kBid + 50})) / 1e4;
    EXPECT_NEAR(r.mm.position().fees_usd() - before, 70 * (0.0016 + reg), 1e-9);
}

TEST(Auction, LateOrKilledMeansNoCommitment) {
    Rig r;
    ASSERT_EQ(r.buy(Timestamp{hms(15, 54, 0)}), 200);
    const Timestamp late{hms(15, 55, 0)};
    EXPECT_TRUE(r.mm.send_on_close(1000, late));
    r.run(Timestamp{late.ns + kNsPerSec});
    EXPECT_EQ(r.mm.closing_shares(), 0);  // rejected: the flatten will take all of it
    r.mm.trip_kill_switch(late);
    EXPECT_FALSE(r.mm.send_on_close(1000, late));
    EXPECT_EQ(r.mm.closing_shares(), 0);
}

TEST(ItchCross, DecodesAndRejects) {
    struct Sink {
        std::vector<AuctionCross> seen;
        int other{0};
        void on_event(const MarketEvent&) { ++other; }
        void on_level_delta(Side, Price, Qty) { ++other; }
        void on_message_end(Timestamp) { ++other; }
        void on_cross(const AuctionCross& c) { seen.push_back(c); }
    } sink;
    itch::EventSource<Sink> src(sink);
    std::uint8_t m[40]{};
    m[0] = 'Q'; m[10] = 9; m[17] = 0x01; m[18] = 0x00; m[29] = 0x27; m[30] = 0x10; m[39] = 'C';
    EXPECT_TRUE(src.on_message(m, 40));
    ASSERT_EQ(sink.seen.size(), 1u);
    EXPECT_EQ(sink.seen[0].shares.v, 256);
    EXPECT_EQ(sink.seen[0].price.v, 10'000);
    EXPECT_EQ(sink.seen[0].type, 'C');
    EXPECT_EQ(sink.seen[0].ts.ns, 9);
    EXPECT_FALSE(src.on_message(m, 39));
    m[17] = 0;
    EXPECT_TRUE(src.on_message(m, 40));  // no shares: the cross did not happen
    m[11] = 0xFF;
    EXPECT_TRUE(src.on_message(m, 40));  // absurd size: ignored
    EXPECT_EQ(sink.seen.size(), 1u);
    EXPECT_EQ(sink.other, 0);
}

// ---- rules that restrict a quote --------------------------------------------------------------------
namespace {
QuoteIntent both_sides(std::int64_t qty) { return {{Price{200'000}, Qty{qty}}, {Price{200'100}, Qty{qty}}}; }
const Qty kLot{100};
}  // namespace

TEST(QuoteRestrictions, UnwindingNeverGoesThroughZero) {
    QuoteIntent q = both_sides(500);
    restrict_quote::unwind(q, 250, kLot);
    EXPECT_FALSE(q.bid.active());
    EXPECT_EQ(q.ask.qty.v, 200);  // whole lots of what is held
    q = both_sides(500);
    restrict_quote::unwind(q, -1000, kLot);
    EXPECT_EQ(q.bid.qty.v, 500);
    EXPECT_FALSE(q.ask.active());
    q = both_sides(500);
    restrict_quote::unwind(q, 50, kLot);
    EXPECT_FALSE(q.bid.active() || q.ask.active());
}

TEST(QuoteRestrictions, CautionHalvesAndStepsBackButKeepsALot) {
    QuoteIntent q = both_sides(500);
    restrict_quote::be_cautious(q, Price{100}, kLot);
    EXPECT_EQ(q.bid.price.v, 199'900);
    EXPECT_EQ(q.ask.price.v, 200'200);
    EXPECT_EQ(q.bid.qty.v, 200);
    q = both_sides(100);
    restrict_quote::be_cautious(q, Price{100}, kLot);
    EXPECT_EQ(q.ask.qty.v, 100);
}

TEST(QuoteRestrictions, EachRuleTakesTheRightSide) {
    QuoteIntent q = both_sides(100);
    restrict_quote::withdraw_threatened_side(q, -0.5, 0.4);  // the leader fell: our bid is in danger
    EXPECT_FALSE(q.bid.active());
    EXPECT_TRUE(q.ask.active());
    q = both_sides(100);
    restrict_quote::only_reducing_side(q, 300);
    EXPECT_FALSE(q.bid.active());
    EXPECT_TRUE(q.ask.active());
    q = both_sides(100);
    restrict_quote::step_aside_for_hedge(q, 1);  // the hedge is about to buy: do not sell to ourselves
    EXPECT_TRUE(q.bid.active());
    EXPECT_FALSE(q.ask.active());
    q = both_sides(100);
    restrict_quote::step_aside_for_hedge(q, 0);
    EXPECT_TRUE(q.bid.active() && q.ask.active());
}

TEST(QuoteRestrictions, SizeFollowsTheRealPosition) {
    QuotePolicy p;
    p.quote_qty = Qty{200};
    p.max_position = Qty{1000};
    QuoteIntent q = both_sides(200);
    restrict_quote::size_to_position(q, 850, p.quote_qty, p.max_position, kLot);
    EXPECT_EQ(q.bid.qty.v, 100);
    EXPECT_EQ(q.ask.qty.v, 200);
    restrict_quote::size_to_position(q, 1000, p.quote_qty, p.max_position, kLot);
    EXPECT_FALSE(q.bid.active());
}

// ---- a recorded file --------------------------------------------------------------------------------
TEST(Recording, StopsAtACutOrImpossibleMessage) {
    const auto file = std::filesystem::temp_directory_path() / ("qa_recording_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".bin");
    struct Count {
        int n{0};
        void on_message(const std::uint8_t*, std::size_t) { ++n; }
    };
    const auto messages_in = [&](std::vector<std::uint8_t> bytes) {
        std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        itch::Recording r(file);
        Count c;
        while (!r.done()) { EXPECT_EQ(r.next_ts(), 7); r.feed_next(c); }
        return c.n;
    };
    const std::vector<std::uint8_t> good{0, 11, 'S', 0, 0, 0, 0, 0, 0, 0, 0, 0, 7};
    const auto then = [&](std::vector<std::uint8_t> tail) { auto v = good; v.insert(v.end(), tail.begin(), tail.end()); return v; };
    EXPECT_EQ(messages_in({}), 0);
    EXPECT_EQ(messages_in(good), 1);
    EXPECT_EQ(messages_in(then(good)), 2);
    EXPECT_EQ(messages_in(then({0})), 1);               // half a length
    EXPECT_EQ(messages_in(then({0, 40, 'A', 0})), 1);   // cut in the middle
    EXPECT_EQ(messages_in(then({0, 3, 'A', 0, 0})), 1); // too short to have a time
    std::filesystem::remove(file);
    EXPECT_THROW(itch::Recording{file}, std::runtime_error);
}
