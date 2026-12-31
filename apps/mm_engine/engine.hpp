// The engine's one loop: replays the day at the chosen pace and, between messages, obeys commands, writes the
// journal and reports. Single-threaded, so a command never applies in the middle of a message.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "apps/mm_engine/clocks.hpp"
#include "apps/mm_engine/params_codec.hpp"
#include "apps/mm_engine/session_journal.hpp"
#include "apps/mm_engine/telemetry.hpp"
#include "apps/mm_engine/traded_symbol.hpp"
#include "apps/mm_engine/warm_watchdog.hpp"
#include "platform/shm_ring.hpp"
#include "schemas/ipc_messages.hpp"

namespace qa::engine {

struct EngineOptions {
    BacktestConfig trading;
    double speed{60};               // times real time; 0 = as fast as possible
    std::int64_t start_ns{0};       // exchange time at which pacing begins
    bool exit_when_done{false};
    bool need_warm{true};           // do not trade without the warm path
    double warm_timeout_ms{2000};
    std::filesystem::path recovery_report;
};

class Engine {
public:
    Engine(EngineOptions o, std::vector<TradedSymbol>& syms, SessionJournal& journal, ShmRing& telemetry, ShmRing& control,
           const volatile std::sig_atomic_t& stop)
        : opt_(std::move(o)), syms_(syms), journal_(journal), tel_ring_(telemetry), tel_(telemetry), ctl_(control), stop_(stop),
          watchdog_(static_cast<std::int64_t>(opt_.warm_timeout_ms * 1e6), control.producer_heartbeat()), speed_(opt_.speed) {
        for (const auto& s : syms_) expected_messages_ += static_cast<double>(s.tape.bytes()) / 30.0;
    }

