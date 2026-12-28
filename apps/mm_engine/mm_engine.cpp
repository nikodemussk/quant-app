// mm_engine: the hot-path process for running on this PC. Replays a recorded Nasdaq day for several
// symbols at a chosen speed through the full stack (ITCH decoder -> market maker -> simulated venue),
// publishes telemetry to the warm path and obeys its commands, both over shared-memory rings.
//
//   mm_engine --root data/itch/subsets/20190130 --symbols INTC,CSCO,AMD,QQQ [--run-dir run] [--speed 60]
//             [--start-at 09:25] [--latency-us 50] [--exit-when-done 1]
//             [--warm-timeout-ms 2000 | --no-warm 1] [--journal PATH|off] [--journal-fsync 1] [--new-session 1]
//             [--flatten-when-killed 1]
//
// --speed      exchange seconds per wall second (0 = as fast as possible); messages before --start-at are
//              replayed at full speed, so a session starts warm.
// --run-dir    where telemetry.ring (engine -> warm) and control.ring (warm -> engine) live. The engine
//              creates both; start it before the warm path.
// --no-warm    run without a warm path and without its watchdog. By default the engine waits for the warm path
//              before the first message, and if its liveness stamp stops for --warm-timeout-ms every quote is
//              pulled and the kill switch stays tripped until a person re-arms it.
// --journal    durable journal, default <run-dir>/engine.journal. If the previous engine died without closing
//              it, this one rebuilds position, cash, fees, parameters and order ids, treats orders without a
//              terminal report as cancelled by the disconnect, and starts killed. See docs/RECOVERY.md.
//              A damaged journal stops the start (exit 3); a second engine in the same run-dir too (exit 4).
// --new-session  ignore an unfinished journal (it is kept as engine.journal.N).
// Single-threaded: one loop merges the symbols' messages by timestamp, paces them, and between messages
// drains the control ring and publishes telemetry. Commands therefore apply between messages, never inside one.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/outbound/journal/engine_journal.hpp"
#include "apps/backtest/replay.hpp"
#include "apps/mm_engine/warm_watchdog.hpp"
#include "platform/shm_ring.hpp"
#include "schemas/ipc_messages.hpp"

using namespace qa;
namespace fs = std::filesystem;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

std::int64_t wall_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::int64_t mono_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Symbol {
    std::string name;
    std::uint16_t id{0};
    std::vector<std::uint8_t> data;
    std::size_t pos{0};
    std::unique_ptr<ReplaySession> rs;
    std::unique_ptr<itch::EventSource<ReplaySession>> src;
    std::vector<FillRecord> fills;            // the whole session, including fills recovered from the journal
    std::size_t log_taken{0};                 // of the replay session's own fill log
    std::size_t fills_sent{0}, fills_high{0}; // published since the last resync / ever
    std::size_t journal_sent{0}, persisted{0};
    std::int64_t journal_position{0};
    std::int64_t maker_shares{0}, taker_shares{0}, position{0};
    std::uint32_t last_flags{0xFFFFFFFF};
    std::int64_t last_snapshot_wall{0};

    [[nodiscard]] bool done() const noexcept { return pos + 2 > data.size(); }
    [[nodiscard]] std::int64_t next_ts() const noexcept {
        const std::size_t len = itch::be16(data.data() + pos);
        return len >= 11 ? static_cast<std::int64_t>(itch::be48(data.data() + pos + 2 + 5)) : 0;
    }
    void step() {
        const std::size_t len = itch::be16(data.data() + pos);
        if (pos + 2 + len > data.size()) { pos = data.size(); return; }
        src->on_message(data.data() + pos + 2, len);
        pos += 2 + len;
    }
};

ipc::ParamsBlock to_block(const MarketMakerConfig& c) {
    ipc::ParamsBlock b{};
    b.gamma = c.quote.gamma;
    b.k = c.quote.k;
    b.tau_seconds = c.quote.tau_seconds;
    b.min_half_spread_ticks = c.quote.min_half_spread_ticks;
    b.skew_ticks_at_max = c.quote.skew_ticks_at_max;
    b.pull_imbalance = c.quote.pull_imbalance;
    b.quote_qty = c.quote.quote_qty.v;
    b.max_position = c.quote.max_position.v;
    b.requote_ticks = c.quote.requote_ticks;
    b.max_spread_ticks = c.quote.max_spread_ticks;
    b.join_only = c.quote.join_only ? 1 : 0;
    b.max_order_qty = c.risk.max_order_qty.v;
    b.max_order_notional_usd = c.risk.max_order_notional / 10'000;
    b.risk_max_position = c.risk.max_position.v;
    b.collar_ticks = c.risk.collar_ticks;
    b.max_msgs_per_second = c.risk.max_msgs_per_second;
    return b;
}

