// Client and mock venue joined in memory, with simulated time and injected faults. Used by fix_tests and fix_trials.
#pragma once

#include <cstdio>
#include <fstream>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "adapters/fix/trading_loop.hpp"
#include "adapters/outbound/journal/journal.hpp"
#include "apps/fix_acceptor/mock_venue.hpp"
#include "platform/clock.hpp"

namespace qa::fix {

struct Pipe final : SessionIo {
    std::string bytes;
    bool closed{false};
    bool write(std::string_view b) noexcept override { if (closed) return false; bytes += b; return true; }
    void close() noexcept override { closed = true; }
};

inline constexpr std::int64_t kT0 = 1'767'225'600LL * kNsPerSec;  // 2026-01-01 00:00:00 UTC

struct Faults {
    double cut{0}, drop{0}, duplicate{0}, swap{0}, corrupt{0};  // per message
    double crash{0};                                             // per step
};
struct FaultCounts { std::uint64_t cut{0}, drop{0}, duplicate{0}, swap{0}, corrupt{0}, crash{0}, torn{0}, logons{0}; };

class World {
public:
    using Maker = MarketMaker<FixOrderGateway, SimClock, NullJournal>;

    World(std::uint64_t seed, std::string path) : rng(seed), path_(std::move(path)), venue(seed ^ 0x9E3779B9) {
        std::remove(path_.c_str());
        venue.rules.username = "user"; venue.rules.password = "pw";
        SessionConfig v;
        v.sender = "VENUE"; v.target = "CLIENT"; v.initiator = false; v.queue_offline = true;
        venue_session = std::make_unique<Session>(v, venue_store, venue);
        venue.attach(*venue_session);
        start_client();
    }
    ~World() { stop_client(); std::remove(path_.c_str()); }

    void start_client() {
        store = std::make_unique<MessageStore>(path_, "CLIENT>VENUE");
        GatewayConfig g;
        g.prefix = "QA"; g.symbol = "TEST";
        gw = std::make_unique<FixOrderGateway>(g, *store);
        SessionConfig c;
        c.sender = "CLIENT"; c.target = "VENUE"; c.username = "user"; c.password = "pw";
        session = std::make_unique<Session>(c, *store, *gw);
        gw->attach(*session);
    }
    void stop_client() { loop.reset(); mm.reset(); session.reset(); gw.reset(); store.reset(); }

    void crash() {
        ++counts.crash;
        if (rng() % 2) to_venue->bytes.clear();  // recorded, but the process died before it was sent
        venue_gets();
        venue_session->on_disconnect(now);
        stop_client();
        if (rng() % 3 == 0) {  // died in the middle of writing a record
            ++counts.torn;
            std::ofstream f(path_, std::ios::binary | std::ios::app);
            for (std::uint64_t i = 1 + rng() % 60; i > 0; --i) f.put(static_cast<char>(rng()));
        }
        to_venue = std::make_unique<Pipe>(); to_client = std::make_unique<Pipe>();
        linked = false;
        start_client();
    }

    void step(bool quote, bool trade) {
        now += 5 * kNsPerMs;
        clock.t = Timestamp{now};
        if (!linked && rng() % 20 == 0) {
            to_venue = std::make_unique<Pipe>(); to_client = std::make_unique<Pipe>();
            linked = true;
            ++counts.logons;
            venue_session->on_connect(*to_client, now);
            session->on_connect(*to_venue, now);
        }
        session->on_timer(now);
        venue_session->on_timer(now);
        if (!mm) {
            gw->poll(now);
            if (gw->settled()) {
                MarketMakerConfig mc;
                mc.initial_var_per_sec = 1e4;
                mc.book_includes_own_orders = false;
                mc.strict_pull = true;
                mm = std::make_unique<Maker>(mc, *gw, clock, journal);
                mm->restore(gw->position(), gw->last_order_id());
                loop = std::make_unique<TradingLoop<Maker>>(*mm, *gw);
                mm->on_timer(clock.t);
            }
        }
        if (mm) {
            loop->run(clock.t);
            if (quote && rng() % 4 == 0) move_book();
        }
        if (trade && venue.chance(0.1)) venue.trade_one();
        if (trade) venue.cancel_one();
        if (linked) {
            const bool ok = venue_gets() && client_gets();
            if (!ok || to_venue->closed || to_client->closed) {
                venue_session->on_disconnect(now);
                session->on_disconnect(now);
                linked = false;
            }
        }
        if (venue.chance(faults.crash)) crash();
    }
    void move_book() {
        auto levels = [&](bool on) {
            for (int s : {-1, 1}) for (int d = 1; d <= 3; ++d)
                mm->on_level(s < 0 ? Side::Buy : Side::Sell, Price{mid + s * d * 100}, Qty{on ? 500 + static_cast<std::int64_t>(rng() % 5) * 100 : 0});
        };
        if (book_of_ == mm.get()) levels(false);
        mid += (static_cast<std::int64_t>(rng() % 3) - 1) * 100;
        levels(true);
        book_of_ = mm.get();
        mm->on_book_changed(clock.t);
    }

