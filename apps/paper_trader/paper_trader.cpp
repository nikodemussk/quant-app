// paper_trader: the market maker on a live-style feed, trading against the simulated venue only.
//
//   paper_trader --listen 127.0.0.1:18160 --rewinder 127.0.0.1:18161 --symbols SYNTH --out results/paper
//                [--source 127.0.0.1] [--session SESSION010] [--silence-ms 2000] [--latency-us 50]
//                [--allow-hosts 10.1.2.3,...] [--idle-exit-s 30]
//
// MoldUDP64 datagrams -> gap detection and re-request -> ITCH decoder -> market maker -> simulated venue.
// There is no order-entry code in this program: it cannot send an order anywhere.
//
// Quotes are pulled while the feed has a hole, when it goes silent (no packet, not even a heartbeat, for
// --silence-ms of wall time), and for good if a hole cannot be filled. UDP has no authentication, so datagrams
// from any address but --source are dropped, and the session id can be pinned with --session.
//
// --pull-on-gap 0 keeps quoting through holes. It exists to measure what pulling costs (docs/CONNECTIVITY.md);
// it is safe only because the venue is simulated.
// Exit codes: 0 finished clean, 4 finished or stopped with an unfilled hole, 5 no feed.
#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <poll.h>
#include <sstream>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/moldudp64/moldudp64.hpp"
#include "adapters/inbound/udp_feed/udp_rewinder.hpp"
#include "apps/backtest/replay.hpp"
#include "platform/net_socket.hpp"

using namespace qa;
namespace fs = std::filesystem;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

std::int64_t mono_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr std::int64_t kDayNs = 24 * 3600 * kNsPerSec;

struct Sym {
    std::string name;
    std::unique_ptr<ReplaySession> rs;
    std::unique_ptr<itch::EventSource<ReplaySession>> src;
    bool listed{false};
};

// Routes messages to the symbols and owns the one rule that matters: quote only on a feed we trust.
class Desk {
public:
    Desk(const std::vector<std::string>& names, const BacktestConfig& cfg, bool pull_on_gap)
        : cfg_(cfg), pull_on_gap_(pull_on_gap), by_locate_(65'536, -1) {
        for (const auto& n : names) {
            Sym s;
            s.name = n;
            s.rs = std::make_unique<ReplaySession>(cfg);
            s.src = std::make_unique<itch::EventSource<ReplaySession>>(*s.rs, 1 << 17);
            syms_.push_back(std::move(s));
        }
    }

    // ---- mold::Session handler ------------------------------------------------------------
    void on_message(const std::uint8_t* m, std::size_t len, Timestamp) {
        if (len < 11) { ++bad_; return; }
        const auto ts = static_cast<std::int64_t>(itch::be48(m + 5));
        if (ts >= kDayNs) { ++bad_; return; }  // not a time of day
        last_ts_ = ts;
        const std::uint16_t loc = itch::be16(m + 1);
        if (m[0] == 'R' && len >= itch::kLenStockDirectory) {
            std::string n(reinterpret_cast<const char*>(m + 11), 8);
            n.erase(n.find_last_not_of(' ') + 1);
            for (std::size_t i = 0; i < syms_.size(); ++i)
                if (syms_[i].name == n) { by_locate_[loc] = static_cast<std::int16_t>(i); syms_[i].listed = true; }
        }
        const std::int16_t i = loc == 0 ? std::int16_t{-1} : by_locate_[loc];
        if (i < 0) return;
        Sym& s = syms_[static_cast<std::size_t>(i)];
        if (!s.src->on_message(m, len)) ++bad_;
        if (pulled_) keep_pulled(s, Timestamp{std::max(ts, pulled_ts_)});
    }
    void on_gap(std::uint64_t, std::uint64_t, Timestamp) { gap_ = true; update(detect_ts_); }
    void on_recovered(Timestamp) { gap_ = false; update(last_ts_); }
    void on_unrecoverable(Timestamp) { lost_ = true; update(last_ts_); }

