// mm_engine: the hot-path process for running on this PC. Replays a recorded Nasdaq day for several
// symbols at a chosen speed through the full stack (ITCH decoder -> market maker -> simulated venue),
// publishes telemetry to the warm path and obeys its commands, both over shared-memory rings.
//
//   mm_engine --root data/itch/subsets/20190130 --symbols INTC,CSCO,AMD,QQQ [--run-dir run] [--speed 60]
//             [--start-at 09:25] [--latency-us 50] [--exit-when-done 1]
//
// --speed      exchange seconds per wall second (0 = as fast as possible); messages before --start-at are
//              replayed at full speed, so a session starts warm.
// --run-dir    where telemetry.ring (engine -> warm) and control.ring (warm -> engine) live. The engine
//              creates both; start it before the warm path.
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
#include "apps/backtest/replay.hpp"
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

struct Symbol {
    std::string name;
    std::uint16_t id{0};
    std::vector<std::uint8_t> data;
    std::size_t pos{0};
    std::unique_ptr<ReplaySession> rs;
    std::unique_ptr<itch::EventSource<ReplaySession>> src;
    std::size_t fills_sent{0}, journal_sent{0};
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
    ShmRing tel((run / "telemetry.ring").string(), 1 << 24, true);
    ShmRing ctl((run / "control.ring").string(), 1 << 20, true);
    std::printf("mm_engine: %zu symbols from %s, rings in %s, speed %.0fx from %s\n", syms.size(), root.string().c_str(),
                run.string().c_str(), speed, start_at.c_str());
    std::fflush(stdout);

    auto publish = [&](ipc::MsgType t, const auto& m) { (void)tel.try_write(static_cast<std::uint32_t>(t), &m, sizeof m, wall_ns()); };
    std::int64_t now_ts = 0;  // exchange time reached by the replay
    auto send_params = [&](const Symbol& s, std::uint64_t seq) {
        ipc::Params p{};
        p.ts = now_ts;
        p.cmd_seq = seq;
        p.sym_id = s.id;
        p.p = to_block(s.rs->market_maker().config());
        publish(ipc::MsgType::Params, p);
    };
    for (const auto& s : syms) {
        ipc::SymbolInfo si{};
        si.sym_id = s.id;
        std::memset(si.symbol, ' ', 8);
        std::memcpy(si.symbol, s.name.data(), std::min<std::size_t>(8, s.name.size()));
        si.tick = s.rs->market_maker().config().tick.v;
        si.lot = s.rs->market_maker().config().risk.lot.v;
        publish(ipc::MsgType::SymbolInfo, si);
        send_params(s, 0);
    }

