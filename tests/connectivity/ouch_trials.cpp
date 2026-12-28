// Randomised fault trials for the OUCH/SoupBinTCP client against the mock exchange, over real loopback TCP.
//
//   ouch_trials [--trials 1000] [--seed 1] [--steps 6000]
//
// Each trial draws its own fault rates and drives random orders, replaces and cancels (even trials), or the real
// market maker on a random-walk book (odd trials). Now and then the client process "crashes": the client object
// is thrown away and a new one, knowing nothing, logs in from sequence 1.
// Checked every time the client says Ready after a (re)connect, during trading, and at the end: both sides agree on open orders
// (token, side, price, remaining), position and cash; no token was used twice; the client never halted.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <string>

#include "adapters/outbound/journal/journal.hpp"
#include "adapters/outbound/ouch/order_transport.hpp"
#include "application/market_maker.hpp"
#include "apps/mock_exchange/mock_exchange.hpp"
#include "platform/clock.hpp"

using namespace qa;

namespace {

constexpr std::int64_t kMs = 1'000'000;

struct Totals {
    std::uint64_t reconnects{0}, checks{0}, crashes{0}, orders{0}, fills{0}, partial{0}, given_up{0}, late{0}, repeats{0}, malformed{0},
        silences{0}, resting_checked{0}, mm_kills{0}, drops{0}, dup_tokens{0};
    std::int64_t recover_ns{0}, recover_max{0};
};

[[noreturn]] void fail(std::uint64_t seed, std::int64_t step, const std::string& what) {
    std::fprintf(stderr, "FAIL trial seed %llu step %lld: %s\n", (unsigned long long)seed, (long long)step, what.c_str());
    std::exit(1);
}

struct Client {
    ouch::OrderClient orders;
    ouch::OrderTransport link;
    Client(const Credentials& c, soup::ClientConfig cfg, std::uint16_t port, std::int64_t started_ms)
        : orders("SYNTH", "QAPP", c, cfg, ouch::OrderClient::token_base(started_ms)), link(orders, net::Endpoint{0x7F000001U, port}) {}
};

void compare(const Client& c, const mock::MockExchange& x, std::uint64_t seed, std::int64_t step, Totals& t) {
    ++t.checks;
    if (c.orders.position() != x.position()) fail(seed, step, "position " + std::to_string(c.orders.position()) + " vs exchange " + std::to_string(x.position()));
    if (c.orders.cash_e4() != x.cash_e4()) fail(seed, step, "cash differs");
    const auto mine = c.orders.open();
    if (mine.size() != x.open().size()) fail(seed, step, "open orders " + std::to_string(mine.size()) + " vs exchange " + std::to_string(x.open().size()));
    for (const auto& o : mine) {
        const auto it = x.open().find(o.token);
        if (it == x.open().end() || it->second.side != o.side || it->second.price != o.price || it->second.leaves != o.leaves) fail(seed, step, "an open order differs");
        ++t.resting_checked;
    }
}

void trial(std::uint64_t seed, std::int64_t steps, Totals& t) {
    std::mt19937_64 rng(seed);
    auto u = [&] { return std::uniform_real_distribution<double>(0, 1)(rng); };
    const Credentials cred("tester", "t0psecret");
    mock::MockExchange x(0, cred, rng(), 100 * kMs);
    x.faults.drop_before_read = u() * 0.002;
    x.faults.drop_after_process = u() * 0.002;
    x.faults.drop_mid_packet = u() * 0.004;
    x.faults.malformed = u() * 0.004;
    x.faults.repeat_execution = u() * 0.2;
    x.faults.go_silent = u() * 0.0005;
    x.faults.refuse_order = u() * 0.05;
    x.faults.fill = u() * 0.05;
    x.faults.unsolicited_cancel = u() * 0.01;
    x.faults.max_delay_steps = static_cast<int>(rng() % 20);
    x.faults.replay_from_earlier = rng() % 2 == 0;
    x.faults.cancel_on_disconnect = rng() % 3 != 0;  // some venues or ports don't have it
    soup::ClientConfig cfg;
    cfg.heartbeat_ns = 100 * kMs;
    cfg.timeout_ns = 500 * kMs;
    cfg.backoff_min_ns = 5 * kMs;
    cfg.backoff_max_ns = 100 * kMs;
    auto c = std::make_unique<Client>(cred, cfg, x.port(), 1'750'000'000'000);

    using MM = MarketMaker<ouch::OrderClient, SimClock, MemoryJournal>;
    const bool use_mm = seed % 2 == 1;
    SimClock clock;
    MemoryJournal journal(1 << 12);
    std::unique_ptr<MM> mm;
    std::int64_t mm_base = 0;  // position the exchange had when this market maker started
    double mid_ticks = 5000;
    std::int64_t bid_level = 0, ask_level = 0;
    auto start_mm = [&](std::int64_t position) {
        MarketMakerConfig mc;
        mc.book_includes_own_orders = false;
        mc.max_loss_usd = 1e12;  // random fills against a random walk: not what is being tested
        mm = std::make_unique<MM>(mc, c->orders, clock, journal);
        mm->enable(false, Timestamp{0});
        mm_base = position;
        bid_level = ask_level = 0;
    };
    if (use_mm) start_mm(0);

    std::map<std::uint64_t, bool> live;  // the random trader's own ids
    std::uint64_t next_id = 0;
    bool was_ready = false;
    std::int64_t down_since = -1;
    const std::int64_t settle = steps + 60'000;
    for (std::int64_t i = 0; i < settle; ++i) {
        const std::int64_t now = (i + 1) * kMs;
        const Timestamp ts{now};
        if (i == steps) {  // stop trading and the faults, let everything drain, then compare for the last time
            const bool cod = x.faults.cancel_on_disconnect;
            x.faults = mock::Faults{};
            x.faults.cancel_on_disconnect = cod;
        }
        x.step(now);
        c->link.step(now);
        c->orders.drain([&](const ExecutionReport& r) {
            if (use_mm) mm->on(r);
            else if (r.type == ExecType::Rejected || r.type == ExecType::Cancelled || (r.type == ExecType::Fill && r.leaves.v == 0)) live.erase(r.id.v);
        });
        if (c->orders.phase() == ouch::OrderClient::Phase::Halted) fail(seed, i, "client halted: " + c->orders.session().halt_reason());
        const bool ready = c->orders.phase() == ouch::OrderClient::Phase::Ready;
        if (ready && !was_ready) {
            compare(*c, x, seed, i, t);
            if (!c->orders.open().empty()) fail(seed, i, "ready with orders still open");
            ++t.reconnects;
            if (down_since >= 0) { t.recover_ns += now - down_since; t.recover_max = std::max(t.recover_max, now - down_since); }
            down_since = -1;
            if (use_mm) {
                if (mm_base == INT64_MIN) mm_base = c->orders.position();  // rebuilt after a crash: count from here
                if (c->orders.position() - mm_base != mm->position().shares().v) fail(seed, i, "market maker's position differs from the exchange's");
                mm->enable(true, ts);
            }
        }
        // Also in the middle of trading, whenever everything the exchange has said has been read.
        if (ready && was_ready && i % 20 == 0 && x.connected() && x.all_delivered()) compare(*c, x, seed, i, t);
        if (!ready && was_ready) { down_since = now; if (use_mm) mm->enable(false, ts); }
        was_ready = ready;

        if (i < steps && c->orders.phase() != ouch::OrderClient::Phase::Down && u() < 0.0004) {  // our process dies
            t.given_up += c->orders.given_up(); t.late += c->orders.late_surprises(); t.orders += c->orders.orders_sent();
            c = std::make_unique<Client>(cred, cfg, x.port(), 1'750'000'000'000 + i + 1);
            live.clear();
            was_ready = false;
            down_since = now;
            ++t.crashes;
            if (use_mm) start_mm(INT64_MIN);
            continue;
        }
        if (use_mm) {
            clock.t = ts;
            if (i % 5 == 0) {
                mid_ticks += u() < 0.1 ? (u() < 0.5 ? -1 : 1) : 0;
                const auto b = static_cast<std::int64_t>(mid_ticks) * 100;
                if (b != bid_level) {
                    if (bid_level != 0) { mm->on_level(Side::Buy, Price{bid_level}, Qty{0}); mm->on_level(Side::Sell, Price{ask_level}, Qty{0}); }
                    bid_level = b;
                    ask_level = b + 100;
                }
                mm->on_level(Side::Buy, Price{bid_level}, Qty{100 * static_cast<std::int64_t>(1 + rng() % 20)});
                mm->on_level(Side::Sell, Price{ask_level}, Qty{100 * static_cast<std::int64_t>(1 + rng() % 20)});
                mm->on_book_changed(ts);
            }
            if (i == steps) mm->enable(false, ts);
            if (i > steps) mm->enable(false, ts);
            if (mm->killed()) fail(seed, i, "the market maker saw an impossible order transition");
        } else if (i < steps) {
            const double r = u();
            if (r < 0.10 && live.size() < 20) {
                NewOrder o{OrderId{++next_id}, {}, u() < 0.5 ? Side::Buy : Side::Sell, Price{500'000 + 100 * static_cast<std::int64_t>(rng() % 50)},
                           Qty{100 * static_cast<std::int64_t>(1 + rng() % 5)}, u() < 0.1};
                live[o.id.v] = true;
                (void)c->orders.send(o, ts);  // also while down: it must be refused, not lost
            } else if (r < 0.16 && !live.empty()) {
                auto it = live.begin();
                std::advance(it, static_cast<std::ptrdiff_t>(rng() % live.size()));
                (void)c->orders.replace(OrderId{it->first}, Price{500'000 + 100 * static_cast<std::int64_t>(rng() % 50)}, Qty{100 * static_cast<std::int64_t>(1 + rng() % 5)}, ts);
            } else if (r < 0.20 && !live.empty()) {
                (void)c->orders.cancel(OrderId{live.begin()->first}, ts);
            }
        }
        c->link.flush(now);
        if (i > steps + 1'000 && ready && x.all_delivered() && i % 500 == 499) break;
        if (i == settle - 1) fail(seed, i, "never settled");
    }
    compare(*c, x, seed, steps, t);
    if (x.stats().duplicate_tokens != 0) fail(seed, steps, "a token was used twice");
    const auto& s = x.stats();
    t.fills += s.executions; t.partial += s.partial_fills; t.repeats += s.repeats; t.malformed += s.malformed_sent;
    t.silences += s.silences; t.drops += s.drops; t.dup_tokens += s.duplicate_tokens;
    t.orders += c->orders.orders_sent(); t.given_up += c->orders.given_up(); t.late += c->orders.late_surprises();
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const std::uint64_t n = a.count("--trials") ? std::stoull(a["--trials"]) : 1000, seed = a.count("--seed") ? std::stoull(a["--seed"]) : 1;
    const std::int64_t steps = a.count("--steps") ? std::stoll(a["--steps"]) : 6000;
    Totals t;
    for (std::uint64_t i = 0; i < n; ++i) trial(seed + i, steps, t);
    std::printf("ouch_trials: %llu trials passed. %llu (re)connects reconciled, %llu client crashes, %llu state comparisons (%llu resting orders)\n",
                (unsigned long long)n, (unsigned long long)t.reconnects, (unsigned long long)t.crashes, (unsigned long long)t.checks, (unsigned long long)t.resting_checked);
    std::printf("  exchange: %llu orders sent, %llu executions (%llu partial), %llu connection drops, %llu silences, %llu malformed packets, %llu repeated executions\n",
                (unsigned long long)t.orders, (unsigned long long)t.fills, (unsigned long long)t.partial, (unsigned long long)t.drops, (unsigned long long)t.silences,
                (unsigned long long)t.malformed, (unsigned long long)t.repeats);
    std::printf("  requests given up on %llu, of which surfaced later %llu; duplicate tokens at the exchange %llu; recovery mean %.0f ms, max %.0f ms (simulated clock)\n",
                (unsigned long long)t.given_up, (unsigned long long)t.late, (unsigned long long)t.dup_tokens,
                t.reconnects ? static_cast<double>(t.recover_ns) / 1e6 / static_cast<double>(t.reconnects) : 0.0, static_cast<double>(t.recover_max) / 1e6);
    return 0;
}