    // ---- driven by the loop ------------------------------------------------------------------
    // Exchange time at which a hole would be noticed: the stamp of the message that revealed it.
    void set_detect_ts(std::int64_t ts) noexcept { detect_ts_ = std::max(ts, last_ts_); seen_ts_ = std::max(seen_ts_, detect_ts_); }
    void set_silent(bool silent, std::int64_t silent_for_ns) {
        if (silent == silent_) return;
        silent_ = silent;
        const std::int64_t at = last_ts_ + (silent ? silent_for_ns : 0);
        if (silent) ++silences_;
        update(at);
        // Nothing else will move the simulated venue's clock during a silence, so let the cancels land now.
        const std::int64_t rtt = cfg_.venue.order_latency_ns + cfg_.venue.report_latency_ns;
        if (silent) for (auto& s : syms_) {
            s.rs->pump(Timestamp{at + rtt});             // cancels of working quotes, and acks of orders still on their way
            keep_pulled(s, Timestamp{at + rtt});         // ... which then need a cancel of their own
            s.rs->pump(Timestamp{at + 2 * rtt});
        }
        if (silent) working_after_silence_ = std::max(working_after_silence_, working());
    }
    [[nodiscard]] int working() const {
        int n = 0;
        for (const auto& s : syms_) {
            const auto& mm = s.rs->market_maker();
            for (const Order* o : {&mm.bid(), &mm.ask(), &mm.bid2(), &mm.ask2()}) n += o->working() ? 1 : 0;
        }
        return n;
    }
    [[nodiscard]] std::vector<Sym>& symbols() noexcept { return syms_; }
    [[nodiscard]] std::int64_t last_ts() const noexcept { return last_ts_; }
    [[nodiscard]] bool lost() const noexcept { return lost_; }
    [[nodiscard]] std::uint64_t bad() const noexcept { return bad_; }
    [[nodiscard]] std::uint64_t silences() const noexcept { return silences_; }
    [[nodiscard]] int working_after_silence() const noexcept { return working_after_silence_; }
    [[nodiscard]] double pulled_s() const noexcept {
        return static_cast<double>(pulled_total_ + (pulled_ ? std::max<std::int64_t>(0, seen_ts_ - pulled_ts_) : 0)) * 1e-9;
    }

private:
    void update(std::int64_t ts) {
        const bool pull = (gap_ && pull_on_gap_) || silent_ || lost_;
        if (pull == pulled_) return;
        pulled_ = pull;
        if (pull) pulled_ts_ = ts;
        else pulled_total_ += std::max<std::int64_t>(0, std::max(ts, seen_ts_) - pulled_ts_);
        for (auto& s : syms_) s.rs->market_maker().on_feed_state(!pull, Timestamp{ts});
    }
    // An order that was still on its way when the feed broke is acknowledged later and would then rest: the
    // market maker only cancels what is already working. Sweep until nothing is.
    static void keep_pulled(Sym& s, Timestamp ts) {
        auto& mm = s.rs->market_maker();
        if (!(mm.bid().working() || mm.ask().working() || mm.bid2().working() || mm.ask2().working())) return;
        const bool on = mm.enabled();
        mm.enable(false, ts);  // cancels every working quote
        if (on) mm.enable(true, ts);  // the feed state still blocks quoting
    }

    BacktestConfig cfg_;
    bool pull_on_gap_;
    std::vector<std::int16_t> by_locate_;
    std::vector<Sym> syms_;
    bool gap_{false}, silent_{false}, lost_{false}, pulled_{false};
    std::int64_t last_ts_{0}, detect_ts_{0}, seen_ts_{0}, pulled_ts_{0}, pulled_total_{0};
    std::uint64_t bad_{0}, silences_{0};
    int working_after_silence_{0};
};

// The same rows as backtest's <SYM>_fills.csv, so the two can be compared byte for byte.
void write_fills(const fs::path& out, const std::string& sym, const BacktestResult& r) {
    static const char* kReason[] = {"queue", "through", "hidden_through", "crossing_submit", "took"};
    std::FILE* f = std::fopen((out / (sym + "_fills.csv")).string().c_str(), "w");
    if (f == nullptr) return;
    std::fprintf(f, "time_s,side,price_usd,qty,liquidity,reason,imbalance_before,ticks_from_touch,level_others,queue_ahead,spread_ticks,alpha_ticks\n");
    for (const auto& x : r.fill_log)
        std::fprintf(f, "%.9f,%s,%.4f,%lld,%s,%s,%.3f,%d,%.0f,%.0f,%d,%.3f\n", x.ts.seconds(), x.side == Side::Buy ? "B" : "S",
                     x.price.dollars(), (long long)x.qty.v, x.taker ? "take" : "make", kReason[x.reason < 5 ? x.reason : 0],
                     static_cast<double>(x.imbalance_before), static_cast<int>(x.ticks_from_touch), static_cast<double>(x.level_others),
                     static_cast<double>(x.queue_ahead), static_cast<int>(x.spread_ticks), static_cast<double>(x.alpha_ticks));
    std::fclose(f);
}

