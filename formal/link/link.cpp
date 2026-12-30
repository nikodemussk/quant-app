// The link between the models in formal/ and the code they describe. The models are not the code, so this program
// makes the code itself show the same tables, the same counterexamples and the same behaviour.
//
//   formal_link states                     the order state machine, as pairs
//   formal_link contracts                  the futures contract table
//   formal_link ledger                     reads "buy px qty fee" lines, prints the books after every fill
//   formal_link findings                   replays TLC's counterexamples on the real classes
//   formal_link random [runs] [seed]       random markets and operators against the invariants of OrderFlow.tla
//   formal_link audit FILE...              recorded ITCH days: how often the known gaps are really reached
//   formal_link trace FILE [lines]         the start of such a day's journal, for OrderFlowTrace.tla
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/outbound/journal/engine_journal.hpp"
#include "apps/simulation/replay.hpp"
#include "domain/instruments/contract_spec.hpp"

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
    static MarketMakerConfig config(std::int64_t max_position, std::int64_t size) {
        MarketMakerConfig c;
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

int findings() {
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
int random_runs(int runs, unsigned seed) {
    long orders = 0, fills = 0, breaches = 0, disagree = 0, left = 0, over = 0, self = 0, quiet = 0;
    for (int n = 0; n < runs; ++n) {
        std::mt19937 g(seed + static_cast<unsigned>(n));
        auto pick = [&](int a, int b) { return static_cast<std::int64_t>(std::uniform_int_distribution<int>(a, b)(g)); };
        auto c = Rig::config(pick(1, 5) * 200, 200);
        c.quote.ladder_levels = pick(0, 3) == 0 ? 1 : 0;
        c.quote.join_only = pick(0, 1) == 0;
        Rig r(c);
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
                for (const Order* o : {&r.mm.bid(), &r.mm.ask(), &r.mm.bid2(), &r.mm.ask2()}) {
                    if (o->in_flight()) ++disagree;
                    if (o->working()) { ++working; if (r.venue.true_queue_ahead(o->id) < 0) ++disagree; }
                }
                if (working != r.venue.resting()) ++disagree;
                if ((r.mm.killed() || !r.mm.enabled() || r.mm.caution() == 2) && r.venue.resting() != 0) ++left;
            }
            r.mm.on_book_changed(us(t));
        }
        const auto a = r.audit();
        orders += a.orders; fills += a.fills; breaches += a.breaches; over += a.over; self += a.self_trades;
    }
    std::printf("%d random sessions, %ld orders, %ld fills, %ld quiet moments compared\n", runs, orders, fills, quiet);
    std::printf("must be zero: illegal transitions %ld, disagreements with the venue %ld, orders left after a stop %ld\n", breaches, disagree, left);
    std::printf("known gaps:   fills beyond the position limit %ld, meetings with our own order %ld\n", over, self);
    return breaches + disagree + left == 0 && orders > 0 && fills > 0 && quiet > 0 ? 0 : 1;
}

std::vector<JournalEvent> day(const std::string& file, std::int64_t& limit) {
    BacktestConfig cfg;
    cfg.mm.book_includes_own_orders = false;  // the configuration of the golden replay
    limit = cfg.mm.risk.max_position.v;
    ReplaySession r(cfg);
    itch::EventSource<ReplaySession> src(r, 1 << 17);
    itch::read_binary_file(file, [&](const std::uint8_t* m, std::size_t n) { src.on_message(m, n); });
    (void)r.finish(Timestamp{16 * 3600 * kNsPerSec});
    return r.journal().events();
}

int audit(int n, char** files) {
    for (int i = 0; i < n; ++i) {
        Audit a{0, {}, {}, {}};
        std::int64_t limit = 0;
        const auto events = day(files[i], limit);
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
    if (cmd == "findings") return findings();
    if (cmd == "random") return random_runs(argc > 2 ? std::atoi(argv[2]) : 2000, argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 1);
    if (cmd == "audit") return audit(argc - 2, argv + 2);
    if (cmd == "trace" && argc > 2) return trace(argv[2], argc > 3 ? static_cast<std::size_t>(std::atoi(argv[3])) : 1000);
    std::fprintf(stderr, "usage: formal_link states|contracts|ledger|findings|random [runs] [seed]|audit FILE...|trace FILE [lines]\n");
    return 2;
}