    // Empty when both sides hold the same orders, position and cash.
    [[nodiscard]] std::string disagreement() {
        auto line = [](std::uint64_t id, bool buy, std::int64_t px, std::int64_t leaves, std::int64_t cum) {
            return std::to_string(id) + (buy ? " B " : " S ") + std::to_string(px) + " " + std::to_string(leaves) + " " + std::to_string(cum);
        };
        std::multiset<std::string> ours, theirs;
        gw->for_open([&](const FixOrderGateway::Open& o) { ours.insert(line(o.id, o.side == Side::Buy, o.price.v, o.leaves.v, o.cum.v)); });
        for (std::size_t i : venue.open_set()) {
            const auto& o = venue.orders[i];
            theirs.insert(line(std::stoull(o.first_id.substr(8)), o.side == '1', o.price, o.leaves(), o.cum));
        }
        if (ours != theirs) {
            std::string s = "open orders differ; ours:";
            for (const auto& x : ours) s += " [" + x + "]";
            s += " theirs:";
            for (const auto& x : theirs) s += " [" + x + "]";
            return s;
        }
        if (gw->position().shares().v != venue.shares) return "position " + std::to_string(gw->position().shares().v) + " vs " + std::to_string(venue.shares);
        if (gw->cash_e4() != venue.cash_e4) return "cash " + std::to_string(gw->cash_e4()) + " vs " + std::to_string(venue.cash_e4);
        if (mm && mm->position().shares().v != venue.shares) return "market maker position " + std::to_string(mm->position().shares().v) + " vs " + std::to_string(venue.shares);
        if (mm && std::llround(mm->position().gross_pnl_usd(0.0) * 10'000.0) != venue.cash_e4) return "market maker cash differs";
        return {};
    }

    std::mt19937_64 rng;
    std::string path_;
    std::int64_t now{kT0}, mid{1'000'000};
    Faults faults;
    FaultCounts counts;
    SimClock clock;
    NullJournal journal;
    MessageStore venue_store;
    MockVenue venue;
    std::unique_ptr<Session> venue_session, session;
    std::unique_ptr<MessageStore> store;
    std::unique_ptr<FixOrderGateway> gw;
    std::unique_ptr<Maker> mm;
    std::unique_ptr<TradingLoop<Maker>> loop;
    std::unique_ptr<Pipe> to_venue = std::make_unique<Pipe>(), to_client = std::make_unique<Pipe>();
    bool linked{false};
    std::vector<std::string>* tape{nullptr};

private:
    // Applies faults message by message. False: the connection broke.
    bool deliver(Pipe& from, Session& to, bool to_the_venue) {
        std::string data;
        data.swap(from.bytes);
        std::vector<std::string> msgs;
        for (std::size_t at = 0; at < data.size();) {
            const Frame f = frame(data.data() + at, data.size() - at);
            if (f.bytes == 0) break;
            msgs.push_back(data.substr(at, f.bytes));
            at += f.bytes;
        }
        std::string wire;
        bool cut = false;
        for (std::size_t i = 0; i < msgs.size() && !cut; ++i) {
            if (tape) tape->push_back((to_the_venue ? "> " : "< ") + printable(msgs[i]));
            if (venue.chance(faults.cut)) { ++counts.cut; wire += msgs[i].substr(0, rng() % msgs[i].size()); cut = true; break; }
            if (venue.chance(faults.drop)) { ++counts.drop; continue; }
            if (i + 1 < msgs.size() && venue.chance(faults.swap)) { ++counts.swap; std::swap(msgs[i], msgs[i + 1]); }
            if (venue.chance(faults.corrupt)) { ++counts.corrupt; msgs[i][rng() % msgs[i].size()] ^= static_cast<char>(1 + rng() % 255); }
            wire += msgs[i];
            if (venue.chance(faults.duplicate)) { ++counts.duplicate; wire += msgs[i]; }
        }
        for (std::size_t at = 0; at < wire.size();) {
            const std::size_t n = std::min<std::size_t>(wire.size() - at, 1 + rng() % 700);
            to.on_bytes(wire.data() + at, n, now);
            at += n;
        }
        return !cut;
    }
    bool venue_gets() { return deliver(*to_venue, *venue_session, true); }
    bool client_gets() { return deliver(*to_client, *session, false); }
    const Maker* book_of_{nullptr};
};

}  // namespace qa::fix
