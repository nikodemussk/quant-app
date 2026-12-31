// Fuzz driver for the DBN reader, the market-by-order translation and everything downstream of them.
//
//   dbn_fuzz [--iterations N] [--seed S]
//
// Build it with sanitizers (-DQA_SANITIZE=ON). Four kinds of input, always handed over in pieces of random size:
//   structured  consistent records with some nonsense among them (unknown and repeated ids, wild prices, sizes, times)
//   mutated     such a file with random bytes changed, metadata included, or cut short
//   raw         valid metadata followed by random bytes
//   metadata    random bytes from the start of the metadata block on
// Checked after every event of a structured file: the book the adapter built equals the book the plain rules give (A adds,
// C subtracts, M sets, R clears, T and F change nothing), kept here by separate code. Checked always: no level is ever
// negative, no event is empty, time never runs backwards, and a full market maker and simulated venue survive it.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "adapters/inbound/cme/dbn.hpp"
#include "adapters/inbound/cme/mbo_events.hpp"
#include "apps/simulation/replay.hpp"
#include "apps/synth/dbn_writer.hpp"
#include "domain/instruments/contract_spec.hpp"

using namespace qa;

namespace {

constexpr std::uint32_t kInstrument = 42;
constexpr std::int64_t kMidnight = 1'767'675'600'000'000'000;  // 6 Jan 2026 in New York
const ContractSpec& kContract = *find_contract("ZN");

[[noreturn]] void fail(const char* what, std::uint64_t iteration) {
    std::fprintf(stderr, "PROPERTY VIOLATED at iteration %llu: %s\n", static_cast<unsigned long long>(iteration), what);
    std::abort();
}

using Levels = std::map<std::pair<int, std::int64_t>, std::int64_t>;  // (side, price) -> size

struct Checker {
    ReplaySession& replay;
    std::uint64_t iteration;
    Levels book;
    std::int64_t last{INT64_MIN};
    std::uint64_t events{0};

    void on_event(const MarketEvent& e) {
        if (e.qty.v <= 0 || e.price.v <= 0 || e.price.v % kContract.tick().v != 0) fail("an event without size or off the grid", iteration);
        if (e.ts.ns < last) fail("time ran backwards", iteration);
        last = e.ts.ns;
        replay.on_event(e);
    }
    void on_level_delta(Side s, Price p, Qty d) {
        auto& q = book[{s == Side::Buy ? 0 : 1, p.v}];
        q += d.v;
        if (q < 0) fail("a level went negative", iteration);
        if (q == 0) book.erase({s == Side::Buy ? 0 : 1, p.v});
        replay.on_level_delta(s, p, d);
    }
    void on_message_end(Timestamp t) { ++events; replay.on_message_end(t); }
    void on_feed_state(bool healthy, Timestamp t) { replay.on_feed_state(healthy, t); }
};

// The book by the plain rules.
struct PlainBook {
    struct Order { int side; std::int64_t price, size; };
    std::unordered_map<std::uint64_t, Order> orders;

    void apply(const cme::MboRecord& r) {
        if (r.instrument != kInstrument) return;
        if (r.ts_event >> 62 != 0) return;  // no time, no use
        const auto t = static_cast<std::int64_t>(r.ts_event) - kMidnight;
        if (t < -40LL * 86'400 * kNsPerSec || t > 40LL * 86'400 * kNsPerSec) return;
        const auto px = kContract.price_from_nanos(r.price);
        const int side = r.side == 'B' ? 0 : r.side == 'A' ? 1 : -1;
        const auto it = orders.find(r.order_id);
        const bool known = it != orders.end();
        if (r.action == 'R') { orders.clear(); return; }
        if (r.action == 'A' || (r.action == 'M' && !known)) {
            if (!known && side >= 0 && px && r.size > 0 && r.size != cme::kUndefSize) orders[r.order_id] = Order{side, px->v, r.size};
        } else if (r.action == 'C' && known) {
            it->second.size -= std::min<std::int64_t>(r.size, it->second.size);
            if (it->second.size == 0) orders.erase(it);
        } else if (r.action == 'M' && px && r.size != cme::kUndefSize && (side < 0 || side == it->second.side)) {
            it->second.price = px->v;
            it->second.size = r.size;
            if (r.size == 0) orders.erase(it);
        }
    }
    [[nodiscard]] Levels levels() const {
        Levels l;
        for (const auto& [_, o] : orders) l[{o.side, o.price}] += o.size;
        return l;
    }
};

struct Gen {
    std::mt19937_64 rng;
    std::int64_t at{8 * 3600 * kNsPerSec + 19 * 60 * kNsPerSec};
    std::uint64_t next_id{1};
    std::map<std::uint64_t, cme::MboRecord> live{};

    std::uint64_t n(std::uint64_t lo, std::uint64_t hi) { return std::uniform_int_distribution<std::uint64_t>(lo, hi)(rng); }
    bool coin(double p) { return std::bernoulli_distribution(p)(rng); }

