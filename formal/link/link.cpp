// The link between the models in formal/ and the code they describe. The models are not the code, so this program
// makes the code itself show the same tables, the same counterexamples and the same behaviour.
//
//   formal_link states                     the order state machine, as pairs
//   formal_link contracts                  the futures contract table
//   formal_link ledger                     reads "buy px qty fee" lines, prints the books after every fill
//   formal_link prices                     reads "root nanos" lines, prints the engine price and the way back
//   formal_link rings                      both rings against a queue, with the other side acting in between
//   formal_link journal [runs]             deaths at any byte of a write, then recovery, several times over
//   formal_link findings                   replays TLC's counterexamples on the real classes
//   formal_link random [runs] [seed]       random markets and operators against the invariants of OrderFlow.tla
//   ... findings fixed, random N SEED fixed, audit fixed FILE...: with MarketMakerConfig::count_in_flight
//   formal_link audit FILE...              recorded ITCH days: how often the known gaps are really reached
//   formal_link trace FILE [lines]         the start of such a day's journal, for OrderFlowTrace.tla
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/outbound/journal/engine_journal.hpp"
#include "apps/mm_engine/warm_watchdog.hpp"
#include "apps/simulation/replay.hpp"
#include "domain/instruments/contract_spec.hpp"
#include "platform/shm_ring.hpp"
#include "platform/spsc_ring.hpp"

using namespace qa;