    auto snapshot = [&](Symbol& s, std::int64_t wall, bool force) {
        auto& mm = s.rs->market_maker();
        // Fills and notable journal events first, so a snapshot never shows a position its fills haven't explained.
        const auto& fl = s.rs->fill_log();
        for (; s.fills_sent < fl.size(); ++s.fills_sent) {
            const FillRecord& f = fl[s.fills_sent];
            s.position += f.side == Side::Buy ? f.qty.v : -f.qty.v;
            (f.taker ? s.taker_shares : s.maker_shares) += f.qty.v;
            ipc::Fill m{f.ts.ns, s.id, static_cast<std::uint8_t>(f.side == Side::Buy ? 0 : 1), static_cast<std::uint8_t>(f.taker ? 1 : 0), 0, 0,
                        f.price.v, f.qty.v, s.position};
            publish(ipc::MsgType::Fill, m);
        }
        const auto& ev = s.rs->journal().events();
        for (; s.journal_sent < ev.size(); ++s.journal_sent) {
            const JournalEvent& e = ev[s.journal_sent];
            switch (e.kind) {
                case JournalKind::RiskBreach: case JournalKind::KillSwitch: case JournalKind::FeedGap:
                case JournalKind::FeedRecovered: case JournalKind::ParamsChanged: case JournalKind::Rejected: case JournalKind::Overlay: {
                    ipc::Event m{e.ts.ns, s.id, static_cast<std::uint8_t>(e.kind), e.detail, 0, e.id.v, e.price.v, e.qty.v};
                    publish(ipc::MsgType::Event, m);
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
        publish(ipc::MsgType::Snapshot, m);
    };

    auto ack = [&](std::uint64_t seq, const char* reason) {
        ipc::CommandAck m{};
        m.cmd_seq = seq;
        m.ts = now_ts;
        m.ok = reason == nullptr ? 1 : 0;
        if (reason != nullptr) std::strncpy(m.reason, reason, sizeof m.reason - 1);
        publish(ipc::MsgType::CommandAck, m);
    };
    std::int64_t pace_wall0 = 0, pace_ts0 = 0;
    auto repace = [&] { pace_wall0 = wall_ns(); pace_ts0 = now_ts; };

    auto handle_commands = [&] {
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
                    for_sym(c.sym_id, [&](Symbol& s) { s.rs->set_operator_enabled(c.on != 0, ts); });
                    ack(c.cmd_seq, nullptr);
                    break;
                }
                case ipc::MsgType::CmdKill:
                case ipc::MsgType::CmdRearm: {
                    if (n < sizeof(ipc::CmdSimple)) return;
                    ipc::CmdSimple c;
                    std::memcpy(&c, p, sizeof c);
                    const bool kill = static_cast<ipc::MsgType>(type) == ipc::MsgType::CmdKill;
                    for (auto& s : syms) {
                        if (kill) s.rs->market_maker().trip_kill_switch(ts);
                        else s.rs->market_maker().rearm_kill_switch(ts);
                        // Deliver the cancel acks now, so the next snapshot shows what is still working.
                        s.rs->pump(Timestamp{now_ts + cfg.venue.order_latency_ns + cfg.venue.report_latency_ns});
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
                    if (why == nullptr) for_sym(c.sym_id, [&](Symbol& s) { apply(s.rs->market_maker(), c.p, ts); send_params(s, c.cmd_seq); });
                    ack(c.cmd_seq, why);
                    break;
                }
                case ipc::MsgType::CmdFlatten: {
                    if (n < sizeof(ipc::CmdFlatten)) return;
                    ipc::CmdFlatten c;
                    std::memcpy(&c, p, sizeof c);
                    for_sym(c.sym_id, [&](Symbol& s) { s.rs->set_operator_enabled(false, ts); (void)s.rs->market_maker().flatten(ts); });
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
                default: break;
            }
            for (auto& s : syms) snapshot(s, wall_ns(), true);
        });
    };

    std::uint64_t processed = 0;
    std::int64_t last_hb = 0;
    const std::uint64_t total_msgs_est = total_bytes / 30;
    bool paced = false;
    while (g_stop == 0) {
        // Next message across symbols, by exchange time.
        Symbol* next = nullptr;
        for (auto& s : syms) if (!s.done() && (next == nullptr || s.next_ts() < next->next_ts())) next = &s;
        if (next == nullptr) break;
        const std::int64_t ts = next->next_ts();
        if (!paced && ts >= start_ns) { paced = true; now_ts = ts; repace(); }
        if (paced && speed > 0) {
            for (;;) {  // wait for the wall clock, serving commands meanwhile
                const std::int64_t due = pace_wall0 + static_cast<std::int64_t>(static_cast<double>(ts - pace_ts0) / speed);
                const std::int64_t w = wall_ns();
                if (w >= due || g_stop != 0) break;
                handle_commands();
                if (w - last_hb > 250'000'000) break;  // keep telemetry flowing in quiet periods
                if (due - w > 2'000'000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (wall_ns() < pace_wall0 + static_cast<std::int64_t>(static_cast<double>(ts - pace_ts0) / speed)) {
                // only here for a heartbeat: publish and loop without consuming the message
                const std::int64_t w = wall_ns();
                for (auto& s : syms) snapshot(s, w, false);
                ipc::Heartbeat hb{now_ts, w, speed, std::min(1.0, static_cast<double>(processed) / static_cast<double>(total_msgs_est)),
                                  static_cast<std::int64_t>(processed), syms.front().rs->market_maker().killed() ? 1u : 0u, 0};
                publish(ipc::MsgType::Heartbeat, hb);
                last_hb = w;
                continue;
            }
        }
        now_ts = std::max(now_ts, ts);
        next->step();
        ++processed;
        if ((processed & 63) == 0 || paced) {
            handle_commands();
            const std::int64_t w = wall_ns();
            if (paced || (processed & 0xFFFF) == 0) {
                for (auto& s : syms) { s.rs->pump(Timestamp{now_ts}); snapshot(s, w, false); }
            }
            if (w - last_hb > 250'000'000) {
                ipc::Heartbeat hb{now_ts, w, speed, std::min(1.0, static_cast<double>(processed) / static_cast<double>(total_msgs_est)),
                                  static_cast<std::int64_t>(processed), syms.front().rs->market_maker().killed() ? 1u : 0u, 0};
                publish(ipc::MsgType::Heartbeat, hb);
                last_hb = w;
            }
        }
    }

    // End of the day (or Ctrl+C): settle, final snapshots, then keep answering until stopped.
    for (auto& s : syms) {
        const auto r = s.rs->finish(Timestamp{16 * 3600 * kNsPerSec});
        snapshot(s, wall_ns(), true);
        std::printf("%-5s net $%9.2f  fills %6lld  maker %8lld sh  max |pos| %5lld\n", s.name.c_str(), r.net_pnl_usd,
                    static_cast<long long>(r.fills), static_cast<long long>(r.maker_shares), static_cast<long long>(r.max_abs_position));
    }
    std::fflush(stdout);
    while (g_stop == 0 && !exit_when_done) {
        handle_commands();
        const std::int64_t w = wall_ns();
        ipc::Heartbeat hb{now_ts, w, speed, 1.0, static_cast<std::int64_t>(processed), syms.front().rs->market_maker().killed() ? 1u : 0u, 1};
        publish(ipc::MsgType::Heartbeat, hb);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (tel.dropped() > 0) std::printf("telemetry records dropped (warm path not reading): %llu\n", static_cast<unsigned long long>(tel.dropped()));
    return 0;
}