    cme::MboRecord base(char action) {
        cme::MboRecord r;
        r.instrument = kInstrument;
        r.ts_event = r.ts_recv = static_cast<std::uint64_t>(kMidnight + at);
        r.action = action;
        return r;
    }
    cme::MboRecord add() {
        cme::MboRecord r = base('A');
        r.side = coin(0.5) ? 'B' : 'A';
        r.order_id = next_id++;
        r.size = static_cast<std::uint32_t>(n(1, 20));
        r.price = static_cast<std::int64_t>(r.side == 'B' ? 7040 - n(0, 4) : 7040 + n(0, 5)) * kContract.tick_nanos();  // sometimes locked
        live[r.order_id] = r;
        return r;
    }
    cme::MboRecord nonsense() {
        cme::MboRecord r = base("ACMFTRNX\0"[n(0, 8)]);
        r.side = "BAN?"[n(0, 3)];
        r.order_id = coin(0.5) ? n(0, 5) : rng();
        if (r.action != 'R' && live.contains(r.order_id)) r.order_id = ~std::uint64_t{0} - n(0, 9);  // keep `live` true
        // A fill whose cancel never comes leaves the two books apart by design, so this one is of an order never seen.
        if (r.action == 'F') r.order_id = std::uint64_t{1} << 62;
        r.size = coin(0.5) ? static_cast<std::uint32_t>(rng()) : coin(0.5) ? 0 : cme::kUndefSize;
        r.price = coin(0.5) ? static_cast<std::int64_t>(rng()) : coin(0.5) ? cme::kUndefPrice : 7040 * kContract.tick_nanos();
        if (coin(0.1)) r.ts_event = rng();
        if (r.action == 'R') live.clear();
        r.instrument = coin(0.9) ? kInstrument : 7;
        if (r.instrument != kInstrument && r.action == 'R') r.action = 'N';
        return r;
    }
    // One exchange event. The fills of consistent events always get their cancel or modify.
    std::vector<cme::MboRecord> event(bool with_nonsense) {
        at += static_cast<std::int64_t>(coin(0.01) ? n(0, 60) * static_cast<std::uint64_t>(kNsPerSec) : n(0, 100'000'000));
        std::vector<cme::MboRecord> e;
        const double what = std::uniform_real_distribution<double>(0, 1)(rng);
        if (with_nonsense && what < 0.05) {
            e.push_back(nonsense());
        } else if (what < 0.5 || live.size() < 5) {
            e.push_back(add());
        } else if (what < 0.503) {
            live.clear();
            e.push_back(base('R'));
            e.back().flags = cme::kFlagSnapshot;
            for (std::uint64_t i = n(0, 10); i > 0; --i) { e.push_back(add()); e.back().flags = cme::kFlagSnapshot; }
        } else {
            std::vector<cme::MboRecord> after;
            for (std::uint64_t i = n(1, 3); i > 0 && !live.empty(); --i) {
                auto it = live.lower_bound(n(1, next_id));
                if (it == live.end()) it = live.begin();
                cme::MboRecord& o = it->second;
                bool twice = false;
                for (const auto& x : e) twice |= x.order_id == o.order_id;
                if (twice) continue;
                cme::MboRecord r = o;
                r.ts_event = r.ts_recv = static_cast<std::uint64_t>(kMidnight + at);
                r.flags = 0;
                const auto q = static_cast<std::uint32_t>(n(1, o.size));
                if (what < 0.75) {
                    r.action = 'T'; r.side = o.side == 'B' ? 'A' : 'B'; r.size = q + static_cast<std::uint32_t>(n(0, 1)); r.order_id = 0;
                    e.push_back(r);
                    r.action = 'F'; r.side = o.side; r.size = q; r.order_id = o.order_id;
                    e.push_back(r);
                    const bool refill = coin(0.2);
                    r.action = refill || (q < o.size && coin(0.5)) ? 'M' : 'C';
                    o.size = refill ? static_cast<std::uint32_t>(n(1, 20)) : o.size - q;
                    r.size = r.action == 'M' ? o.size : q;
                    after.push_back(r);
                } else if (coin(0.5)) {
                    r.action = 'C'; r.size = q; o.size -= q;
                    after.push_back(r);
                } else {
                    r.action = 'M';
                    r.size = o.size = static_cast<std::uint32_t>(n(0, 30));
                    if (coin(0.5)) r.price = o.price = o.price + (o.side == 'B' ? -1 : 1) * kContract.tick_nanos();
                    after.push_back(r);
                }
                if (o.size == 0) live.erase(it);
            }
            e.insert(e.end(), after.begin(), after.end());
        }
        if (!e.empty()) e.back().flags |= cme::kFlagLast;
        if (!e.empty() && coin(0.002)) e.back().flags |= cme::kFlagMaybeBadBook;
        return e;
    }
};

BacktestConfig futures_like(std::uint64_t iteration) {
    BacktestConfig cfg;
    cfg.mm.tick = cfg.venue.tick = kContract.tick();
    cfg.mm.quote.lot = cfg.mm.risk.lot = Qty{1};
    cfg.mm.quote.quote_qty = Qty{2};
    cfg.mm.quote.max_position = cfg.mm.risk.max_position = cfg.mm.risk.max_order_qty = Qty{10};
    cfg.mm.risk.max_order_notional = INT64_MAX;
    cfg.mm.fees = FeeSchedule{8'200, 8'200, 0, 0.0, 0.0};
    cfg.mm.strict_pull = iteration % 2 == 0;
    cfg.venue.fifo_queue = iteration % 3 != 0;
    cfg.session.start_quoting_ns = (8 * 3600 + 20 * 60) * kNsPerSec;
    return cfg;
}

std::uint64_t number(const std::map<std::string, std::string>& a, const char* name, std::uint64_t otherwise) {
    const auto it = a.find(name);
    return it == a.end() ? otherwise : std::stoull(it->second);
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const std::uint64_t iterations = number(a, "--iterations", 300), seed = number(a, "--seed", 1);

    std::uint64_t records = 0, events = 0, refused = 0, compared = 0, fills = 0;
    for (std::uint64_t it = 0; it < iterations; ++it) {
        Gen g{std::mt19937_64(seed * 1'000'003 + it)};
        const auto mode = it % 4;
        synth::DbnWriter w(static_cast<std::uint64_t>(kMidnight), static_cast<std::uint64_t>(kMidnight) + 1, 20260106, 20260107, {{"ZNH6", kInstrument}, {"ZNM6", 43}});
        const std::size_t metadata = w.bytes().size();
        for (std::uint64_t n = g.n(1, 1500); n > 0; --n) for (const auto& r : g.event(it % 8 != 0)) w.record(r);
        std::vector<std::uint8_t> bytes = w.take();
        if (mode == 1) {
            for (std::uint64_t n = g.n(1, 40); n > 0; --n) bytes[g.n(g.coin(0.2) ? 0 : metadata, bytes.size() - 1)] = static_cast<std::uint8_t>(g.n(0, 255));
            if (g.coin(0.3)) bytes.resize(g.n(0, bytes.size()));
        } else if (mode == 2 || mode == 3) {
            bytes.resize((mode == 2 ? metadata : 8) + g.n(0, 4000));
            for (std::size_t i = mode == 2 ? metadata : 8; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(g.coin(0.5) ? 0 : g.n(0, 255));
            for (std::size_t i = metadata; mode == 2 && i + 56 <= bytes.size(); i += 56) { bytes[i] = 14; bytes[i + 1] = cme::kRtypeMbo; bytes[i + 4] = kInstrument; bytes[i + 5] = bytes[i + 6] = bytes[i + 7] = 0; }
            if (mode == 3) { bytes[3] = static_cast<std::uint8_t>(g.n(1, 3)); bytes[4] = static_cast<std::uint8_t>(g.n(0, 255)); bytes[5] = static_cast<std::uint8_t>(g.n(0, 15)); bytes[6] = bytes[7] = 0; bytes[24] = bytes[25] = 0; }
        }

        ReplaySession replay(futures_like(it));
        Checker check{replay, it, {}};
        cme::MboEventSource<Checker> source(check, kContract, kInstrument, kMidnight);
        PlainBook plain;
        cme::Stream stream;
        try {
            for (std::size_t at = 0; at < bytes.size();) {
                const std::size_t piece = std::min<std::size_t>(g.coin(0.5) ? g.n(1, 200) : g.n(1, 100'000), bytes.size() - at);
                const std::vector<std::uint8_t> exact(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.begin() + static_cast<std::ptrdiff_t>(at + piece));
                at += piece;
                const bool more = stream.push(exact.data(), exact.size(), [&](const std::uint8_t* bytes_of, std::size_t len) {
                    if (!cme::is_mbo(bytes_of, len)) return true;
                    ++records;
                    const cme::MboRecord r = cme::read_mbo(bytes_of);
                    (void)source.on_record(r);
                    if (mode != 0) return true;
                    plain.apply(r);
                    if ((r.flags & cme::kFlagLast) != 0 && r.instrument == kInstrument) {
                        ++compared;
                        if (plain.levels() != check.book) fail("the book differs from the one the plain rules give", it);
                    }
                    return true;
                });
                if (!more) break;
            }
        } catch (const std::runtime_error&) {
            if (mode == 0 || mode == 2) fail("valid metadata was refused", it);
            ++refused;
        }
        source.finish();
        events += check.events;
        fills += static_cast<std::uint64_t>(replay.finish(source.now() + kNsPerSec).fills);
    }
    std::printf("dbn_fuzz: %llu iterations, %llu records, %llu events, %llu books compared, %llu simulated fills, %llu files refused, all properties held\n",
                static_cast<unsigned long long>(iterations), static_cast<unsigned long long>(records), static_cast<unsigned long long>(events),
                static_cast<unsigned long long>(compared), static_cast<unsigned long long>(fills), static_cast<unsigned long long>(refused));
    return 0;
}