int run(std::map<std::string, std::string>& a) {
    auto get = [&](const char* k, const char* d) { return a.count(k) ? a[k] : std::string(d); };
    const net::Policy policy = net::Policy::from_list(get("--allow-hosts", ""));
    const net::Endpoint listen = net::parse_endpoint(get("--listen", "127.0.0.1:18160"));
    const net::Endpoint source{net::parse_ip(get("--source", "127.0.0.1")), 0};
    policy.require(source);
    std::vector<std::string> names;
    {
        std::stringstream ss(get("--symbols", "SYNTH"));
        for (std::string t; std::getline(ss, t, ',');) {
            if (t.empty() || t.size() > 8 || t.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.") != std::string::npos)
                throw std::runtime_error("bad symbol (A-Z, 0-9 and '.', at most 8)");
            names.push_back(t);
        }
    }
    if (names.empty() || names.size() > 64) throw std::runtime_error("give 1..64 symbols");
    const std::string pinned = get("--session", "");
    if (pinned.size() > 10) throw std::runtime_error("--session has at most 10 characters");
    const std::int64_t silence_ns = std::stoll(get("--silence-ms", "2000")) * 1'000'000;
    const std::int64_t idle_exit_ns = std::stoll(get("--idle-exit-s", "30")) * kNsPerSec;

    BacktestConfig cfg;
    cfg.venue.order_latency_ns = static_cast<std::int64_t>(std::stod(get("--latency-us", "50")) * 1e3);
    // The backtester's own defaults for these two, so results are comparable.
    cfg.mm.risk.max_position = cfg.mm.quote.max_position;
    cfg.mm.risk.max_order_qty = Qty{std::max<std::int64_t>(cfg.mm.quote.max_position.v, 500)};
    // Orders in flight are cancelled whenever quoting stops, and a killed desk sends nothing on a schedule. Off only in
    // the measuring mode that keeps quoting through gaps, which must reproduce the backtest order for order.
    const bool pull_on_gap = get("--pull-on-gap", "1") != "0";
    cfg.mm.strict_pull = pull_on_gap;
    cfg.session.flatten_when_killed = !pull_on_gap;
    Desk desk(names, cfg, pull_on_gap);

    net::Fd sock = net::udp_bind(listen, policy);
    mold::UdpRewinder rewinder(net::udp_connect(net::parse_endpoint(get("--rewinder", "127.0.0.1:18161")), policy), {});
    mold::Session<Desk, mold::UdpRewinder> session(desk, rewinder);
    std::array<std::uint8_t, 10> pin{};
    pin.fill(' ');
    for (std::size_t i = 0; i < pin.size() && i < pinned.size(); ++i) pin[i] = static_cast<std::uint8_t>(pinned[i]);

    std::printf("paper_trader: listening on port %u, %zu symbol(s), orders go to the simulated venue only\n",
                static_cast<unsigned>(net::local_port(sock.get())), names.size());
    std::fflush(stdout);

    std::array<std::uint8_t, 65'536> buf;
    std::uint64_t foreign_source = 0, wrong_session = 0, end_seq = 0;
    std::int64_t last_packet = 0;
    const std::int64_t t0 = mono_ns();
    bool no_feed = false;
    while (g_stop == 0) {
        pollfd pf[2] = {{sock.get(), POLLIN, 0}, {rewinder.fd(), POLLIN, 0}};
        (void)::poll(pf, 2, 5);
        for (int i = 0; i < 256; ++i) {
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t got = ::recvfrom(sock.get(), buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (got < 0) break;
            const auto n = static_cast<std::size_t>(got);
            if (ntohl(from.sin_addr.s_addr) != source.ip) { ++foreign_source; continue; }
            if (n < mold::kHeader) { session.on_packet(buf.data(), n, Timestamp{mono_ns()}); continue; }  // counted as malformed
            if (!pinned.empty() && !std::equal(pin.begin(), pin.end(), buf.begin())) { ++wrong_session; continue; }
            const std::uint64_t before = session.stats().malformed + session.stats().foreign_session;
            const std::uint16_t count = itch::be16(buf.data() + 18);
            std::int64_t ts = 0;
            if (count != 0 && count != mold::kEndOfSession && n >= mold::kHeader + 2 + 11)
                ts = static_cast<std::int64_t>(itch::be48(buf.data() + mold::kHeader + 2 + 5));
            desk.set_detect_ts(ts < kDayNs ? ts : 0);
            session.on_packet(buf.data(), n, Timestamp{mono_ns()});
            rewinder.set_session(session.session_id());  // requests go out in step(), so this is in time
            if (session.stats().malformed + session.stats().foreign_session != before) continue;  // not a sign of life
            last_packet = mono_ns();
            desk.set_silent(false, 0);
            if (count == mold::kEndOfSession) end_seq = itch::be64(buf.data() + 10);
        }
        const std::int64_t now = mono_ns();
        rewinder.step(now);
        session.poll(Timestamp{now});
        if (end_seq != 0 && ((session.healthy() && session.next_expected() >= end_seq) || desk.lost())) break;
        if (last_packet != 0 && now - last_packet > silence_ns) desk.set_silent(true, now - last_packet);
        if (now - (last_packet != 0 ? last_packet : t0) > idle_exit_ns) { no_feed = true; break; }
    }

    const fs::path out = get("--out", "results/paper");
    fs::create_directories(out);
    for (auto& s : desk.symbols()) {
        if (!s.listed) { std::printf("%-8s not seen in the feed's directory\n", s.name.c_str()); continue; }
        const int working = desk.working();
        const auto& mm = s.rs->market_maker();
        const bool killed = mm.killed();
        const BacktestResult r = s.rs->finish(Timestamp{desk.last_ts() + kNsPerSec});
        write_fills(out, s.name, r);
        if (std::FILE* f = std::fopen((out / (s.name + "_summary.json")).string().c_str(), "w")) {
            std::fprintf(f, "{\"symbol\": \"%s\", \"net_pnl_usd\": %.2f, \"fees_usd\": %.2f, \"fills\": %lld, \"final_position\": %lld, "
                            "\"orders\": %lld, \"cancels\": %lld, \"kill_switch\": %s}\n",
                         s.name.c_str(), r.net_pnl_usd, r.fees_usd, (long long)r.fills, (long long)r.final_position, (long long)r.orders,
                         (long long)r.cancels, killed ? "true" : "false");
            std::fclose(f);
        }
        std::printf("%-8s net $%.2f  fills %lld  position %lld  working at the end %d%s\n", s.name.c_str(), r.net_pnl_usd,
                    (long long)r.fills, (long long)r.final_position, working, killed ? "  KILLED" : "");
    }
    const auto& st = session.stats();
    std::printf("feed: packets %llu messages %llu duplicates %llu gaps %llu recovered %llu heartbeats %llu malformed %llu "
                "foreign_session %llu wrong_session %llu foreign_source %llu held_dropped %llu bad_messages %llu\n",
                (unsigned long long)st.packets, (unsigned long long)st.messages, (unsigned long long)st.duplicates, (unsigned long long)st.gaps,
                (unsigned long long)st.recovered, (unsigned long long)st.heartbeats, (unsigned long long)st.malformed,
                (unsigned long long)st.foreign_session, (unsigned long long)wrong_session, (unsigned long long)foreign_source,
                (unsigned long long)st.held_dropped, (unsigned long long)desk.bad());
    std::printf("quotes pulled %.3f s of exchange time; silences %llu (working orders after pulling: %d)\n", desk.pulled_s(),
                (unsigned long long)desk.silences(), desk.working_after_silence());
    if (desk.lost()) std::printf("FEED LOST: a hole could not be filled, so the book is unknown. Quoting stopped; positions above are NOT flattened and need a person.\n");
    if (no_feed) { std::printf("stopped: no feed\n"); return 5; }
    return session.healthy() && !desk.lost() ? 0 : 4;
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::map<std::string, std::string> a;
    static const char* kKnown[] = {"--listen", "--rewinder", "--symbols", "--out", "--source", "--session", "--silence-ms",
                                   "--latency-us", "--allow-hosts", "--idle-exit-s", "--pull-on-gap"};
    for (int i = 1; i < argc; i += 2) {
        bool ok = i + 1 < argc;
        bool known = false;
        for (const char* k : kKnown) known = known || std::string(k) == argv[i];
        if (!ok || !known) { std::fprintf(stderr, "unknown or incomplete option %s\n", argv[i]); return 1; }
        a[argv[i]] = argv[i + 1];
    }
    try {
        return run(a);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "paper_trader: %s\n", e.what());
        return 1;
    }
}