namespace {

const char* name(OrderState s) {
    static constexpr const char* n[] = {"Idle", "PendingNew", "Live", "PartiallyFilled", "PendingReplace", "PendingCancel", "Filled", "Cancelled", "Rejected"};
    return n[static_cast<int>(s)];
}

int states() {
    for (int a = 0; a < 9; ++a)
        for (int b = 0; b < 9; ++b)
            if (can_transition(static_cast<OrderState>(a), static_cast<OrderState>(b))) std::printf("%s %s\n", name(static_cast<OrderState>(a)), name(static_cast<OrderState>(b)));
    return 0;
}

int contracts() {
    for (const auto& c : kContracts)
        std::printf("%.*s %lld %d %lld %lld\n", static_cast<int>(c.root.size()), c.root.data(), static_cast<long long>(c.point_value_usd), c.ticks_per_point,
                    static_cast<long long>(c.tick().v), static_cast<long long>(c.tick_nanos()));
    return 0;
}

int prices() {
    std::string root;
    long long nanos = 0;
    while (std::cin >> root >> nanos) {
        const ContractSpec* c = find_contract(root);
        const auto p = c == nullptr ? std::nullopt : c->price_from_nanos(nanos);
        if (!p) { std::printf("none\n"); continue; }
        std::printf("%lld %lld\n", static_cast<long long>(p->v), static_cast<long long>(c->nanos_from_price(*p).value_or(-1)));
    }
    return 0;
}

// Position keeps cash and fees to itself; at mark 0 its two reports are cash and fees in USD. The journal's own books
// (SymbolState) are integers. Both are fed the same fills and must agree.
int ledger() {
    Position p;
    ejournal::SymbolState j;
    long long buy = 0, px = 0, qty = 0, fee = 0;
    std::uint64_t id = 0;
    while (std::cin >> buy >> px >> qty >> fee) {
        p.on_fill(buy ? Side::Buy : Side::Sell, Price{px}, Qty{qty}, fee);
        j.apply({0, px, qty, fee, p.shares().v, ++id, static_cast<std::uint8_t>(JournalKind::Fill), static_cast<std::uint8_t>(buy ? 0 : 1), 0, {}});
        const bool same = j.position == p.shares().v && std::llround(p.gross_pnl_usd(0) * 1e4) == j.cash_e4 && std::llround(p.fees_usd() * 1e4) == j.fees_e4;
        if (!same) { std::printf("Position and the journal disagree\n"); return 1; }
        std::printf("%lld %lld %lld %lld\n", static_cast<long long>(p.shares().v), static_cast<long long>(j.cash_e4), static_cast<long long>(j.fees_e4), static_cast<long long>(p.volume()));
    }
    return 0;
}

std::filesystem::path scratch(const char* what) {
    return std::filesystem::temp_directory_path() / (std::string("formal_link_") + what + "_" + std::to_string(std::random_device{}()));
}

// SpscRing.tla and ShmRing.tla on the real rings. A read hands out records in place, so the other side acts while the
// reader is in the middle of a batch. Both sides have their own mapping, like two processes, and either may be replaced.
int rings() {
    long bad = 0, moved = 0;
    std::mt19937 g(5);
    auto pick = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(g); };
    {
        SpscRing<int, 4> r;
        std::deque<int> want;
        for (int n = 0; n < 200'000; ++n) {
            if (pick(0, 1) == 0) {
                const bool ok = r.try_push(n);
                if (ok != (want.size() < 4)) ++bad;
                if (ok) want.push_back(n);
            } else {
                int v = -1;
                const bool ok = r.try_pop(v);
                if (ok != !want.empty() || (ok && v != want.front())) ++bad;
                if (ok) { ++moved; if (!want.empty()) want.pop_front(); }
            }
        }
    }
    {   // two threads: nothing wrong shows on x86 with a missing release, but ThreadSanitizer sees it (check.py builds one)
        static SpscRing<long, 8> r;
        std::thread producer([] { for (long i = 0; i < 20'000; ++i) while (!r.try_push(i)) std::this_thread::yield(); });
        for (long i = 0, v = 0; i < 20'000; ++i) { while (!r.try_pop(v)) std::this_thread::yield(); if (v != i) ++bad; }
        producer.join();
    }
    const auto path = scratch("ring");
    for (int round = 0; round < 200; ++round) {
        constexpr std::size_t cap = 128;
        auto writer = std::make_unique<ShmRing>(path.string(), cap, true);
        auto reader = std::make_unique<ShmRing>(path.string(), cap, false);
        std::uint32_t next = 1, expect = 1;
        auto write = [&] {
            std::uint8_t b[56];
            const auto len = static_cast<std::size_t>(8 * pick(0, 7));  // the ring rounds up to 8, so use whole words
            std::memset(b, static_cast<int>(next & 0xFF), sizeof b);
            if (writer->try_write(next, b, len)) ++next;
        };
        struct Death {};
        for (int n = 0; n < 200 && bad == 0; ++n) {
            for (int k = pick(0, 3); k > 0; --k) write();
            if (pick(0, 40) == 0) writer = std::make_unique<ShmRing>(path.string(), cap, false);
            const std::uint32_t first = expect;
            try {
                reader->read([&](std::uint32_t type, const std::uint8_t* p, std::size_t len) {
                    for (int k = pick(0, 2); k > 0; --k) write();  // the producer does not wait for us
                    if (type != expect) ++bad; else ++expect;
                    for (std::size_t i = 0; i < len && i < 56; ++i) if (p[i] != (type & 0xFF)) { ++bad; break; }
                    if (bad == 0 && pick(0, 60) == 0) throw Death{};
                }, 64);
            } catch (const Death&) {  // the reader died: its last batch comes again
                expect = first;
                reader = std::make_unique<ShmRing>(path.string(), cap, false);
            }
            moved += expect - first;
        }
    }
    std::filesystem::remove(path);
    std::printf("%ld messages through both rings, %ld wrong\n", moved, bad);
    return bad == 0 && moved > 0 ? 0 : 1;
}

// Journal.tla on the real files: the process dies with part of a write done, recovers, and goes on.
int journal_runs(int runs) {
    long deaths = 0, bad = 0, torn = 0;
    const auto path = scratch("journal");
    for (int n = 0; n < runs; ++n) {
        std::mt19937 g(static_cast<unsigned>(n));
        auto pick = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(g); };
        struct Rec { bool fill; std::uint64_t id; std::int64_t qty; };
        std::vector<Rec> all;           // everything the file holds whole
        std::vector<std::size_t> ends;  // and where each of it ends
        std::filesystem::remove(path);
        { ejournal::Writer w(path.string()); w.start_new(1, "day"); }
        for (int life = 0; life < 4; ++life) {
            try {
                const auto rec = ejournal::recover(path.string());
                const auto it = rec.symbols.find(0);
                const auto s = it == rec.symbols.end() ? ejournal::SymbolState{} : it->second;
                std::int64_t pos = 0;
                std::uint64_t last = 0, fills = 0;
                for (const auto& r : all) { if (r.fill) { pos += r.qty; ++fills; } else last = r.id; }
                if (s.position != pos || s.last_id != last || s.fills.size() != fills) ++bad;
                torn += rec.torn_bytes > 0;
                ejournal::Writer w(path.string());
                w.resume(rec);
                std::uint64_t id = s.last_id;
                std::size_t flushed = rec.valid_bytes;
                for (int batch = pick(1, 4); batch > 0; --batch) {
                    std::vector<Rec> now;
                    for (int k = pick(1, 3); k > 0; --k) {
                        const bool fill = id > 0 && pick(0, 1) == 0;
                        if (fill) pos += 100; else ++id;
                        w.add(ejournal::RecType::Order, 0, ejournal::OrderRec{1, 100, 100, 0, pos, id, static_cast<std::uint8_t>(fill ? JournalKind::Fill : JournalKind::OrderSent), 0, 0, {}});
                        now.push_back({fill, id, 100});
                    }
                    w.flush();
                    const std::size_t size = std::filesystem::file_size(path), each = (size - flushed) / now.size();
                    std::size_t kept = size;
                    if (batch == 1) {  // the last write got this far
                        kept = flushed + static_cast<std::size_t>(pick(0, static_cast<int>(size - flushed)));
                        std::filesystem::resize_file(path, kept);
                        ++deaths;
                    }
                    for (std::size_t k = 0; k < now.size(); ++k) if (flushed + (k + 1) * each <= kept) all.push_back(now[k]);
                    flushed = kept;
                }
            } catch (const std::exception&) { ++bad; break; }
        }
    }
    std::filesystem::remove(path);
    // Watchdog.tla: a stamp that was there before proves nothing, one that moves does, and silence is noticed.
    WarmWatchdog dog(100, 7);
    for (int t = 0; t < 1000; t += 10) (void)dog.update(7, t);
    if (dog.state() != WarmWatchdog::State::Waiting) ++bad;
    (void)dog.update(8, 1000);
    if (dog.state() != WarmWatchdog::State::Up || dog.update(8, 1100) != WarmWatchdog::Change::None || dog.update(8, 1101) != WarmWatchdog::Change::Lost) ++bad;
    std::printf("%ld deaths in the middle of a write, %ld of them left half a record, %ld wrong recoveries\n", deaths, torn, bad);
    return bad == 0 && torn > 0 ? 0 : 1;
}

// What the venue did to our orders, rebuilt from the journal: reports are journalled in the order the venue made them.
struct Audit {
    struct Resting { bool buy; std::int64_t px, leaves; };
    std::int64_t limit;
    std::map<std::uint64_t, Resting> sent, rest;
    std::map<std::uint64_t, bool> crossing;  // immediate-or-cancel: a flatten
    std::int64_t pos{0}, worst{0};
    long fills{0}, over{0}, self_trades{0}, breaches{0}, orders{0};

    void meets(const Resting& o, std::uint64_t id) {
        for (const auto& [k, r] : rest) if (k != id && r.buy != o.buy && (o.buy ? o.px >= r.px : o.px <= r.px)) { ++self_trades; return; }
    }
    void on(const JournalEvent& e) {
        const auto id = e.id.v;
        switch (e.kind) {
            case JournalKind::OrderSent: ++orders; sent[id] = {e.side == Side::Buy, e.price.v, e.qty.v}; crossing[id] = e.detail == 1; break;
            case JournalKind::Ack: if (!crossing[id]) { meets(sent[id], id); rest[id] = sent[id]; } break;
            case JournalKind::Replaced:
                if (auto it = rest.find(id); it != rest.end()) { it->second.px = e.price.v; it->second.leaves = e.qty.v; meets(it->second, id); }
                break;
            case JournalKind::Cancelled: case JournalKind::Rejected: rest.erase(id); break;
            case JournalKind::Fill:
                pos += sign(e.side) * e.qty.v;
                ++fills;
                worst = std::max<std::int64_t>(worst, std::llabs(pos));
                if (std::llabs(pos) > limit) ++over;
                if (auto it = rest.find(id); it != rest.end() && (it->second.leaves -= e.qty.v) <= 0) rest.erase(it);
                break;
            case JournalKind::RiskBreach: if (e.detail >= 200) ++breaches; break;
            default: break;
        }
    }
};

Timestamp us(std::int64_t v) { return Timestamp{v * kNsPerUs}; }

struct Rig {
    SimVenue venue;
    SimClock clock;
    MemoryJournal journal{1024};
    MarketMaker<SimVenue, SimClock, MemoryJournal> mm;
    std::int64_t limit;
    explicit Rig(const MarketMakerConfig& c) : venue(SimVenueConfig{}), mm(c, venue, clock, journal), limit(c.risk.max_position.v) {}
    static inline bool fixed = false;  // MarketMakerConfig::count_in_flight, for every configuration made here
    static MarketMakerConfig config(std::int64_t max_position, std::int64_t size) {
        MarketMakerConfig c;
        c.count_in_flight = fixed;
        c.book_includes_own_orders = false;
        c.strict_pull = true;  // as mm_engine runs
        c.risk.max_msgs_per_second = 1'000'000;
        c.quote.max_position = c.risk.max_position = Qty{max_position};
        c.quote.quote_qty = Qty{size};
        return c;
    }
    void level(Side s, std::int64_t px, std::int64_t q) { venue.on_level(s, Price{px}, Qty{q}); mm.on_level(s, Price{px}, Qty{q}); }
    void run(Timestamp t) { venue.advance_to(t); venue.deliver(t, [this](const ExecutionReport& r) { mm.on(r); }); }
    void book(Timestamp t) { run(t); mm.on_book_changed(t); }
    // Somebody trades through `px` of the resting side: an order of ours that is better gets up to q.
    void trade(Side resting, std::int64_t px, std::int64_t q, Timestamp t) { venue.advance_to(t); venue.on_event({t, MarketEventType::Execute, resting, Price{px}, Qty{q}, 999}); }
    Audit audit() const { Audit a{limit, {}, {}, {}}; for (const auto& e : journal.events()) a.on(e); return a; }
};

int shown = 0, missing = 0;
void finding(const char* what, bool happened, const std::string& detail) {
    std::printf("%-9s %s: %s\n", happened ? "CONFIRMED" : "not seen", what, detail.c_str());
    ++(happened ? shown : missing);
}

int findings(bool fixed) {
    Rig::fixed = fixed;
    {   // OrderFlow PositionLimit: a fill crosses a replace. The replace asks for the full size again.
        Rig r(Rig::config(200, 200));
        r.level(Side::Buy, 100'000, 1000); r.level(Side::Sell, 100'300, 1000);
        r.book(us(1'000)); r.book(us(1'200));                    // bid 200 at 10.00 is live
        r.level(Side::Buy, 100'100, 1000);
        r.book(us(1'300));                                       // replace to 10.01 leaves
        r.trade(Side::Buy, 99'900, 100, us(1'310));              // 100 fill before it arrives
        r.run(us(1'400));
        r.trade(Side::Buy, 100'000, 200, us(1'500));             // and the replaced order fills whole
        r.run(us(1'600));
        finding("position limit, replace against fill", r.audit().worst > 200, "limit 200, position " + std::to_string(r.mm.position().shares().v));
    }
    {   // OrderFlow PositionLimit with the ladder: the second order does not count the first, which is still in flight.
        auto c = Rig::config(400, 400);
        c.quote.ladder_levels = 1;
        Rig r(c);
        r.level(Side::Buy, 100'000, 1000); r.level(Side::Buy, 99'900, 1000); r.level(Side::Sell, 100'100, 1000);
        r.book(us(1'000)); r.run(us(1'200));
        r.trade(Side::Buy, 99'000, 5000, us(1'300)); r.run(us(1'400));
        finding("position limit, ladder", r.audit().worst > 400, "limit 400, position " + std::to_string(r.mm.position().shares().v));
    }
    {   // OrderFlow NoSelfTrades: the ask moves down to a price the bid is already on its way to.
        Rig r(Rig::config(2000, 200));
        r.level(Side::Buy, 100'000, 1000); r.level(Side::Sell, 100'300, 1000);
        r.book(us(1'000)); r.book(us(1'200));
        r.level(Side::Buy, 100'100, 1000);
        r.book(us(1'300));                                       // bid is replaced to 10.01
        r.book(us(1'355));                                       // where it rests at 1350; we hear of it at 1375
        r.level(Side::Buy, 100'100, 0); r.level(Side::Sell, 100'100, 1000);
        r.book(us(1'360));                                       // meanwhile the ask is replaced to 10.01
        r.run(us(1'500));
        const auto a = r.audit();
        finding("our buy meets our own sell", a.self_trades > 0, std::to_string(a.self_trades) + " meeting at the venue, no check refused it");
    }
    if (fixed) {  // the three above are what count_in_flight is for
        std::printf("%d of 3 still happen with count_in_flight\n", shown);
        return shown == 0 ? 0 : 1;
    }
    {   // OrderFlow FlattenNeverFlips: the ask fills while its cancel is on the way, and the flatten sells it again.
        Rig r(Rig::config(2000, 200));
        r.level(Side::Buy, 100'000, 1000); r.level(Side::Sell, 100'100, 1000);
        r.book(us(1'000)); r.run(us(1'200));
        r.trade(Side::Buy, 99'900, 200, us(1'300)); r.run(us(1'400));  // long 200, the ask rests
        const auto before = r.mm.position().shares().v;
        r.mm.enable(false, us(1'500)); (void)r.mm.flatten(us(1'500));  // what the console's Flatten does
        r.trade(Side::Sell, 100'200, 200, us(1'510));
        r.run(us(2'000));
        const auto after = r.mm.position().shares().v;
        finding("flatten turns a long position short", before > 0 && after < 0, "position " + std::to_string(before) + " before, " + std::to_string(after) + " after");
    }
    {   // OrderFlow NoBreach with VenueMayCancel: an unsolicited cancel while a replace is on its way.
        Rig r(Rig::config(2000, 200));
        r.level(Side::Buy, 100'000, 1000); r.level(Side::Sell, 100'300, 1000);
        r.book(us(1'000)); r.book(us(1'200));
        r.level(Side::Buy, 100'100, 1000);
        r.book(us(1'300));
        r.mm.on(ExecutionReport{us(1'301), r.mm.bid().id, ExecType::Cancelled, Side::Buy, Price{100'000}, Qty{200}, Qty{0}, false});
        finding("venue cancel during a replace trips the kill switch", r.mm.killed(), "fails safe; the OUCH and FIX gateways translate it to Rejected");
    }
    {   // Journal IdsAreUnique with Live: death between sending and flushing. The next engine starts at the same id.
        const auto path = std::filesystem::temp_directory_path() / ("formal_link_" + std::to_string(std::random_device{}()) + ".journal");
        const ejournal::OrderRec o{1, 100'000, 200, 0, 0, 1, static_cast<std::uint8_t>(JournalKind::OrderSent), 0, 0, {}};
        {
            ejournal::Writer w(path.string());
            w.start_new(1, "day");
            w.add(ejournal::RecType::Order, 0, o);  // the order has gone to the gateway; the process dies before flush()
        }
        const auto rec = ejournal::recover(path.string());
        const auto it = rec.symbols.find(0);
        const std::uint64_t next = (it == rec.symbols.end() ? 0 : it->second.last_id) + 1;
        std::filesystem::remove(path);
        finding("order id used twice after a crash (live venue only, not built)", next == 1, "order 1 was sent, the next engine sends order " + std::to_string(next));
    }
    std::printf("%d counterexamples confirmed on the C++ code, %d not seen\n", shown, missing);
    return missing == 0 ? 0 : 1;
}

// Random markets, fills and operators on the real market maker and venue. The invariants TLC proves for the model must
// hold here too; the ones it refutes are counted.
int random_runs(int runs, unsigned seed, bool fixed) {
    Rig::fixed = fixed;
    long lowered = 0, stale = 0, beyond = 0, stuck = 0;
    long orders = 0, fills = 0, breaches = 0, disagree = 0, left = 0, over = 0, self = 0, quiet = 0;
    for (int n = 0; n < runs; ++n) {
        std::mt19937 g(seed + static_cast<unsigned>(n));
        auto pick = [&](int a, int b) { return static_cast<std::int64_t>(std::uniform_int_distribution<int>(a, b)(g)); };
        auto c = Rig::config(pick(1, 5) * 200, 200);
        c.quote.ladder_levels = pick(0, 3) == 0 ? 1 : 0;
        c.quote.join_only = pick(0, 1) == 0;
        Rig r(c);
        std::mt19937 change(seed + 77'000u + static_cast<unsigned>(n));  // with the fix, every other session changes its limit
        const bool changes = fixed && n % 2 == 1;
        std::int64_t bid = 100'000, spread = 100, t = 1'000;
        auto quote = [&](std::int64_t q) { for (int i = 0; i < 4; ++i) { r.level(Side::Buy, bid - 100 * i, q); r.level(Side::Sell, bid + spread + 100 * i, q); } };
        quote(1000);
        for (int k = 0; k < 400; ++k) {
            t += pick(1, 60);
            r.run(us(t));
            const auto what = pick(0, 99);
            if (what < 45) { quote(0); bid += 100 * pick(-1, 1); spread = 100 * pick(1, 3); quote(100 * pick(1, 20)); }
            else if (what < 80) {
                const bool buy = pick(0, 1) == 0;
                r.trade(buy ? Side::Buy : Side::Sell, buy ? bid - 100 * pick(0, 2) : bid + spread + 100 * pick(0, 2), 100 * pick(1, 4), us(t));
            }
            else if (what < 82) r.mm.trip_kill_switch(us(t));
            else if (what < 84) r.mm.enable(false, us(t));
            else if (what < 92) { r.mm.rearm_kill_switch(us(t)); r.mm.enable(true, us(t)); }
            else if (what < 94) r.mm.set_overlay(2, 0, us(t));
            else if (what < 98) r.mm.set_overlay(0, 0, us(t));
            else {   // let everything arrive, then compare the two sides
                t += 400;
                r.run(us(t)); r.run(us(t + 400)); t += 400;
                ++quiet;
                std::size_t working = 0;
                const Audit now = r.audit();
                for (const Order* o : {&r.mm.bid(), &r.mm.ask(), &r.mm.bid2(), &r.mm.ask2()}) {
                    if (o->in_flight()) ++disagree;
                    if (o->working()) {
                        ++working;
                        const auto it = now.rest.find(o->id.v);
                        if (r.venue.true_queue_ahead(o->id) < 0 || it == now.rest.end() || it->second.leaves != o->leaves.v || it->second.px != o->price.v) ++disagree;
                    }
                }
                if (working != r.venue.resting()) ++disagree;
                if ((r.mm.killed() || !r.mm.enabled() || r.mm.caution() == 2) && r.venue.resting() != 0) ++left;
            }
            r.mm.on_book_changed(us(t));
            if (changes && change() % 40 == 0) {  // the risk limit alone, as the console can
                auto lim = r.mm.config().risk;
                const Qty old = lim.max_position;
                lim.max_position = Qty{100 * static_cast<std::int64_t>(1 + change() % 10)};
                lowered += lim.max_position < old;
                r.mm.set_risk_limits(lim, us(t));
                if (change() % 2 == 0) {  // the last word before everything arrives: what rests must fit the new limit
                    t += 400; r.run(us(t)); t += 400; r.run(us(t));
                    const std::int64_t pos = r.mm.position().shares().v;
                    const Audit now = r.audit();
                    for (const std::int64_t side : {1, -1}) {
                        std::int64_t rest = 0;
                        for (const auto& [id, o] : now.rest) if (o.buy == (side > 0)) rest += o.leaves;
                        if (rest > 0 && side * pos + rest > lim.max_position.v) ++stale;
                    }
                }
            }
        }
        if (changes) {   // a calm market that trades both ways: a position beyond the limit must come down
            r.mm.rearm_kill_switch(us(t)); r.mm.enable(true, us(t)); r.mm.set_overlay(0, 0, us(t));
            quote(0); spread = 100; quote(1000);
            const std::int64_t from = std::llabs(r.mm.position().shares().v), cap = r.mm.config().risk.max_position.v;
            for (int k = 0; k < 60; ++k) {
                t += 500; r.book(us(t)); r.run(us(t + 200));
                r.trade(k % 2 ? Side::Buy : Side::Sell, k % 2 ? bid - 300 : bid + spread + 300, 200, us(t + 250));
            }
            r.run(us(t + 900)); t += 1'000;
            beyond += from > cap;
            if (std::llabs(r.mm.position().shares().v) > cap) ++stuck;
        }
        const auto a = r.audit();
        orders += a.orders; fills += a.fills; breaches += a.breaches; over += changes ? 0 : a.over; self += a.self_trades;
    }
    std::printf("%d random sessions, %ld orders, %ld fills, %ld quiet moments compared\n", runs, orders, fills, quiet);
    std::printf("must be zero: illegal transitions %ld, disagreements with the venue %ld, orders left after a stop %ld\n", breaches, disagree, left);
    std::printf(fixed ? "must be zero: fills beyond the position limit %ld, meetings with our own order %ld\n" : "known gaps:   fills beyond the position limit %ld, meetings with our own order %ld\n", over, self);
    if (fixed) std::printf("must be zero: of %ld lowered limits, sides still resting beyond them %ld; of %ld positions left beyond the limit, not worked down %ld\n", lowered, stale, beyond, stuck);
    return breaches + disagree + left == 0 && (!fixed || (over + self + stale + stuck == 0 && lowered > 0 && beyond > 0)) && orders > 0 && fills > 0 && quiet > 0 ? 0 : 1;
}

std::vector<JournalEvent> day(const std::string& file, std::int64_t& limit, bool fixed = false) {
    BacktestConfig cfg;
    cfg.mm.book_includes_own_orders = false;  // the configuration of the golden replay
    cfg.mm.count_in_flight = fixed;
    limit = cfg.mm.risk.max_position.v;
    ReplaySession r(cfg);
    itch::EventSource<ReplaySession> src(r, 1 << 17);
    itch::read_binary_file(file, [&](const std::uint8_t* m, std::size_t n) { src.on_message(m, n); });
    (void)r.finish(Timestamp{16 * 3600 * kNsPerSec});
    return r.journal().events();
}

int audit(int n, char** files) {
    const bool fixed = n > 0 && std::string(files[0]) == "fixed";
    if (fixed) { --n; ++files; }
    for (int i = 0; i < n; ++i) {
        Audit a{0, {}, {}, {}};
        std::int64_t limit = 0;
        const auto events = day(files[i], limit, fixed);
        a.limit = limit;
        for (const auto& e : events) a.on(e);
        std::printf("%s orders %ld fills %ld limit %lld worst %lld over %ld self %ld breaches %ld\n", files[i], a.orders, a.fills, static_cast<long long>(limit),
                    static_cast<long long>(a.worst), a.over, a.self_trades, a.breaches);
        std::fflush(stdout);
    }
    return 0;
}

int trace(const std::string& file, std::size_t lines) {
    static constexpr const char* k[] = {"OrderSent", "ReplaceSent", "CancelSent", "Ack", "Fill", "Replaced", "Cancelled", "Rejected", "RiskBreach", "KillSwitch", "FeedGap", "FeedRecovered", "ParamsChanged", "Overlay"};
    std::int64_t limit = 0;
    std::size_t n = 0;
    for (const auto& e : day(file, limit)) {
        if (e.kind == JournalKind::RiskBreach && e.detail < 200) continue;  // a refusal: nothing was sent
        if (n++ == lines) break;
        std::printf("%s %llu %s %lld %lld %d\n", k[static_cast<int>(e.kind)], static_cast<unsigned long long>(e.id.v), e.side == Side::Buy ? "B" : "S",
                    static_cast<long long>(e.price.v), static_cast<long long>(e.qty.v), e.detail);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "states") return states();
    if (cmd == "contracts") return contracts();
    if (cmd == "ledger") return ledger();
    if (cmd == "prices") return prices();
    if (cmd == "rings") return rings();
    if (cmd == "journal") return journal_runs(argc > 2 ? std::atoi(argv[2]) : 500);
    if (cmd == "findings") return findings(argc > 2 && std::string(argv[2]) == "fixed");
    if (cmd == "random") return random_runs(argc > 2 ? std::atoi(argv[2]) : 2000, argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 1, argc > 4 && std::string(argv[4]) == "fixed");
    if (cmd == "audit") return audit(argc - 2, argv + 2);
    if (cmd == "trace" && argc > 2) return trace(argv[2], argc > 3 ? static_cast<std::size_t>(std::atoi(argv[3])) : 1000);
    std::fprintf(stderr, "usage: formal_link states|contracts|ledger|prices|rings|journal|findings [fixed]|random [runs] [seed] [fixed]|audit FILE...|trace FILE [lines]\n");
    return 2;
}