// Sanity checks the engine owns whatever the warm path already checked: a bad value never reaches the quoter.
const char* invalid(const ipc::ParamsBlock& b, std::int64_t lot) {
    if (!(b.gamma > 0 && b.gamma < 10)) return "gamma out of range (0, 10)";
    if (!(b.k > 0 && b.tau_seconds > 0)) return "k and tau must be positive";
    if (!(b.min_half_spread_ticks >= 0.5 && b.min_half_spread_ticks <= 50)) return "min half spread 0.5..50 ticks";
    if (!(b.skew_ticks_at_max >= 0 && b.skew_ticks_at_max <= 50)) return "skew 0..50 ticks";
    if (b.quote_qty <= 0 || b.quote_qty % lot != 0) return "quote size must be a positive whole number of lots";
    if (b.max_position <= 0 || b.risk_max_position <= 0 || b.max_order_qty <= 0) return "limits must be positive";
    if (b.quote_qty > b.max_order_qty) return "quote size above the max order size";
    if (b.requote_ticks < 1 || b.collar_ticks < 1 || b.max_msgs_per_second < 1) return "requote, collar and throttle must be >= 1";
    if (b.max_order_notional_usd <= 0) return "max order notional must be positive";
    return nullptr;
}

template <class MM>
void apply(MM& mm, const ipc::ParamsBlock& b, Timestamp ts) {
    QuotePolicy q = mm.config().quote;
    q.gamma = b.gamma;
    q.k = b.k;
    q.tau_seconds = b.tau_seconds;
    q.min_half_spread_ticks = b.min_half_spread_ticks;
    q.skew_ticks_at_max = b.skew_ticks_at_max;
    q.pull_imbalance = b.pull_imbalance;
    q.quote_qty = Qty{b.quote_qty};
    q.max_position = Qty{b.max_position};
    q.requote_ticks = static_cast<int>(b.requote_ticks);
    q.max_spread_ticks = static_cast<int>(std::min<std::int64_t>(b.max_spread_ticks, 1'000'000));
    q.join_only = b.join_only != 0;
    RiskLimits r = mm.config().risk;
    r.max_order_qty = Qty{b.max_order_qty};
    r.max_order_notional = b.max_order_notional_usd * 10'000;
    r.max_position = Qty{b.risk_max_position};
    r.collar_ticks = b.collar_ticks;
    r.max_msgs_per_second = static_cast<int>(b.max_msgs_per_second);
    mm.set_quote_policy(q, ts);
    mm.set_risk_limits(r, ts);
}

