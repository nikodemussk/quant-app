// Treasury and TBA futures: contract arithmetic, the DBN reader (against files made by Databento's own encoder), the
// translation of market-by-order records, and one full synthetic day whose PnL is recomputed without the engine.
#include <gtest/gtest.h>

#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <random>
#include <string>
#include <vector>

#include "adapters/inbound/cme/dbn.hpp"
#include "adapters/inbound/cme/exchange_day.hpp"
#include "adapters/inbound/cme/mbo_events.hpp"
#include "adapters/outbound/sim_venue/sim_venue.hpp"
#include "apps/futures_backtest/dbn_day.hpp"
#include "apps/futures_backtest/futures_config.hpp"
#include "apps/synth/futures_day.hpp"
#include "domain/instruments/contract_spec.hpp"

using namespace qa;

namespace {

const ContractSpec& ZN = *find_contract("ZN");
constexpr std::chrono::year_month_day kDay{std::chrono::year{2026} / 1 / 6};
const std::int64_t kMidnight = cme::new_york_midnight(kDay);
constexpr std::uint32_t kInstrument = 42;

std::string fixture(const std::string& name) { return std::string(QA_FIXTURES) + "/" + name; }
std::vector<std::uint8_t> load(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    EXPECT_TRUE(in) << path;
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Writes down everything it is told and keeps the book the level changes add up to.
struct Recorder {
    std::vector<std::string> log;
    std::map<std::int64_t, std::int64_t> bids, asks;
    std::vector<Timestamp> ends;

    void on_event(const MarketEvent& e) {
        static const char* kNames[] = {"?", "submit", "reduce", "delete", "execute", "hidden", "cross", "halt"};
        log.push_back(std::string(kNames[static_cast<int>(e.type)]) + (e.side == Side::Buy ? " bid " : " ask ") + *ZN.quote_from_price(e.price) + " x" +
                      std::to_string(e.qty.v) + " #" + std::to_string(e.order_id));
    }
    void on_level_delta(Side s, Price p, Qty d) {
        auto& side = s == Side::Buy ? bids : asks;
        if ((side[p.v] += d.v) == 0) side.erase(p.v);
    }
    void on_message_end(Timestamp t) { log.push_back("end"); ends.push_back(t); }
    void on_feed_state(bool healthy, Timestamp) { log.push_back(healthy ? "feed ok" : "feed bad"); }
};

cme::MboRecord rec(char action, char side, std::int64_t ticks, std::uint32_t size, std::uint64_t id, bool last = true, std::int64_t at = 0) {
    cme::MboRecord r;
    r.instrument = kInstrument;
    r.ts_event = static_cast<std::uint64_t>(kMidnight + at);
    r.ts_recv = r.ts_event;
    r.order_id = id;
    r.price = ticks == 0 ? cme::kUndefPrice : ticks * ZN.tick_nanos();
    r.size = size;
    r.flags = last ? cme::kFlagLast : 0;
    r.action = action;
    r.side = side;
    return r;
}

struct Feed {
    Recorder seen;
    cme::MboEventSource<Recorder> source{seen, ZN, kInstrument, kMidnight};
    std::vector<std::string> give(const std::vector<cme::MboRecord>& records) {
        seen.log.clear();
        for (const auto& r : records) source.on_record(r);
        return seen.log;
    }
};
using Log = std::vector<std::string>;

}  // namespace

// ---------------------------------------------------------------- contract arithmetic
TEST(ContractSpec, TickValuesAreTheExchangesInDollars) {
    const std::pair<const char*, double> expected[] = {{"ZT", 7.8125}, {"ZF", 7.8125}, {"ZN", 15.625}, {"TN", 15.625}, {"ZB", 31.25}, {"UB", 31.25}, {"50U", 7.8125}};
    for (const auto& [root, usd] : expected) {
        const ContractSpec* c = find_contract(root);
        ASSERT_NE(c, nullptr) << root;
        EXPECT_EQ(static_cast<double>(c->tick().v), usd * 10'000) << root;
        EXPECT_EQ(c->tick_value_usd(), usd) << root;
    }
}

TEST(ContractSpec, OnePointIsThePointValue) {
    for (const auto& c : kContracts) {
        EXPECT_EQ(c.price_from_nanos(1'000'000'000)->v, c.point_value_usd * 10'000) << c.root;
        EXPECT_EQ(c.tick().v * c.ticks_per_point, c.point_value_usd * 10'000) << c.root;
    }
}

TEST(ContractSpec, QuotesConvertExactlyAndBack) {
    EXPECT_EQ(ZN.price_from_quote("110-165"), Price{1'105'156'250});  // 110.515625 points = $110,515.625
    EXPECT_EQ(ZN.price_from_nanos(110'515'625'000), Price{1'105'156'250});
    EXPECT_EQ(find_contract("ZT")->price_from_quote("103-011"), Price{(103 * 256 + 9) * 78'125});  // 1 and 1/8 of a 32nd
    EXPECT_EQ(find_contract("ZF")->price_from_quote("108-317"), Price{(108 * 128 + 127) * 78'125});
    EXPECT_EQ(find_contract("ZB")->price_from_quote("117-31"), Price{(117 * 32 + 31) * 312'500});
    for (const auto& c : kContracts)
        for (std::int64_t t = 90 * c.ticks_per_point; t < 92 * c.ticks_per_point; ++t) {
            const Price p = *c.price_from_ticks(t);
            EXPECT_EQ(c.price_from_quote(*c.quote_from_price(p)), p) << c.root << ' ' << t;
            EXPECT_EQ(c.price_from_nanos(*c.nanos_from_price(p)), p) << c.root << ' ' << t;
        }
}

TEST(ContractSpec, RefusesWhatIsNotOnTheTickGrid) {
    EXPECT_FALSE(ZN.price_from_quote("110-162"));                    // a quarter of a 32nd: a ZF tick, not a ZN tick
    EXPECT_FALSE(find_contract("ZB")->price_from_quote("117-165"));  // half a 32nd
    for (const char* bad : {"", "110", "110-", "110-1", "110-32", "110-164", "110-1650", "-16", "11a-16", "99999-16", "110-1x"}) EXPECT_FALSE(ZN.price_from_quote(bad)) << bad;
    EXPECT_FALSE(ZN.price_from_nanos(110'515'625'001));
    EXPECT_FALSE(ZN.price_from_nanos(110'507'812'500));              // half a tick
    for (const std::int64_t bad : {std::int64_t{0}, std::int64_t{-110'515'625'000}, cme::kUndefPrice, std::numeric_limits<std::int64_t>::min(), std::int64_t{1'000'000'000'000'000}})
        EXPECT_FALSE(ZN.price_from_nanos(bad)) << bad;
    EXPECT_FALSE(ZN.ticks_of(Price{1'105'156'251}));
}

TEST(ContractSpec, RecognisesOutrightMonthsOnly) {
    EXPECT_EQ(find_contract("ZNH6"), &ZN);
    EXPECT_EQ(find_contract("ZNZ26"), &ZN);
    EXPECT_EQ(find_contract("50UJ6")->root, "50U");
    for (const char* no : {"ZNF6", "ZNH", "ZNH6-ZNM6", "ZNH6 C1100", "ZQH6", "", "Z", "zn"}) EXPECT_EQ(find_contract(no), nullptr) << no;
}

// ---------------------------------------------------------------- the clock
TEST(ExchangeDay, FollowsDaylightSavingAndTheEveningStart) {
    using std::chrono::year;
    const auto utc = [](std::chrono::year_month_day d, int hour) { return std::chrono::sys_days{d}.time_since_epoch().count() * 24 * cme::kNsPerHour + hour * cme::kNsPerHour; };
    EXPECT_EQ(cme::new_york_midnight(year{2026} / 1 / 6), utc(year{2026} / 1 / 6, 5));
    EXPECT_EQ(cme::new_york_midnight(year{2026} / 7 / 6), utc(year{2026} / 7 / 6, 4));
    EXPECT_EQ(cme::new_york_offset_hours(year{2026} / 3 / 7), 5);
    EXPECT_EQ(cme::new_york_offset_hours(year{2026} / 3 / 9), 4);   // changed on Sunday the 8th
    EXPECT_EQ(cme::new_york_offset_hours(year{2026} / 10 / 30), 4);
    EXPECT_EQ(cme::new_york_offset_hours(year{2026} / 11 / 2), 5);  // on Sunday the 1st
    EXPECT_EQ(cme::trade_date(utc(year{2026} / 1 / 5, 22)), (year{2026} / 1 / 5));  // 17:00 in New York
    EXPECT_EQ(cme::trade_date(utc(year{2026} / 1 / 5, 23)), (year{2026} / 1 / 6));  // 18:00
    EXPECT_EQ(cme::trade_date(utc(year{2026} / 1 / 6, 0)), (year{2026} / 1 / 6));   // a daily file starts at midnight UTC
    EXPECT_EQ(cme::trade_date(utc(year{2026} / 7 / 6, 21)), (year{2026} / 7 / 6));
    EXPECT_EQ(cme::trade_date(utc(year{2026} / 7 / 6, 22)), (year{2026} / 7 / 7));
    EXPECT_EQ(cme::parse_date("20260106"), kDay);
    for (const char* bad : {"", "2026-1-6", "20260230", "202601066"}) EXPECT_FALSE(cme::parse_date(bad)) << bad;
}

// ---------------------------------------------------------------- the file format
TEST(Dbn, ReadsEveryVersionTheReferenceEncoderWrites) {
    for (const char* name : {"mbo_v1.dbn", "mbo_v2.dbn", "mbo_v3.dbn", "mbo_v3_ts_out.dbn"}) {
        const auto bytes = load(fixture(name));
        for (const std::size_t piece : {bytes.size(), std::size_t{1}, std::size_t{37}}) {  // any way the bytes arrive
            cme::Stream s;
            std::vector<cme::MboRecord> got;
            for (std::size_t at = 0; at < bytes.size(); at += piece)
                s.push(bytes.data() + at, std::min(piece, bytes.size() - at), [&](const std::uint8_t* r, std::size_t len) {
                    EXPECT_EQ(len, std::string(name) == "mbo_v3_ts_out.dbn" ? 64u : 56u);
                    EXPECT_TRUE(cme::is_mbo(r, len));
                    got.push_back(cme::read_mbo(r));
                    return true;
                });
            ASSERT_EQ(got.size(), 20u) << name;
            EXPECT_EQ(s.cut_short(), 0u);
            EXPECT_FALSE(s.damaged());
            const cme::Metadata& m = s.metadata();
            EXPECT_EQ(m.version, name[5] - '0');
            EXPECT_EQ(m.dataset, "GLBX.MDP3");
            EXPECT_EQ(m.schema, cme::kSchemaMbo);
            EXPECT_EQ(m.start, static_cast<std::uint64_t>(kMidnight - 5 * cme::kNsPerHour));
            ASSERT_EQ(m.mappings.size(), 3u);
            const auto ids = futures::mapped_instruments(m, {"ZNH6", &ZN, {}, {}}, 20260106);
            EXPECT_EQ(ids, (std::set<std::uint32_t>{42}));
            EXPECT_EQ(futures::mapped_instruments(m, {"ZN", &ZN, {}, {}}, 20260106), (std::set<std::uint32_t>{42, 43}));  // never the spread
            EXPECT_TRUE(futures::mapped_instruments(m, {"ZNH6", &ZN, {}, {}}, 20260107).empty());

            const cme::MboRecord& r = got[4];
            EXPECT_EQ(r.instrument, 42u);
            EXPECT_EQ(r.ts_event, static_cast<std::uint64_t>(kMidnight + 9 * cme::kNsPerHour));
            EXPECT_EQ(r.ts_recv, r.ts_event + 1000);
            EXPECT_EQ(r.order_id, 104u);
            EXPECT_EQ(r.price, 109'984'375'000);
            EXPECT_EQ(r.size, 7u);
            EXPECT_EQ(r.flags, cme::kFlagLast);
            EXPECT_EQ(r.action, 'A');
            EXPECT_EQ(r.side, 'B');
            EXPECT_EQ(r.sequence, 7u);
            EXPECT_EQ(got[0].price, cme::kUndefPrice);
        }
    }
}

TEST(Dbn, RefusesWhatItCannotRead) {
    const auto keep = [](const std::uint8_t*, std::size_t) { return true; };
    const auto error = [&](std::vector<std::uint8_t> b) -> std::string {
        cme::Stream s;
        try { s.push(b.data(), b.size(), keep); } catch (const std::runtime_error& e) { return e.what(); }
        return "";
    };
    const auto good = load(fixture("mbo_v3.dbn"));
    EXPECT_NE(error({0x28, 0xB5, 0x2F, 0xFD, 0}).find("zstd -d"), std::string::npos);
    auto b = good; b[0] = 'X';                 EXPECT_NE(error(b), "");
    b = good; b[3] = 4;                        EXPECT_NE(error(b).find("version 4"), std::string::npos);
    b = good; b[3] = 0;                        EXPECT_NE(error(b), "");
    b = good; b[7] = 0xFF;                     EXPECT_NE(error(b), "");      // a metadata block of gigabytes
    b = good; b[8 + 16] = 1;                   EXPECT_NE(error(b).find("mbo"), std::string::npos);  // another schema
    b = good; b[4] = 40; b[5] = 0;             EXPECT_NE(error(b), "");      // the block ends inside itself
    b = good; b[8 + 100] = 0xFF; b[8 + 103] = 0xFF; EXPECT_NE(error(b), ""); // four billion symbols
}

TEST(Dbn, StopsAtACutOrImpossibleRecord) {
    const auto good = load(fixture("mbo_v3.dbn"));
    int n = 0;
    const auto count = [&](const std::uint8_t*, std::size_t) { ++n; return true; };
    cme::Stream cut;
    EXPECT_TRUE(cut.push(good.data(), good.size() - 10, count));
    EXPECT_EQ(n, 19);
    EXPECT_EQ(cut.cut_short(), 46u);

    auto bad = good;
    bad[bad.size() - 3 * 56] = 0;  // a record of no length could never be passed
    cme::Stream damaged;
    n = 0;
    EXPECT_FALSE(damaged.push(bad.data(), bad.size(), count));
    EXPECT_EQ(n, 17);
    EXPECT_TRUE(damaged.damaged());
    EXPECT_FALSE(damaged.push(good.data(), good.size(), count));  // and stays stopped
    EXPECT_EQ(n, 17);
}

// ---------------------------------------------------------------- records to events
TEST(MboEvents, TheWholeScenarioComesOutAsTheExchangeMeantIt) {
    Recorder seen;
    const auto report = futures::replay_dbn<Recorder>(fixture("mbo_v3.dbn"), {"ZNH6", &ZN, {}, {}}, [&](std::uint32_t id, std::chrono::year_month_day d) -> Recorder& {
        EXPECT_EQ(id, 42u);
        EXPECT_EQ(d, kDay);
        return seen;
    });
    const Log expected{
        "feed bad", "feed ok", "end",                                        // snapshot: levels, no events; places 1 to 3
        "submit bid 109-315 x7 #4", "end",
        "execute bid 110-000 x10 #1", "execute bid 110-000 x4 #2", "end",    // the cancel and the modify add nothing
        "execute ask 110-005 x5 #3", "hidden ask 110-005 x1 #0", "end",      // the implied order traded one
        "reduce bid 110-000 x4 #2", "end",
        "delete bid 110-000 x12 #2", "submit bid 110-000 x13 #5", "end",     // larger: a new place in the queue
        "delete bid 110-000 x13 #5", "submit bid 109-315 x13 #6", "end",
        "reduce bid 109-315 x3 #6", "end",
        "end", "end"};
    EXPECT_EQ(seen.log, expected);
    EXPECT_EQ(seen.bids, (std::map<std::int64_t, std::int64_t>{{ZN.price_from_quote("109-315")->v, 17}}));
    EXPECT_EQ(seen.asks, (std::map<std::int64_t, std::int64_t>{{ZN.price_from_quote("110-005")->v, 10}}));
    EXPECT_EQ(seen.ends.front().ns, -5 * cme::kNsPerHour);  // a snapshot order from last month arrives when we receive it
    EXPECT_EQ(seen.ends[1].ns, 9 * cme::kNsPerHour);
    EXPECT_EQ(report.counts.other_instruments, 1u);
    EXPECT_EQ(report.counts.traded, 20u);
    EXPECT_EQ(report.counts.filled, 19u);
    EXPECT_EQ(report.counts.traded_without_side, 2u);
    EXPECT_EQ(report.counts.malformed + report.counts.off_grid + report.counts.unknown_orders + report.counts.clock_steps_back, 0u);
}

TEST(MboEvents, AWrongContractOrDateIsAnErrorNotAResult) {
    Recorder seen;
    const auto replay = [&](futures::Wanted w) { return futures::replay_dbn<Recorder>(fixture("mbo_v3.dbn"), w, [&](auto, auto) -> Recorder& { return seen; }); };
    EXPECT_THROW((void)replay({"ZF", find_contract("ZF"), 42, {}}), std::runtime_error);  // 42 is ZNH6
    EXPECT_THROW((void)replay({"ZN", &ZN, {}, {}}), std::runtime_error);                  // two months in the file
    EXPECT_THROW((void)replay({"ZNU6", &ZN, {}, {}}), std::runtime_error);                // not in it
    EXPECT_THROW((void)replay({"ZNH6", &ZN, {}, cme::parse_date("20260107")}), std::runtime_error);
    EXPECT_EQ(replay({"ZN", &ZN, 43, {}}).counts.records, 20u);
    EXPECT_TRUE(replay({"ZNH6", &ZN, 42, cme::parse_date("20260105")}).reached_end_of_day);  // all of it is after that day
}

TEST(MboEvents, KeepsTheBookThatThePlainRulesGive) {
    Recorder seen;
    std::ifstream truth(fixture("mbo_random.txt"));
    int events = 0;
    struct Check {
        Recorder& seen; std::ifstream& truth; int& events;
        void on_event(const MarketEvent& e) { seen.on_event(e); }
        void on_level_delta(Side s, Price p, Qty d) { seen.on_level_delta(s, p, d); }
        void on_message_end(Timestamp t) {
            std::int64_t at, bid, bid_size, ask, ask_size, bids, asks;
            ASSERT_TRUE(truth >> at >> bid >> bid_size >> ask >> ask_size >> bids >> asks);
            const auto sum = [](const auto& side) { std::int64_t q = 0; for (const auto& [_, s] : side) q += s; return q; };
            EXPECT_EQ(t.ns, at);
            EXPECT_EQ(seen.bids.empty() ? 0 : seen.bids.rbegin()->first / ZN.tick().v, bid);
            EXPECT_EQ(seen.bids.empty() ? 0 : seen.bids.rbegin()->second, bid_size);
            EXPECT_EQ(seen.asks.empty() ? 0 : seen.asks.begin()->first / ZN.tick().v, ask);
            EXPECT_EQ(seen.asks.empty() ? 0 : seen.asks.begin()->second, ask_size);
            EXPECT_EQ(sum(seen.bids), bids);
            EXPECT_EQ(sum(seen.asks), asks);
            ++events;
        }
    } check{seen, truth, events};
    const auto report = futures::replay_dbn<Check>(fixture("mbo_random.dbn"), {"ZNH6", &ZN, {}, {}}, [&](auto, auto) -> Check& { return check; });
    EXPECT_GT(events, 600);
    EXPECT_FALSE(truth >> events);  // nothing left over
    EXPECT_EQ(report.counts.malformed + report.counts.unknown_orders, 0u);
    EXPECT_GT(report.counts.filled, 100u);
}

TEST(MboEvents, AFillAndItsCancelTakeTheSizeOffOnce) {
    Feed f;
    f.give({rec('A', 'B', 7040, 10, 1)});
    // Filled for 4, the rest cancelled in the same record: 4 traded, 6 cancelled.
    EXPECT_EQ(f.give({rec('T', 'A', 7040, 4, 0, false), rec('F', 'B', 7040, 4, 1, false), rec('C', 'B', 7040, 10, 1)}),
              (Log{"execute bid 110-000 x4 #1", "delete bid 110-000 x6 #1", "end"}));
    EXPECT_TRUE(f.seen.bids.empty());
    // The cancel in a later event is still the fill's.
    f.give({rec('A', 'B', 7040, 10, 2)});
    EXPECT_EQ(f.give({rec('F', 'B', 7040, 4, 2), rec('C', 'B', 7040, 4, 2)}), (Log{"execute bid 110-000 x4 #2", "end", "end"}));
    EXPECT_EQ(f.seen.bids.begin()->second, 6);
    // And then a cancel of its own.
    EXPECT_EQ(f.give({rec('C', 'B', 7040, 6, 2)}), (Log{"delete bid 110-000 x6 #2", "end"}));
    EXPECT_EQ(f.source.live_orders(), 0u);
}

TEST(MboEvents, AnIcebergsNextSliceGoesToTheBack) {
    Feed f;
    f.give({rec('A', 'A', 7041, 5, 1), rec('A', 'A', 7041, 8, 2)});
    EXPECT_EQ(f.give({rec('T', 'B', 7041, 5, 0, false), rec('F', 'A', 7041, 5, 1, false), rec('M', 'A', 7041, 5, 1)}),
              (Log{"execute ask 110-005 x5 #1", "submit ask 110-005 x5 #3", "end"}));
    EXPECT_EQ(f.seen.asks.begin()->second, 13);
}

TEST(MboEvents, NobodyActsBeforeTheEventIsComplete) {
    Feed f;
    f.give({rec('A', 'B', 7040, 1, 1), rec('A', 'B', 7039, 1, 2)});
    const Log log = f.give({rec('T', 'A', 7040, 1, 0, false), rec('F', 'B', 7040, 1, 1, false), rec('T', 'A', 7039, 1, 0, false),
                            rec('F', 'B', 7039, 1, 2, false), rec('C', 'B', 7040, 1, 1, false), rec('C', 'B', 7039, 1, 2, false), rec('N', 'N', 0, 0, 0)});
    EXPECT_EQ(log, (Log{"execute bid 110-000 x1 #1", "execute bid 109-315 x1 #2", "end"}));
    f.give({rec('A', 'B', 7040, 1, 3, false)});
    EXPECT_EQ(f.seen.log.back(), "submit bid 110-000 x1 #3");  // still open at the end of the data
    f.source.finish();
    EXPECT_EQ(f.seen.log.back(), "end");
}

TEST(MboEvents, DropsWhatMakesNoSenseAndCountsIt) {
    Feed f;
    f.give({rec('A', 'B', 7040, 10, 1)});
    EXPECT_EQ(f.give({rec('A', 'B', 7040, 5, 1)}), Log{"end"});   // an id already on the book
    EXPECT_EQ(f.give({rec('A', 'N', 7040, 5, 2)}), Log{"end"});   // no side
    EXPECT_EQ(f.give({rec('A', 'B', 0, 5, 2)}), Log{"end"});      // no price
    EXPECT_EQ(f.give({rec('A', 'B', 7040, 0, 2)}), Log{"end"});   // no size
    EXPECT_EQ(f.give({rec('A', 'B', 7040, cme::kUndefSize, 2)}), Log{"end"});
    EXPECT_EQ(f.give({rec('Z', 'B', 7040, 1, 2)}), Log{"end"});   // no such action
    EXPECT_EQ(f.give({rec('M', 'A', 7040, 1, 1)}), Log{"end"});   // an order cannot change side
    auto level = rec('A', 'B', 7040, 900, 9);
    level.flags |= cme::kFlagTopOfBook;
    EXPECT_EQ(f.give({level}), Log{"end"});                       // not an order
    EXPECT_EQ(f.source.counts().malformed, 8u);
    EXPECT_EQ(f.source.counts().off_grid, 0u);

    auto between_ticks = rec('A', 'B', 7040, 1, 3);
    between_ticks.price += ZN.tick_nanos() / 2;
    f.give({between_ticks});
    EXPECT_EQ(f.source.counts().off_grid, 1u);

    EXPECT_EQ(f.give({rec('C', 'B', 7040, 5, 77), rec('F', 'B', 7040, 5, 77)}), (Log{"end", "end"}));  // never seen
    EXPECT_EQ(f.source.counts().unknown_orders, 2u);
    auto no_time = rec('A', 'B', 7040, 1, 4);
    no_time.ts_event = cme::kUndefTime;
    EXPECT_FALSE(f.source.on_record(no_time));
    EXPECT_EQ(f.seen.bids.begin()->second, 10);
}

TEST(MboEvents, TimeNeverRunsBackwards) {
    Feed f;
    f.give({rec('A', 'B', 7040, 1, 1, true, 2'000), rec('A', 'B', 7040, 1, 2, true, 1'000), rec('A', 'B', 7040, 1, 3, true, 3'000)});
    EXPECT_EQ(f.seen.ends, (std::vector<Timestamp>{Timestamp{2'000}, Timestamp{2'000}, Timestamp{3'000}}));
    EXPECT_EQ(f.source.counts().clock_steps_back, 1u);
}

TEST(MboEvents, LostPacketsStopQuotingUntilTheBookIsReset) {
    Feed f;
    f.give({rec('A', 'B', 7040, 1, 1)});
    auto lossy = rec('A', 'B', 7040, 1, 2);
    lossy.flags |= cme::kFlagMaybeBadBook;
    EXPECT_EQ(f.give({lossy}), (Log{"submit bid 110-000 x1 #2", "feed bad", "end"}));
    EXPECT_EQ(f.give({rec('A', 'B', 7040, 1, 3)}), (Log{"submit bid 110-000 x1 #3", "end"}));
    EXPECT_EQ(f.give({rec('R', 'N', 0, 0, 0)}), (Log{"feed bad", "feed ok", "end"}));
    EXPECT_TRUE(f.seen.bids.empty());
}

// ---------------------------------------------------------------- what the simulated venue makes of it
namespace {
struct VenueSink {
    SimVenue venue{[] { SimVenueConfig c; c.tick = ZN.tick(); c.order_latency_ns = c.report_latency_ns = 0; return c; }()};
    std::vector<ExecutionReport> fills;
    void on_feed_state(bool, Timestamp t) { venue.advance_to(t); }  // as ReplaySession does
    void on_event(const MarketEvent& e) { venue.advance_to(e.ts); venue.on_event(e); }
    void on_level_delta(Side s, Price p, Qty d) { venue.on_level_delta(s, p, d); }
    void on_message_end(Timestamp t) { venue.advance_to(t); venue.deliver(t, [&](const ExecutionReport& r) { if (r.type == ExecType::Fill) fills.push_back(r); }); }
};
}  // namespace

TEST(FuturesQueue, FillsMoveOurOrderForwardOnceAndThenFillIt) {
    VenueSink sink;
    cme::MboEventSource<VenueSink> src(sink, ZN, kInstrument, kMidnight);
    src.on_record(rec('A', 'B', 7040, 10, 1, true, 1));
    sink.venue.send(NewOrder{OrderId{1}, {}, Side::Buy, *ZN.price_from_ticks(7040), Qty{1}, false}, Timestamp{2});
    src.on_record(rec('A', 'B', 7040, 10, 2, true, 3));  // behind us
    EXPECT_EQ(sink.venue.true_queue_ahead(OrderId{1}), 10);
    src.on_record(rec('F', 'B', 7040, 4, 1, false, 4));
    src.on_record(rec('C', 'B', 7040, 4, 1, true, 4));
    EXPECT_EQ(sink.venue.true_queue_ahead(OrderId{1}), 6);
    // The order in front grows and so goes behind us: we are first, and the next seller is ours.
    src.on_record(rec('M', 'B', 7040, 20, 1, true, 5));
    EXPECT_EQ(sink.venue.true_queue_ahead(OrderId{1}), 0);
    EXPECT_TRUE(sink.fills.empty());
    src.on_record(rec('F', 'B', 7040, 3, 2, true, 6));
    ASSERT_EQ(sink.fills.size(), 1u);
    EXPECT_EQ(sink.fills[0].price, *ZN.price_from_ticks(7040));
}

TEST(FuturesQueue, ASnapshotNeverTradesWithOurOrder) {
    VenueSink sink;
    cme::MboEventSource<VenueSink> src(sink, ZN, kInstrument, kMidnight);
    src.on_record(rec('A', 'B', 7040, 10, 1, true, 1));
    sink.venue.send(NewOrder{OrderId{1}, {}, Side::Sell, *ZN.price_from_ticks(7041), Qty{1}, false}, Timestamp{2});
    auto reset = rec('R', 'N', 0, 0, 0, false, 3), bid = rec('A', 'B', 7045, 10, 5, true, 3);
    reset.flags |= cme::kFlagSnapshot;
    bid.flags |= cme::kFlagSnapshot;
    src.on_record(reset);
    src.on_record(bid);
    EXPECT_EQ(sink.venue.resting(), 1u);
    EXPECT_TRUE(sink.fills.empty());
}

// ---------------------------------------------------------------- a whole day
namespace {

struct Day { BacktestResult result; BacktestConfig cfg; futures::DayReport report; };

Day run_day(const char* symbol, std::vector<const char*> options, std::uint64_t seed) {
    options.insert(options.begin(), "test");
    futures::Wanted want{symbol, &futures::contract_of(symbol), {}, {}};
    synth::FuturesDayConfig sc;
    sc.symbol = symbol;
    sc.contract = want.contract;
    sc.seed = seed;
    sc.from_ns = 8 * cme::kNsPerHour;
    sc.to_ns = 15 * cme::kNsPerHour + 600 * kNsPerSec;
    sc.rate = 0.5;
    const auto bytes = synth::FuturesDay(sc).make();
    const std::string file = testing::TempDir() + "qa_" + std::to_string(std::random_device{}()) + "_" + symbol + std::to_string(seed) + ".dbn";
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

    backtest::Args args(static_cast<int>(options.size()), const_cast<char**>(options.data()));
    Day d;
    std::optional<ReplaySession> session;
    d.report = futures::replay_dbn<ReplaySession>(file, want, [&](std::uint32_t id, auto) -> ReplaySession& {
        d.cfg = futures::read_futures_config(args, *want.contract, id);
        return session.emplace(d.cfg);
    });
    d.result = session->finish(d.report.last + kNsPerSec);
    std::remove(file.c_str());
    return d;
}

}  // namespace

// The engine keeps cash in 1/10,000 USD of contract value. Here the same day is added up the way a futures account is:
// ticks gained times the tick value from the exchange's contract page, less the fee per contract. No engine arithmetic.
TEST(FuturesDay, ProfitEqualsTicksTimesTickValueLessFeesToTheCent) {
    struct Case { const char* symbol; double tick_usd, fee_usd; };
    long fills = 0, taken = 0;
    for (const Case& c : {Case{"ZTH6", 7.8125, 0.67}, Case{"ZFH6", 7.8125, 0.67}, Case{"ZNH6", 15.625, 0.82}, Case{"TNH6", 15.625, 0.82},
                          Case{"ZBH6", 31.25, 0.89}, Case{"UBH6", 31.25, 0.97}, Case{"50UG6", 7.8125, 0.72}}) {
        const Day d = run_day(c.symbol, {"--qty", "3", "--stop", "14:00"}, 3);
        std::int64_t position = 0, contracts = 0;
        double cash_in_ticks = 0;
        for (const auto& f : d.result.fill_log) {
            const double ticks = f.price.dollars() / c.tick_usd;
            EXPECT_EQ(ticks, std::floor(ticks)) << "a fill off the tick grid";
            const int s = f.side == Side::Buy ? 1 : -1;
            position += s * f.qty.v;
            contracts += f.qty.v;
            cash_in_ticks -= s * static_cast<double>(f.qty.v) * ticks;
            ++fills;
            taken += f.taker ? 1 : 0;
        }
        const double gross = (cash_in_ticks + static_cast<double>(position) * d.result.close_usd / c.tick_usd) * c.tick_usd;
        const double fees = static_cast<double>(contracts) * c.fee_usd;
        EXPECT_EQ(position, d.result.final_position) << c.symbol;
        EXPECT_NEAR(gross, d.result.gross_pnl_usd, 0.005) << c.symbol;
        EXPECT_NEAR(fees, d.result.fees_usd, 0.005) << c.symbol;
        EXPECT_NEAR(gross - fees, d.result.net_pnl_usd, 0.005) << c.symbol;
        EXPECT_NEAR(d.result.net_pnl_no_rebate_usd, d.result.net_pnl_usd, 0.005) << c.symbol;  // there is no rebate to leave out
        EXPECT_EQ(d.report.counts.malformed + d.report.counts.off_grid + d.report.counts.unknown_orders, 0u) << c.symbol;
        EXPECT_EQ(d.result.risk_rejects, 0) << c.symbol;  // no equity-sized limit gets in the way
    }
    EXPECT_GT(fills, 300);
    EXPECT_GT(taken, 0);
}

TEST(FuturesDay, TradesOnlyInsideTheSessionAndEndsFlat) {
    const Day d = run_day("ZNH6", {}, 5);
    ASSERT_GT(d.result.fills, 20);
    for (const auto& f : d.result.fill_log) {
        EXPECT_GE(f.ts.ns, (8 * 3600 + 20 * 60) * kNsPerSec);
        EXPECT_LE(f.ts.ns, (15 * 3600 + 31) * kNsPerSec);
    }
    EXPECT_EQ(d.result.final_position, 0);
    EXPECT_LE(d.result.max_abs_position, 10);
}

TEST(FuturesConfig, KeepsThePolicysShapeInTicks) {
    for (const char* root : {"ZT", "ZN", "ZB", "50U"}) {
        const ContractSpec& c = *find_contract(root);
        backtest::Args none(0, nullptr);
        const BacktestConfig cfg = futures::read_futures_config(none, c, 1);
        // The same volatility in ticks must give the same half-spread and the same skew, in ticks, as on a one-cent stock.
        const QuotePolicy stock;
        const double tick = static_cast<double>(c.tick().v), var_ticks = 0.3;
        const auto a = compute_coefficients(stock, var_ticks * 100 * 100, Price{100});
        QuotePolicy q = cfg.mm.quote;
        q.max_position = Qty{20};  // as many lots as the stock's 2,000 shares
        const auto b = compute_coefficients(q, var_ticks * tick * tick, c.tick());
        EXPECT_NEAR(a.half_spread / 100, b.half_spread / tick, 1e-9) << root;
        EXPECT_NEAR(a.skew_per_lot / 100, b.skew_per_lot / tick, 1e-9) << root;
        EXPECT_EQ(cfg.mm.fees.maker_fee_e4, c.fee_e4);
        EXPECT_EQ(cfg.mm.fees.taker_fee_e4, c.fee_e4);
        EXPECT_EQ(cfg.mm.fees.regulatory_e4(Side::Sell, *c.price_from_ticks(110 * c.ticks_per_point)), 0);
        EXPECT_EQ(cfg.mm.risk.lot.v, 1);
        EXPECT_EQ(cfg.venue.fifo_queue, c.matching == MatchingRule::Fifo);
        EXPECT_GT(cfg.mm.risk.max_order_notional, 10 * c.price_from_ticks(130 * c.ticks_per_point)->v);
    }
}

TEST(FuturesConfig, RefusesWhatOnlyMakesSenseForShares) {
    std::vector<const char*> v{"test", "--auction", "1"};
    backtest::Args a(3, const_cast<char**>(v.data()));
    EXPECT_THROW((void)futures::read_futures_config(a, ZN, 1), std::runtime_error);
    std::vector<const char*> w{"test", "--select", "1"};
    backtest::Args b(3, const_cast<char**>(w.data()));
    EXPECT_THROW((void)futures::read_futures_config(b, ZN, 1), std::runtime_error);
}