    // `old_control` = the control ring already existed, so it may hold commands written while no engine was running.
    void run(bool old_control) {
        for (auto& s : syms_) s.rs->market_maker().continue_ids_after(first_order_id());
        const bool killed_while_down = old_control && refuse_stale_commands();
        if (journal_.recovering()) {
            recover();
        } else {
            for (auto& s : syms_) journal_.params(s, now_);
            if (killed_while_down) kill_all(0);
        }
        journal_.flush();
        tel_ring_.bump_generation();
        ctl_.bump_generation();  // a warm path that is already running says hello again
        for (auto& s : syms_) tel_.announce(s, now_);
        explain_kill();
        if (opt_.need_warm) wait_for_warm_path();
        while (!stopping()) if (!advance()) break;
        settle();
        while (!stopping() && !opt_.exit_when_done) {
            handle_commands();
            heartbeat(wall_ns(), true);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        for (auto& s : syms_) persist(s);
        journal_.end(now_);
    }

private:
    static constexpr std::int64_t kHeartbeatEvery = 250'000'000;

    [[nodiscard]] bool stopping() const noexcept { return stop_ != 0; }

    // ---- the replay ------------------------------------------------------------------------------
    // The symbol whose next message is the earliest; null at the end of the day.
    [[nodiscard]] TradedSymbol* next_symbol() noexcept {
        TradedSymbol* next = nullptr;
        for (auto& s : syms_) if (!s.tape.done() && (next == nullptr || s.tape.next_ts() < next->tape.next_ts())) next = &s;
        return next;
    }

    // One message, or one heartbeat while waiting for it. False when the day is over.
    bool advance() {
        TradedSymbol* next = next_symbol();
        if (next == nullptr) return false;
        const std::int64_t ts = next->tape.next_ts();
        if (!paced_ && ts >= opt_.start_ns) {
            paced_ = true;
            now_ = std::max(now_, ts);
            repace();
        }
        if (paced_ && speed_ > 0 && !wait_until_due(ts)) {
            const std::int64_t wall = wall_ns();
            for (auto& s : syms_) snapshot(s, wall, false);
            heartbeat(wall, false);
            return true;
        }
        now_ = std::max(now_, ts);
        next->step();
        persist(*next);
        ++processed_;
        if ((processed_ & 63) == 0 || paced_) {
            handle_commands();
            const std::int64_t wall = wall_ns();
            if (paced_ || (processed_ & 0xFFFF) == 0) {
                for (auto& s : syms_) { s.rs->pump(Timestamp{now_}); snapshot(s, wall, false); }
            }
            if (wall - last_heartbeat_ > kHeartbeatEvery) heartbeat(wall, false);
        }
        return true;
    }

    [[nodiscard]] std::int64_t due(std::int64_t ts) const noexcept {
        return pace_wall0_ + static_cast<std::int64_t>(static_cast<double>(ts - pace_ts0_) / speed_);
    }

    // Serves commands until the message at `ts` is due. False = not due yet, but a heartbeat is.
    bool wait_until_due(std::int64_t ts) {
        while (speed_ > 0) {
            const std::int64_t wall = wall_ns(), at = due(ts);
            if (wall >= at || stopping()) break;
            handle_commands();
            if (wall - last_heartbeat_ > kHeartbeatEvery) break;  // keep telemetry flowing in quiet periods
            if (at - wall > 2'000'000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return !(speed_ > 0 && wall_ns() < due(ts));
    }

    void repace() { pace_wall0_ = wall_ns(); pace_ts0_ = now_; }

    // End of the day (or Ctrl+C): flat, final snapshots, results.
    void settle() {
        for (auto& s : syms_) {
            const auto r = s.rs->finish(Timestamp{16 * 3600 * kNsPerSec});
            s.take_fills(r.fill_log);
            snapshot(s, wall_ns(), true);
            std::int64_t maker = 0;
            for (const auto& f : s.fills) maker += f.taker ? 0 : f.qty.v;
            std::printf("%-5s net $%9.2f  fills %6zu  maker %8lld sh  max |pos| %5lld\n", s.name.c_str(), r.net_pnl_usd,
                        s.fills.size(), static_cast<long long>(maker), static_cast<long long>(r.max_abs_position));
        }
        std::fflush(stdout);
    }

    // ---- journal and telemetry -------------------------------------------------------------------
    // Runs after every message and before any telemetry: nobody hears of a fill the journal does not have, and an
    // order is journalled before the (simulated) venue can see it, which is at least one message later.
    void persist(TradedSymbol& s) {
        s.take_fills(s.rs->fill_log());
        journal_.orders(s, opt_.trading.mm.fees);
    }

    void snapshot(TradedSymbol& s, std::int64_t wall, bool force) {
        persist(s);
        // Which kill it is goes out before the kill itself: a re-arm names it.
        if (s.rs->market_maker().killed() && kill_id() != sent_kill_id_) heartbeat(wall, false);
        tel_.snapshot(s, now_, wall, force);
    }

    void snapshot_all() { for (auto& s : syms_) snapshot(s, wall_ns(), true); }

    void heartbeat(std::int64_t wall, bool done) {
        const double progress = done ? 1.0 : std::min(1.0, static_cast<double>(processed_) / std::max(1.0, expected_messages_));
        (void)tel_.send(ipc::MsgType::Heartbeat, ipc::Heartbeat{now_, wall, speed_, progress, static_cast<std::int64_t>(processed_),
                        any_killed() ? 1u : 0u, done ? 1u : 0u, kill_id()});
        journal_.progress(now_, processed_);
        sent_kill_id_ = kill_id();
        last_heartbeat_ = wall;
    }

    // A warm path attached (or this engine is new to it): send it the whole session again.
    void resync() {
        (void)tel_.send(ipc::MsgType::Resync, ipc::Resync{ctl_.generation(), now_});
        for (auto& s : syms_) {
            tel_.announce(s, now_);
            s.forget_published_fills();
        }
        explain_kill();
    }

    // ---- the kill switch and the warm path's sign of life ----------------------------------------
    // Pull everything on every symbol and stay killed. The venue is pumped so the cancels are done on return;
    // on_external in between catches an order that was still in flight when the switch tripped.
    void kill_all(std::uint8_t cause) {
        const std::int64_t trip = round_trip();
        for (auto& s : syms_) {
            s.rs->market_maker().trip_kill_switch(Timestamp{now_});
            s.rs->pump(Timestamp{now_ + trip});
            s.rs->on_external(Timestamp{now_ + trip});
            s.rs->pump(Timestamp{now_ + 2 * trip});
        }
        kill_cause_ = cause;
        snapshot_all();
    }

    [[nodiscard]] std::int64_t round_trip() const noexcept { return opt_.trading.venue.order_latency_ns + opt_.trading.venue.report_latency_ns; }

    // An engine before this one may have sent orders that no journal here shows: it died before the flush, or its session
    // was another one. The clock is beyond them all: ten ids a millisecond, which no engine sends.
    [[nodiscard]] static std::uint64_t first_order_id() { return static_cast<std::uint64_t>(wall_ns() / 1'000'000) * 10; }

    [[nodiscard]] bool any_killed() const { return std::ranges::any_of(syms_, [](const TradedSymbol& s) { return s.rs->market_maker().killed(); }); }

    // Counts every kill of any symbol, from the start time in ms, so that an engine never repeats an id of the one before it.
    [[nodiscard]] std::uint64_t kill_id() const {
        std::uint64_t id = first_kill_id_;
        for (const auto& s : syms_) id += s.rs->market_maker().kills();
        return id;
    }

    void explain_kill() {
        if (kill_cause_ < ipc::kKillWarmLost) return;
        (void)tel_.send(ipc::MsgType::Event, ipc::Event{now_, syms_.front().id, static_cast<std::uint8_t>(JournalKind::KillSwitch), kill_cause_, 0, 0, 0, 0});
    }

    void check_warm_path() {
        if (!opt_.need_warm) return;
        switch (watchdog_.update(ctl_.producer_heartbeat(), mono_ns())) {
            case WarmWatchdog::Change::Connected: std::printf("warm path connected\n"); break;
            case WarmWatchdog::Change::Lost:
                kill_all(ipc::kKillWarmLost);
                explain_kill();
                std::printf("WARM PATH LOST: no sign of life for %.0f ms, every quote pulled, killed until a person re-arms\n", opt_.warm_timeout_ms);
                break;
            case WarmWatchdog::Change::Back: std::printf("warm path is back; still killed until a person re-arms\n"); break;
            case WarmWatchdog::Change::None: return;
        }
        std::fflush(stdout);
    }

    void wait_for_warm_path() {
        std::printf("waiting for the warm path (--no-warm 1 to run without it)\n");
        std::fflush(stdout);
        while (!stopping() && watchdog_.state() == WarmWatchdog::State::Waiting) {
            handle_commands();
            if (wall_ns() - last_heartbeat_ > kHeartbeatEvery) heartbeat(wall_ns(), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    // ---- commands ----------------------------------------------------------------------------------
    void handle_commands() {
        check_warm_path();
        ctl_.read([&](std::uint32_t type, const std::uint8_t* p, std::size_t n) {
            if (obey(static_cast<ipc::MsgType>(type), p, n)) snapshot_all();
        });
    }

    // False for a message too short for its type, which is ignored.
    bool obey(ipc::MsgType type, const std::uint8_t* p, std::size_t n) {
        switch (type) {
            case ipc::MsgType::CmdEnable: return with<ipc::CmdEnable>(p, n, [&](const auto& c) { return enable(c); });
            case ipc::MsgType::CmdKill: return with<ipc::CmdSimple>(p, n, [&](const auto&) { return kill(); });
            case ipc::MsgType::CmdRearm: return with<ipc::CmdRearm>(p, n, [&](const auto& c) { return rearm(c); });
            case ipc::MsgType::CmdSetParams: return with<ipc::CmdSetParams>(p, n, [&](const auto& c) { return set_params(c); });
            case ipc::MsgType::CmdFlatten: return with<ipc::CmdFlatten>(p, n, [&](const auto& c) { return flatten(c); });
            case ipc::MsgType::CmdSetOverlay: return with<ipc::CmdSetOverlay>(p, n, [&](const auto& c) { return set_overlay(c); });
            case ipc::MsgType::CmdSetSpeed: return with<ipc::CmdSetSpeed>(p, n, [&](const auto& c) { return set_speed(c); });
            case ipc::MsgType::CmdHello: resync(); return true;
            default: return true;
        }
    }

    // Decodes the command, runs it and answers: a command returns why it was refused, or null.
    template <class Command, class F>
    bool with(const std::uint8_t* p, std::size_t n, F&& run) {
        if (n < sizeof(Command)) {  // a warm path of another version: say so
            std::uint64_t seq = 0;
            if (n >= sizeof seq) std::memcpy(&seq, p, sizeof seq);
            tel_.ack(seq, now_, "message too short: versions differ");
            return false;
        }
        Command c;
        std::memcpy(&c, p, sizeof c);
        const char* refused = run(c);
        tel_.ack(c.cmd_seq, now_, refused);
        return true;
    }

    template <class F>
    void for_symbol(std::uint16_t id, F&& f) {
        for (auto& s : syms_) if (id == ipc::kAllSymbols || id == s.id) f(s);
    }

    void set_operator(TradedSymbol& s, bool on) {
        s.rs->set_operator_enabled(on, Timestamp{now_});
        journal_.operator_switch(s, now_);
    }

    const char* enable(const ipc::CmdEnable& c) {
        for_symbol(c.sym_id, [&](TradedSymbol& s) { set_operator(s, c.on != 0); });
        return nullptr;
    }

    const char* kill() {
        kill_all(0);
        std::printf("KILL SWITCH tripped at exchange time %.3f s\n", static_cast<double>(now_) * 1e-9);
        return nullptr;
    }

    const char* rearm(const ipc::CmdRearm& c) {
        if (opt_.need_warm && watchdog_.state() != WarmWatchdog::State::Up) return "the warm path is not alive";
        if (c.kill_id != kill_id()) return "killed again since: look, then re-arm";
        kill_cause_ = 0;
        for (auto& s : syms_) s.rs->market_maker().rearm_kill_switch(Timestamp{now_});
        return nullptr;
    }

    const char* set_params(const ipc::CmdSetParams& c) {
        if (const char* why = invalid(c.p, syms_.front().rs->market_maker().config().risk.lot.v)) return why;
        for_symbol(c.sym_id, [&](TradedSymbol& s) {
            apply(s.rs->market_maker(), c.p, Timestamp{now_});
            journal_.params(s, now_);
            tel_.params(s, now_, c.cmd_seq);
        });
        return nullptr;
    }

    const char* flatten(const ipc::CmdFlatten& c) {
        int left = 0;
        for_symbol(c.sym_id, [&](TradedSymbol& s) {
            set_operator(s, false);
            (void)s.rs->market_maker().flatten(Timestamp{now_});
            // The market's next messages bring our quotes back and carry the position out. After the last one it is up to us.
            for (int i = 1; next_symbol() == nullptr && i <= 2; ++i) s.rs->pump(Timestamp{now_ + i * round_trip()});
            left += next_symbol() == nullptr && s.rs->market_maker().position().shares().v != 0;
        });
        return left != 0 ? "not flat: nobody left to trade with" : nullptr;
    }

    const char* set_overlay(const ipc::CmdSetOverlay& c) {
        if (c.caution > 2 || !(std::fabs(c.bias_ticks) <= 0.5)) return "overlay: caution 0..2, bias within 0.5 ticks";
        for_symbol(c.sym_id, [&](TradedSymbol& s) {
            s.rs->market_maker().set_overlay(c.caution, c.bias_ticks, Timestamp{now_});
            journal_.overlay(s, now_, c);
            s.rs->pump(Timestamp{now_ + round_trip()});
        });
        return nullptr;
    }

    const char* set_speed(const ipc::CmdSetSpeed& c) {
        if (!(c.speed >= 0 && c.speed <= 100'000)) return "speed must be 0..100000";
        speed_ = c.speed;
        repace();
        return nullptr;
    }

    // Commands written while no engine was running are refused, never executed late. Except a kill: returns whether
    // there was one.
    bool refuse_stale_commands() {
        bool killed = false;
        ctl_.read([&](std::uint32_t type, const std::uint8_t* p, std::size_t n) {
            const auto t = static_cast<ipc::MsgType>(type);
            if (t == ipc::MsgType::CmdHello || n < sizeof(std::uint64_t)) return;
            std::uint64_t seq = 0;
            std::memcpy(&seq, p, sizeof seq);
            const bool kill = t == ipc::MsgType::CmdKill;
            killed = killed || kill;
            tel_.ack(seq, now_, kill ? nullptr : "sent while the engine was down");
        });
        return killed;
    }

    // ---- recovery ----------------------------------------------------------------------------------
    // The tape is replayed up to the last journalled moment with the kill switch tripped: that rebuilds the
    // market's book and the volatility estimate and sends nothing. Then our own books are put in place.
    void recover() {
        const ejournal::Recovered& rec = journal_.left_behind();
        for (auto& s : syms_) s.rs->market_maker().trip_kill_switch(Timestamp{0});
        for (TradedSymbol* next = next_symbol(); next != nullptr && next->tape.next_ts() <= rec.last_ts && !stopping(); next = next_symbol()) {
            next->step();
            ++processed_;
        }
        now_ = rec.last_ts;
        std::ofstream report(opt_.recovery_report);
        report << "{\"last_ts\":" << rec.last_ts << ",\"records\":" << rec.records << ",\"torn_bytes\":" << rec.torn_bytes
               << ",\"messages_replayed\":" << processed_ << ",\"symbols\":{";
        for (auto& s : syms_) recover_symbol(s, report);
        report << "}}\n";
        journal_.flush();
        kill_cause_ = ipc::kKillRecovered;
        std::printf("recovered to exchange time %.3f s; killed until a person re-arms\n", static_cast<double>(now_) * 1e-9);
    }

    void recover_symbol(TradedSymbol& s, std::ofstream& report) {
        const ejournal::SymbolState r = journal_.left_behind(s.id);
        Position p;
        for (const auto& f : r.fills) {
            FillRecord fr{};
            fr.ts = Timestamp{f.ts};
            fr.side = f.buy ? Side::Buy : Side::Sell;
            fr.price = Price{f.price};
            fr.qty = Qty{f.qty};
            fr.taker = f.taker;
            p.on_fill(fr.side, fr.price, fr.qty, f.fee_e4);
            s.fills.push_back(fr);
        }
        s.fills_high = s.fills.size();
        s.journal_position = r.position;
        auto& mm = s.rs->market_maker();
        mm.restore(p, std::max(r.last_id, first_order_id()));
        if (r.has_params) apply(mm, r.params, Timestamp{now_});
        s.rs->set_operator_enabled(r.operator_on, Timestamp{now_});
        mm.set_overlay(static_cast<int>(r.overlay), r.bias, Timestamp{now_});
        // What the fast-forward and the restore journalled in memory is not news.
        s.persisted = s.journal_sent = s.rs->journal().events().size();
        report << (s.id ? "," : "") << "\"" << s.name << "\":{\"position\":" << r.position << ",\"cash_e4\":" << r.cash_e4
               << ",\"fees_e4\":" << r.fees_e4 << ",\"fills\":" << r.fills.size() << ",\"last_id\":" << r.last_id << ",\"unproven_orders\":[";
        // The simulated venue died with the old engine, so an order without a terminal report is certainly
        // gone: the same as a session with cancel-on-disconnect. A live gateway must confirm that instead.
        bool first = true;
        for (const auto& [id, o] : r.open) {
            report << (first ? "" : ",") << id;
            first = false;
            journal_.cancelled_with_the_venue(s, now_, r.position, id, o.price, o.leaves, o.buy);
        }
        report << "]}";
        std::printf("RECOVERED %-5s position %lld, %zu fills, %zu orders treated as cancelled\n", s.name.c_str(),
                    static_cast<long long>(r.position), r.fills.size(), r.open.size());
    }

    EngineOptions opt_;
    std::vector<TradedSymbol>& syms_;
    SessionJournal& journal_;
    ShmRing& tel_ring_;
    Telemetry tel_;
    ShmRing& ctl_;
    const volatile std::sig_atomic_t& stop_;
    WarmWatchdog watchdog_;

    std::int64_t now_{0};  // exchange time reached by the replay
    double speed_;
    bool paced_{false};
    std::int64_t pace_wall0_{0}, pace_ts0_{0};
    std::uint64_t processed_{0};
    double expected_messages_{0};
    std::uint64_t sent_kill_id_{0};  // in the last heartbeat
    std::int64_t last_heartbeat_{0};
    std::uint8_t kill_cause_{0};
    std::uint64_t first_kill_id_{static_cast<std::uint64_t>(wall_ns() / 1'000'000)};
};

}  // namespace qa::engine