std::string arg(std::map<std::string, std::string>& a, const char* k, const char* d) { return a.count(k) ? a[k] : d; }

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const fs::path root = arg(a, "--root", "data/itch/subsets/20190130");
    const fs::path run = arg(a, "--run-dir", "run");
    double speed = std::stod(arg(a, "--speed", "60"));
    const std::string start_at = arg(a, "--start-at", "09:25");
    const std::int64_t start_ns = (std::stoll(start_at.substr(0, 2)) * 3600 + std::stoll(start_at.substr(3, 2)) * 60) * kNsPerSec;
    const bool exit_when_done = arg(a, "--exit-when-done", "0") == "1";
    std::vector<std::string> names;
    {
        std::stringstream ss(arg(a, "--symbols", "INTC,CSCO,AMD,QQQ,PFE,T,BAC,CMCSA,SQQQ,GE,XLF,F,SIRI,ORCL,KO,VZ,WFC,C,GM,FCX,SNAP,NOK,HPQ,MDLZ,TWTR,JD,NIO,KR,MS,USB,SCHW,ZNGA,IWM,EEM,XLE,GDX,EFA,FXI,HYG,XLK,XLU,XLI,GLD,EWZ,XLV"));
        for (std::string t; std::getline(ss, t, ',');) if (!t.empty()) names.push_back(t);
    }
    if (names.empty() || names.size() > 64) { std::fprintf(stderr, "give 1..64 symbols\n"); return 1; }

    BacktestConfig cfg;
    cfg.venue.order_latency_ns = static_cast<std::int64_t>(std::stod(arg(a, "--latency-us", "50")) * 1000.0);
    cfg.venue.report_latency_ns = cfg.venue.order_latency_ns / 2;
    cfg.mm.strict_pull = true;  // no order in flight may outlive a disable, a feed gap, an event pause or a kill
    // A killed engine sends nothing by itself, not even the 15:59:30 flatten. An operator's flatten still works.
    cfg.session.flatten_when_killed = arg(a, "--flatten-when-killed", "0") == "1";

    std::vector<Symbol> syms(names.size());
    std::uint64_t total_bytes = 0;
    for (std::size_t i = 0; i < names.size(); ++i) {
        Symbol& s = syms[i];
        s.name = names[i];
        s.id = static_cast<std::uint16_t>(i);
        const fs::path f = root / (s.name + "_ITCH50.bin");
        std::ifstream in(f, std::ios::binary);
        if (!in) { std::fprintf(stderr, "cannot open %s\n", f.string().c_str()); return 1; }
        s.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        total_bytes += s.data.size();
        s.rs = std::make_unique<ReplaySession>(cfg);
        s.src = std::make_unique<itch::EventSource<ReplaySession>>(*s.rs, 1 << 17);
    }

    fs::create_directories(run);
    // ---- durable journal: lock it, and read what an engine that died here left behind ----
    const std::string jpath = arg(a, "--journal", (run / "engine.journal").string().c_str());
    std::unique_ptr<ejournal::Writer> journal;
    ejournal::Recovered rec;
    bool recovering = false;
    try {
        if (jpath != "off") {
            journal = std::make_unique<ejournal::Writer>(jpath, arg(a, "--journal-fsync", "0") == "1");
            std::string who = root.filename().string() + "|" + arg(a, "--latency-us", "50");
            for (const auto& n : names) who += "," + n;
            const std::uint64_t identity = ejournal::identity_hash(who);
            const bool fresh = arg(a, "--new-session", "0") == "1";
            if (!fresh) rec = ejournal::recover(jpath);
            recovering = rec.exists && !rec.clean_end && rec.identity == identity;
            if (rec.exists && !rec.clean_end && !recovering)
                std::printf("NOTE: the unfinished journal here belongs to another day, symbol list or latency (%s); starting a new session\n", rec.label.c_str());
            if (rec.torn_bytes > 0) std::printf("NOTE: the journal ended in an incomplete record; %zu bytes cut off\n", rec.torn_bytes);
            if (recovering) {
                journal->resume(rec);
            } else {
                std::error_code ec;
                if (fs::file_size(jpath, ec) > 0 && !ec) {  // never delete an old session's journal
                    int n = 1;
                    while (fs::exists(jpath + "." + std::to_string(n))) ++n;
                    fs::copy_file(jpath, jpath + "." + std::to_string(n));
                }
                rec = {};
                journal->start_new(identity, root.filename().string());
            }
            journal->add(ejournal::RecType::SessionStart, 0, wall_ns());
        }
    } catch (const ejournal::CorruptJournal& e) {
        std::fprintf(stderr, "CORRUPT JOURNAL, not starting: %s\nCheck positions against the venue, then start with --new-session 1.\n", e.what());
        return 3;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mm_engine: %s\n", e.what());
        return 4;
    }

    // ---- rings: carry on with the ones a previous engine left, so a running warm path keeps its mapping ----
    auto ring_exists = [&](const char* name, std::size_t cap) {
        const std::string p = (run / name).string();
        if (ShmRing::reusable(p, cap)) return true;
        std::error_code ec;
        fs::remove(p, ec);  // not truncated in place: another process may still map it
        return false;
    };
    const bool tel_old = ring_exists("telemetry.ring", 1 << 24), ctl_old = ring_exists("control.ring", 1 << 20);
    ShmRing tel((run / "telemetry.ring").string(), 1 << 24, !tel_old);
    ShmRing ctl((run / "control.ring").string(), 1 << 20, !ctl_old);
    const bool need_warm = arg(a, "--no-warm", "0") != "1";
    const double warm_timeout_ms = std::stod(arg(a, "--warm-timeout-ms", "2000"));
    if (!(warm_timeout_ms >= 10)) { std::fprintf(stderr, "--warm-timeout-ms must be at least 10\n"); return 1; }
    WarmWatchdog watchdog(static_cast<std::int64_t>(warm_timeout_ms * 1e6), ctl.producer_heartbeat());
    std::printf("mm_engine: %zu symbols from %s, rings in %s, speed %.0fx from %s\n", syms.size(), root.string().c_str(),
                run.string().c_str(), speed, start_at.c_str());
    std::fflush(stdout);

    auto publish = [&](ipc::MsgType t, const auto& m) { return tel.try_write(static_cast<std::uint32_t>(t), &m, sizeof m, wall_ns()); };
    std::int64_t now_ts = 0;  // exchange time reached by the replay
    auto persist_operator = [&](const Symbol& s) {
        if (journal) journal->add(ejournal::RecType::Operator, s.id, ejournal::OperatorRec{now_ts, s.rs->operator_enabled() ? 1u : 0u});
    };
    auto send_params = [&](const Symbol& s, std::uint64_t seq) {
        ipc::Params p{};
        p.ts = now_ts;
        p.cmd_seq = seq;
        p.sym_id = s.id;
        p.p = to_block(s.rs->market_maker().config());
        (void)publish(ipc::MsgType::Params, p);
    };
    auto announce = [&](const Symbol& s) {
        ipc::SymbolInfo si{};
        si.sym_id = s.id;
        std::memset(si.symbol, ' ', 8);
        std::memcpy(si.symbol, s.name.data(), std::min<std::size_t>(8, s.name.size()));
        si.tick = s.rs->market_maker().config().tick.v;
        si.lot = s.rs->market_maker().config().risk.lot.v;
        (void)publish(ipc::MsgType::SymbolInfo, si);
        send_params(s, 0);
    };

    // Everything that happened to our own orders since the last call goes to the journal. Runs after every
    // message and before any telemetry: nobody hears of a fill the journal does not have, and an order is
    // journalled before the (simulated) venue can see it, which is at least one message later.
    auto persist = [&](Symbol& s) {
        const auto& fl = s.rs->fill_log();
        for (; s.log_taken < fl.size(); ++s.log_taken) s.fills.push_back(fl[s.log_taken]);
        const auto& ev = s.rs->journal().events();
        if (!journal) { s.persisted = ev.size(); return; }
        for (; s.persisted < ev.size(); ++s.persisted) {
            const JournalEvent& e = ev[s.persisted];
            ejournal::OrderRec r{e.ts.ns, e.price.v, e.qty.v, 0, 0, e.id.v, static_cast<std::uint8_t>(e.kind), static_cast<std::uint8_t>(e.side), e.detail, {}};
            if (e.kind == JournalKind::Fill) {
                const FeeSchedule& f = cfg.mm.fees;
                r.fee_e4 = (e.detail != 0 ? f.taker_fee_e4 : f.maker_fee_e4) + f.regulatory_e4(e.side, e.price);
                s.journal_position += sign(e.side) * e.qty.v;
            }
            r.position_after = s.journal_position;
            journal->add(ejournal::RecType::Order, s.id, r);
        }
        journal->flush();
    };
    auto persist_params = [&](const Symbol& s) {
        if (journal) journal->add(ejournal::RecType::Params, s.id, ejournal::ParamsRec{now_ts, to_block(s.rs->market_maker().config())});
    };

    auto snapshot = [&](Symbol& s, std::int64_t wall, bool force) {
        persist(s);
        auto& mm = s.rs->market_maker();
        // Fills and notable journal events first, so a snapshot never shows a position its fills haven't explained.
        // A full ring (warm path gone or behind) keeps them for later instead of losing them.
        for (; s.fills_sent < s.fills.size(); ++s.fills_sent) {
            const FillRecord& f = s.fills[s.fills_sent];
            const std::int64_t after = s.position + sign(f.side) * f.qty.v;
            ipc::Fill m{f.ts.ns, s.id, static_cast<std::uint8_t>(f.side == Side::Buy ? 0 : 1), static_cast<std::uint8_t>(f.taker ? 1 : 0),
                        s.fills_sent < s.fills_high ? 1u : 0u, 0, f.price.v, f.qty.v, after};
            if (!publish(ipc::MsgType::Fill, m)) return;
            s.position = after;
            (f.taker ? s.taker_shares : s.maker_shares) += f.qty.v;
            s.fills_high = std::max(s.fills_high, s.fills_sent + 1);
        }
        const auto& ev = s.rs->journal().events();
        for (; s.journal_sent < ev.size(); ++s.journal_sent) {
            const JournalEvent& e = ev[s.journal_sent];
            switch (e.kind) {
                case JournalKind::RiskBreach: case JournalKind::KillSwitch: case JournalKind::FeedGap:
                case JournalKind::FeedRecovered: case JournalKind::ParamsChanged: case JournalKind::Rejected: case JournalKind::Overlay: {
                    ipc::Event m{e.ts.ns, s.id, static_cast<std::uint8_t>(e.kind), e.detail, 0, e.id.v, e.price.v, e.qty.v};
                    if (!publish(ipc::MsgType::Event, m)) return;
                    break;
                }
                default: break;
            }
        }
        std::uint32_t flags = 0;
        if (s.rs->operator_enabled()) flags |= ipc::kFlagOperatorOn;
        if (s.rs->in_session()) flags |= ipc::kFlagInSession;
        if (mm.enabled() && !mm.killed() && mm.feed_ok() && mm.caution() < 2) flags |= ipc::kFlagQuoting;
        if (mm.caution() == 1) flags |= ipc::kFlagCaution;
        if (mm.caution() >= 2) flags |= ipc::kFlagEventPause;
        if (mm.killed()) flags |= ipc::kFlagKilled;
        if (mm.feed_ok()) flags |= ipc::kFlagFeedOk;
        if (s.rs->session_over()) flags |= ipc::kFlagSessionOver;
        if (!force && flags == s.last_flags && wall - s.last_snapshot_wall < 100'000'000) return;
        s.last_flags = flags;
        s.last_snapshot_wall = wall;
        const BookTop t = mm.book().top();
        ipc::Snapshot m{};
        m.ts = now_ts;
        m.wall_ns = wall;
        m.sym_id = s.id;
        m.flags = flags;
        m.working = static_cast<std::uint16_t>((mm.bid().working() ? 1 : 0) + (mm.ask().working() ? 1 : 0));
        if (!t.bid.is_none()) { m.bid_px = t.bid.v; m.bid_qty = t.bid_qty.v; }
        if (!t.ask.is_none()) { m.ask_px = t.ask.v; m.ask_qty = t.ask_qty.v; }
        if (mm.bid().working()) { m.our_bid_px = mm.bid().price.v; m.our_bid_qty = mm.bid().leaves.v; }
        if (mm.ask().working()) { m.our_ask_px = mm.ask().price.v; m.our_ask_qty = mm.ask().leaves.v; }
        m.position = mm.position().shares().v;
        m.fair_px = mm.fair().valid ? mm.fair().price : (t.two_sided() ? mid(t) : 0.0);
        m.net_pnl_usd = m.fair_px > 0 ? mm.position().net_pnl_usd(m.fair_px) : 0.0;
        m.fees_usd = mm.position().fees_usd();
        m.orders_sent = mm.orders_sent();
        m.cancels_sent = mm.cancels_sent();
        m.replaces_sent = mm.replaces_sent();
        m.risk_rejects = mm.risk_rejects();
        m.fills = static_cast<std::int64_t>(s.fills_sent);
        m.maker_shares = s.maker_shares;
        m.taker_shares = s.taker_shares;
        (void)publish(ipc::MsgType::Snapshot, m);
    };

    auto ack = [&](std::uint64_t seq, const char* reason) {
        ipc::CommandAck m{};
        m.cmd_seq = seq;
        m.ts = now_ts;
        m.ok = reason == nullptr ? 1 : 0;
        if (reason != nullptr) std::strncpy(m.reason, reason, sizeof m.reason - 1);
        (void)publish(ipc::MsgType::CommandAck, m);
    };

    // Pull everything on every symbol and stay killed. The venue is pumped so the cancels are done on return;
    // on_external in between catches an order that was still in flight when the switch tripped.
    std::uint8_t kill_cause = 0;
    auto explain_kill = [&] {
        if (kill_cause < ipc::kKillWarmLost) return;
        (void)publish(ipc::MsgType::Event, ipc::Event{now_ts, syms.front().id, static_cast<std::uint8_t>(JournalKind::KillSwitch), kill_cause, 0, 0, 0, 0});
    };
    auto kill_all = [&](std::uint8_t cause) {
        const std::int64_t round_trip = cfg.venue.order_latency_ns + cfg.venue.report_latency_ns;
        for (auto& s : syms) {
            s.rs->market_maker().trip_kill_switch(Timestamp{now_ts});
            s.rs->pump(Timestamp{now_ts + round_trip});
            s.rs->on_external(Timestamp{now_ts + round_trip});
            s.rs->pump(Timestamp{now_ts + 2 * round_trip});
        }
        kill_cause = cause;
        for (auto& s : syms) snapshot(s, wall_ns(), true);
    };
    auto check_warm = [&] {
        if (!need_warm) return;
        switch (watchdog.update(ctl.producer_heartbeat(), mono_ns())) {
            case WarmWatchdog::Change::Connected: std::printf("warm path connected\n"); break;
            case WarmWatchdog::Change::Lost:
                kill_all(ipc::kKillWarmLost);
                explain_kill();
                std::printf("WARM PATH LOST: no sign of life for %.0f ms, every quote pulled, killed until a person re-arms\n", warm_timeout_ms);
                break;
            case WarmWatchdog::Change::Back: std::printf("warm path is back; still killed until a person re-arms\n"); break;
            case WarmWatchdog::Change::None: return;
        }
        std::fflush(stdout);
    };
    // A warm path attached (or this engine is new to it): send it the whole session again.
    auto resync = [&] {
        (void)publish(ipc::MsgType::Resync, ipc::Resync{ctl.generation(), now_ts});
        for (auto& s : syms) {
            announce(s);
            s.fills_sent = 0;
            s.position = s.maker_shares = s.taker_shares = 0;
        }
        explain_kill();
    };
    std::int64_t pace_wall0 = 0, pace_ts0 = 0;
    auto repace = [&] { pace_wall0 = wall_ns(); pace_ts0 = now_ts; };

    auto handle_commands = [&] {
        check_warm();
        ctl.read([&](std::uint32_t type, const std::uint8_t* p, std::size_t n) {
            const Timestamp ts{now_ts};
            auto for_sym = [&](std::uint16_t id, auto&& f) {
                for (auto& s : syms) if (id == ipc::kAllSymbols || id == s.id) f(s);
            };
            switch (static_cast<ipc::MsgType>(type)) {
                case ipc::MsgType::CmdEnable: {
                    if (n < sizeof(ipc::CmdEnable)) return;
                    ipc::CmdEnable c;
                    std::memcpy(&c, p, sizeof c);
                    for_sym(c.sym_id, [&](Symbol& s) { s.rs->set_operator_enabled(c.on != 0, ts); persist_operator(s); });
                    ack(c.cmd_seq, nullptr);
                    break;
                }
                case ipc::MsgType::CmdKill:
                case ipc::MsgType::CmdRearm: {
                    if (n < sizeof(ipc::CmdSimple)) return;
                    ipc::CmdSimple c;
                    std::memcpy(&c, p, sizeof c);
                    const bool kill = static_cast<ipc::MsgType>(type) == ipc::MsgType::CmdKill;
                    if (kill) {
                        kill_all(0);
                    } else {
                        if (need_warm && watchdog.state() != WarmWatchdog::State::Up) { ack(c.cmd_seq, "the warm path is not alive"); break; }
                        kill_cause = 0;
                        for (auto& s : syms) s.rs->market_maker().rearm_kill_switch(ts);
                    }
                    ack(c.cmd_seq, nullptr);
                    if (kill) std::printf("KILL SWITCH tripped at exchange time %.3f s\n", static_cast<double>(now_ts) * 1e-9);
                    break;
                }
                case ipc::MsgType::CmdSetParams: {
                    if (n < sizeof(ipc::CmdSetParams)) return;
                    ipc::CmdSetParams c;
                    std::memcpy(&c, p, sizeof c);
                    const char* why = invalid(c.p, syms.front().rs->market_maker().config().risk.lot.v);
                    if (why == nullptr) for_sym(c.sym_id, [&](Symbol& s) { apply(s.rs->market_maker(), c.p, ts); persist_params(s); send_params(s, c.cmd_seq); });
                    ack(c.cmd_seq, why);
                    break;
                }
                case ipc::MsgType::CmdFlatten: {
                    if (n < sizeof(ipc::CmdFlatten)) return;
                    ipc::CmdFlatten c;
                    std::memcpy(&c, p, sizeof c);
                    for_sym(c.sym_id, [&](Symbol& s) { s.rs->set_operator_enabled(false, ts); persist_operator(s); (void)s.rs->market_maker().flatten(ts); });
                    ack(c.cmd_seq, nullptr);
                    break;
                }
                case ipc::MsgType::CmdSetOverlay: {
                    if (n < sizeof(ipc::CmdSetOverlay)) return;
                    ipc::CmdSetOverlay c;
                    std::memcpy(&c, p, sizeof c);
                    if (c.caution > 2 || !(std::fabs(c.bias_ticks) <= 0.5)) { ack(c.cmd_seq, "overlay: caution 0..2, bias within 0.5 ticks"); break; }
                    for_sym(c.sym_id, [&](Symbol& s) {
                        s.rs->market_maker().set_overlay(c.caution, c.bias_ticks, ts);
                        if (journal) journal->add(ejournal::RecType::Overlay, s.id, ejournal::OverlayRec{now_ts, c.bias_ticks, c.caution});
                        s.rs->pump(Timestamp{now_ts + cfg.venue.order_latency_ns + cfg.venue.report_latency_ns});
                    });
                    ack(c.cmd_seq, nullptr);
                    break;
                }
                case ipc::MsgType::CmdSetSpeed: {
                    if (n < sizeof(ipc::CmdSetSpeed)) return;
                    ipc::CmdSetSpeed c;
                    std::memcpy(&c, p, sizeof c);
                    if (c.speed < 0 || c.speed > 100'000) { ack(c.cmd_seq, "speed must be 0..100000"); break; }
                    speed = c.speed;
                    repace();
                    ack(c.cmd_seq, nullptr);
                    break;
                }
                case ipc::MsgType::CmdHello: resync(); break;
                default: break;
            }
            for (auto& s : syms) snapshot(s, wall_ns(), true);
        });
    };

    std::uint64_t processed = 0;
    std::int64_t last_hb = 0;
    const std::uint64_t total_msgs_est = total_bytes / 30;
    bool paced = false;
    auto heartbeat = [&](std::int64_t w, bool done) {
        ipc::Heartbeat hb{now_ts, w, speed, done ? 1.0 : std::min(1.0, static_cast<double>(processed) / static_cast<double>(total_msgs_est)),
                          static_cast<std::int64_t>(processed), syms.front().rs->market_maker().killed() ? 1u : 0u, done ? 1u : 0u};
        (void)publish(ipc::MsgType::Heartbeat, hb);
        if (journal) { journal->add(ejournal::RecType::Progress, 0, ejournal::ProgressRec{now_ts, processed}); journal->flush(); }
        last_hb = w;
    };
    // Next message across symbols, by exchange time.
    auto next_symbol = [&] {
        Symbol* next = nullptr;
        for (auto& s : syms) if (!s.done() && (next == nullptr || s.next_ts() < next->next_ts())) next = &s;
        return next;
    };

    // ---- start up ------------------------------------------------------------------------------------
    // Commands written while no engine was running are refused, never executed late. Except a kill.
    bool killed_while_down = false;
    if (ctl_old)
        ctl.read([&](std::uint32_t type, const std::uint8_t* p, std::size_t n) {
            const auto t = static_cast<ipc::MsgType>(type);
            if (t == ipc::MsgType::CmdHello || n < sizeof(std::uint64_t)) return;
            std::uint64_t seq = 0;
            std::memcpy(&seq, p, sizeof seq);
            if (t == ipc::MsgType::CmdKill) { killed_while_down = true; ack(seq, nullptr); }
            else ack(seq, "sent while the engine was down");
        });
    if (recovering) {
        // The tape is replayed up to the last journalled moment with the kill switch tripped: that rebuilds the
        // market's book and the volatility estimate and sends nothing. Then our own books are put in place.
        for (auto& s : syms) s.rs->market_maker().trip_kill_switch(Timestamp{0});
        while (Symbol* next = next_symbol()) {
            if (next->next_ts() > rec.last_ts || g_stop != 0) break;
            next->step();
            ++processed;
        }
        now_ts = rec.last_ts;
        std::ofstream report(run / "recovery.json");
        report << "{\"last_ts\":" << rec.last_ts << ",\"records\":" << rec.records << ",\"torn_bytes\":" << rec.torn_bytes
               << ",\"messages_replayed\":" << processed << ",\"symbols\":{";
        for (auto& s : syms) {
            const auto& r = rec.symbols[s.id];
            Position p;
            for (const auto& f : r.fills) {
                const Side side = f.buy ? Side::Buy : Side::Sell;
                p.on_fill(side, Price{f.price}, Qty{f.qty}, f.fee_e4);
                FillRecord fr{};
                fr.ts = Timestamp{f.ts}; fr.side = side; fr.price = Price{f.price}; fr.qty = Qty{f.qty}; fr.taker = f.taker;
                s.fills.push_back(fr);
            }
            s.fills_high = s.fills.size();
            s.journal_position = r.position;
            auto& mm = s.rs->market_maker();
            mm.restore(p, r.last_id);
            if (r.has_params) apply(mm, r.params, Timestamp{now_ts});
            s.rs->set_operator_enabled(r.operator_on, Timestamp{now_ts});
            mm.set_overlay(static_cast<int>(r.overlay), r.bias, Timestamp{now_ts});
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
                journal->add(ejournal::RecType::Order, s.id, ejournal::OrderRec{now_ts, o.price, o.leaves, 0, r.position, id,
                             static_cast<std::uint8_t>(JournalKind::Cancelled), static_cast<std::uint8_t>(o.buy ? 0 : 1), 9, {}});
            }
            report << "]}";
            std::printf("RECOVERED %-5s position %lld, %zu fills, %zu orders treated as cancelled\n", s.name.c_str(),
                        static_cast<long long>(r.position), r.fills.size(), r.open.size());
        }
        report << "}}\n";
        journal->flush();
        kill_cause = ipc::kKillRecovered;
        std::printf("recovered to exchange time %.3f s; killed until a person re-arms\n", static_cast<double>(now_ts) * 1e-9);
    } else {
        for (auto& s : syms) persist_params(s);
        if (killed_while_down) kill_all(0);
    }
    if (journal) journal->flush();
    tel.bump_generation();
    ctl.bump_generation();  // a warm path that is already running says hello again
    for (auto& s : syms) announce(s);
    explain_kill();
    if (need_warm) {
        std::printf("waiting for the warm path (--no-warm 1 to run without it)\n");
        std::fflush(stdout);
        while (g_stop == 0 && watchdog.state() == WarmWatchdog::State::Waiting) {
            handle_commands();
            if (wall_ns() - last_hb > 250'000'000) heartbeat(wall_ns(), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    while (g_stop == 0) {
        Symbol* next = next_symbol();
        if (next == nullptr) break;
        const std::int64_t ts = next->next_ts();
        if (!paced && ts >= start_ns) { paced = true; now_ts = std::max(now_ts, ts); repace(); }
        if (paced && speed > 0) {
            for (;;) {  // wait for the wall clock, serving commands meanwhile
                const std::int64_t due = pace_wall0 + static_cast<std::int64_t>(static_cast<double>(ts - pace_ts0) / speed);
                const std::int64_t w = wall_ns();
                if (w >= due || g_stop != 0) break;
                handle_commands();
                if (w - last_hb > 250'000'000) break;  // keep telemetry flowing in quiet periods
                if (due - w > 2'000'000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (speed > 0 && wall_ns() < pace_wall0 + static_cast<std::int64_t>(static_cast<double>(ts - pace_ts0) / speed)) {
                // only here for a heartbeat: publish and loop without consuming the message
                const std::int64_t w = wall_ns();
                for (auto& s : syms) snapshot(s, w, false);
                heartbeat(w, false);
                continue;
            }
        }
        now_ts = std::max(now_ts, ts);
        next->step();
        persist(*next);
        ++processed;
        if ((processed & 63) == 0 || paced) {
            handle_commands();
            const std::int64_t w = wall_ns();
            if (paced || (processed & 0xFFFF) == 0) {
                for (auto& s : syms) { s.rs->pump(Timestamp{now_ts}); snapshot(s, w, false); }
            }
            if (w - last_hb > 250'000'000) heartbeat(w, false);
        }
    }

    // End of the day (or Ctrl+C): settle, final snapshots, then keep answering until stopped.
    for (auto& s : syms) {
        const auto r = s.rs->finish(Timestamp{16 * 3600 * kNsPerSec});
        for (; s.log_taken < r.fill_log.size(); ++s.log_taken) s.fills.push_back(r.fill_log[s.log_taken]);
        snapshot(s, wall_ns(), true);
        std::int64_t maker = 0;
        for (const auto& f : s.fills) maker += f.taker ? 0 : f.qty.v;
        std::printf("%-5s net $%9.2f  fills %6zu  maker %8lld sh  max |pos| %5lld\n", s.name.c_str(), r.net_pnl_usd,
                    s.fills.size(), static_cast<long long>(maker), static_cast<long long>(r.max_abs_position));
    }
    std::fflush(stdout);
    while (g_stop == 0 && !exit_when_done) {
        handle_commands();
        heartbeat(wall_ns(), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    for (auto& s : syms) persist(s);
    if (journal) { journal->add(ejournal::RecType::End, 0, now_ts); journal->flush(); }
    if (tel.dropped() > 0) std::printf("telemetry writes refused (warm path not reading): %llu\n", static_cast<unsigned long long>(tel.dropped()));
    return 0;
}
