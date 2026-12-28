// A mock OUCH 4.2 / SoupBinTCP exchange for tests, on loopback only, with fault injection.
//
// It is written against the protocol, not against our client: it keeps its own orders, position and cash, which
// tests compare with the client's. Single-threaded and stepped by its owner with an explicit clock.
// Fills are random; there is no matching. Nothing here is a model of a market.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "adapters/outbound/ouch/ouch42_messages.hpp"
#include "adapters/outbound/soupbintcp/soupbintcp.hpp"
#include "platform/net_socket.hpp"

namespace qa::mock {

struct Faults {  // probabilities per step or per message
    double drop_before_read{0};    // connection dies with client messages unread: they never arrive
    double drop_after_process{0};  // messages were acted on, the answers are lost with the connection
    double drop_mid_packet{0};     // half a packet is written, then the connection dies
    double malformed{0};           // a damaged packet instead of the next good one
    double repeat_execution{0};    // an execution published twice under the same match number
    double go_silent{0};           // stops talking without closing (half-open connection)
    double refuse_order{0};        // Rejected
    double fill{0};                // per open order and step
    double unsolicited_cancel{0};
    int max_delay_steps{0};        // answers held back this many steps
    bool replay_from_earlier{false};  // resume a few messages before the point asked for
    bool cancel_on_disconnect{true};
};

struct ExchangeStats {
    std::uint64_t logins{0}, refused_logins{0}, drops{0}, malformed_sent{0}, repeats{0}, accepted{0}, rejected{0}, replaced{0}, canceled{0},
        executions{0}, partial_fills{0}, duplicate_tokens{0}, silences{0}, bad_client_packets{0};
};

class MockExchange {
public:
    struct Open { Side side; Price price; Qty leaves, executed; };

    MockExchange(std::uint16_t port, Credentials cred, std::uint64_t seed, std::int64_t heartbeat_ns = kNsPerSec)
        : listen_(net::tcp_listen(net::Endpoint{0x7F000001U, port}, {})), cred_(std::move(cred)), rng_(seed), heartbeat_ns_(heartbeat_ns) {}

    Faults faults;

    [[nodiscard]] std::uint16_t port() const { return net::local_port(listen_.get()); }
    [[nodiscard]] const std::map<std::uint64_t, Open>& open() const noexcept { return open_; }
    [[nodiscard]] std::int64_t position() const noexcept { return position_; }
    [[nodiscard]] std::int64_t cash_e4() const noexcept { return cash_; }
    [[nodiscard]] const ExchangeStats& stats() const noexcept { return st_; }
    [[nodiscard]] bool connected() const noexcept { return static_cast<bool>(conn_); }
    [[nodiscard]] bool all_delivered() const noexcept { return logged_in_ && sent_ == log_.size() && out_.empty(); }
    void drop() { if (conn_) { ++st_.drops; close(); } }

    void step(std::int64_t now) {
        now_ = now;
        ++step_;
        accept_new();
        if (conn_ && logged_in_) {
            if (chance(faults.drop_before_read)) drop();
            else if (!silent_ && chance(faults.go_silent)) { silent_ = true; ++st_.silences; }
        }
        if (conn_ && !silent_) read();
        for (auto it = open_.begin(); it != open_.end();) {  // the market
            const std::uint64_t t = it->first;
            ++it;
            if (chance(faults.fill)) execute(t);
            else if (chance(faults.unsolicited_cancel)) cancel(t, Qty{0}, 'S');
        }
        if (conn_ && logged_in_ && chance(faults.drop_after_process)) drop();
        if (conn_ && !silent_) write();
    }

private:
    bool chance(double p) { return p > 0 && std::uniform_real_distribution<double>(0, 1)(rng_) < p; }

    void accept_new() {
        net::Fd c(::accept4(listen_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        if (!c) return;
        if (conn_) close();  // one session per user: a new login replaces a dead connection
        conn_ = std::move(c);
        const int one = 1;
        (void)::setsockopt(conn_.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        framer_.reset();
        out_.clear();
        silent_ = logged_in_ = false;
        last_tx_ = last_rx_ = now_;
    }
    void close() {
        conn_.reset();
        out_.clear();
        const bool was = logged_in_;
        logged_in_ = silent_ = false;
        if (was && faults.cancel_on_disconnect)
            while (!open_.empty()) cancel(open_.begin()->first, Qty{0}, 'S');
    }
    void read() {
        std::array<std::uint8_t, 4096> buf;
        for (;;) {
            const ssize_t n = ::recv(conn_.get(), buf.data(), buf.size(), 0);
            if (n > 0) {
                last_rx_ = now_;
                if (framer_.feed(buf.data(), static_cast<std::size_t>(n), [&](char t, const std::uint8_t* m, std::size_t len) { return packet(t, m, len); })) continue;
                ++st_.bad_client_packets;
                close();
                return;
            }
            if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) close();
            return;
        }
    }
    bool packet(char t, const std::uint8_t* m, std::size_t len) {
        switch (t) {
            case 'L': return !logged_in_ && login(m, len);
            case 'R': return logged_in_ && len == 0;
            case 'O': return false;  // logout: closes, and cancels like any other disconnect
            case 'U': return logged_in_ && order(m, len);
            case '+': return true;
            default: return false;
        }
    }
    bool login(const std::uint8_t* m, std::size_t len) {
        std::uint64_t want = 0;
        if (len != 46 || !soup::parse_seq(m + 26, want)) return false;
        auto field = [&](const std::string& s, std::size_t at, std::size_t w) {
            std::string p = s;
            p.resize(w, ' ');
            return std::memcmp(p.data(), m + at, w) == 0;
        };
        const bool blank = std::all_of(m + 16, m + 26, [](std::uint8_t c) { return c == ' '; });
        char refuse = 0;
        if (!field(cred_.user(), 0, 6) || !field(cred_.password(), 6, 10)) refuse = 'A';
        else if (!blank && std::memcmp(m + 16, kSession, 10) != 0) refuse = 'S';
        if (refuse != 0) {
            ++st_.refused_logins;
            soup::append_packet(out_, 'J', reinterpret_cast<const std::uint8_t*>(&refuse), 1);
            return true;
        }
        std::uint64_t from = want == 0 ? log_.size() + 1 : std::min<std::uint64_t>(want, log_.size() + 1);
        if (faults.replay_from_earlier && from > 1) from -= rng_() % std::min<std::uint64_t>(from, 5);
        std::array<std::uint8_t, 30> a;
        std::memcpy(a.data(), kSession, 10);
        soup::put_seq(a.data() + 10, from);
        soup::append_packet(out_, 'A', a.data(), a.size());
        sent_ = from - 1;
        logged_in_ = true;
        ++st_.logins;
        return true;
    }

    // ---- orders -----------------------------------------------------------------------------------
    std::vector<std::uint8_t> message(char type, std::size_t len, std::uint64_t token) {
        std::vector<std::uint8_t> m(len, ' ');
        m[0] = static_cast<std::uint8_t>(type);
        put64(&m[1], static_cast<std::uint64_t>(now_));
        ouch::put_token(&m[9], token);
        return m;
    }
    static void put64(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i)); }
    void publish(std::vector<std::uint8_t> m) {
        const std::uint64_t d = faults.max_delay_steps > 0 ? rng_() % static_cast<std::uint64_t>(faults.max_delay_steps + 1) : 0;
        release_ = std::max(release_, step_ + d);  // sequenced: a delayed message delays those behind it
        log_.push_back(Logged{std::move(m), release_});
    }
    void order_body(std::vector<std::uint8_t>& m, Side side, Qty shares, Price px, char state) {
        m[23] = side == Side::Buy ? 'B' : 'S';
        ouch::put_be32(&m[24], static_cast<std::uint32_t>(shares.v));
        std::memcpy(&m[28], "SYNTH   ", 8);
        ouch::put_be32(&m[36], static_cast<std::uint32_t>(px.v));
        ouch::put_be32(&m[40], 99'998);
        m[48] = 'Y';
        put64(&m[49], ++ref_);
        m[57] = 'P'; m[58] = 'N';
        ouch::put_be32(&m[59], 0);
        m[63] = 'N';
        m[64] = static_cast<std::uint8_t>(state);
    }
    bool order(const std::uint8_t* m, std::size_t len) {
        if (len == 0) return false;
        switch (static_cast<char>(m[0])) {
            case 'O': {
                if (len != ouch::kEnterOrderLen) return false;
                const std::uint64_t t = ouch::get_token(m + 1);
                if (t == 0) return false;
                if (!used_.insert(t).second) { ++st_.duplicate_tokens; return true; }  // the protocol: ignored
                const Qty q{itch::be32(m + 16)};
                const Price px{itch::be32(m + 28)};
                if (q.v == 0 || q.v > ouch::kMaxShares || px.v == 0 || px.v > ouch::kMaxPrice || (m[15] != 'B' && m[15] != 'S') || chance(faults.refuse_order)) {
                    auto j = message('J', 24, t);
                    j[23] = 'O';
                    publish(std::move(j));
                    ++st_.rejected;
                    return true;
                }
                const Side side = m[15] == 'B' ? Side::Buy : Side::Sell;
                open_[t] = Open{side, px, q, Qty{0}};
                auto a = message('A', 66, t);
                order_body(a, side, q, px, 'L');
                publish(std::move(a));
                ++st_.accepted;
                if (itch::be32(m + 32) == 0) cancel(t, Qty{0}, 'I');  // immediate-or-cancel, nothing to hit
                return true;
            }
            case 'U': {
                if (len != ouch::kReplaceLen) return false;
                const std::uint64_t old = ouch::get_token(m + 1), t = ouch::get_token(m + 15);
                const auto it = open_.find(old);
                if (t == 0) return false;
                if (it == open_.end()) return true;  // already gone: ignored
                if (!used_.insert(t).second) { ++st_.duplicate_tokens; return true; }
                Open o = it->second;
                const std::int64_t left = static_cast<std::int64_t>(itch::be32(m + 29)) - o.executed.v;
                if (left <= 0) { cancel(old, Qty{0}, 'U'); return true; }
                open_.erase(it);
                o.leaves = Qty{left};
                o.price = Price{itch::be32(m + 33)};
                open_[t] = o;
                auto r = message('U', 80, t);
                order_body(r, o.side, o.leaves, o.price, 'L');
                ouch::put_token(&r[65], old);
                publish(std::move(r));
                ++st_.replaced;
                return true;
            }
            case 'X':
                if (len != ouch::kCancelLen) return false;
                cancel(ouch::get_token(m + 1), Qty{itch::be32(m + 15)}, 'U');
                return true;
            default: return false;
        }
    }
    void cancel(std::uint64_t token, Qty remain, char why) {
        const auto it = open_.find(token);
        if (it == open_.end() || it->second.leaves <= remain) return;
        const Qty cut = it->second.leaves - remain;
        auto c = message('C', 28, token);
        ouch::put_be32(&c[23], static_cast<std::uint32_t>(cut.v));
        c[27] = static_cast<std::uint8_t>(why);
        publish(std::move(c));
        ++st_.canceled;
        it->second.leaves = remain;
        if (remain.v == 0) open_.erase(it);
    }
    void execute(std::uint64_t token) {
        Open& o = open_.at(token);
        const std::int64_t lots = o.leaves.v / 100;
        const Qty q{lots > 1 ? 100 * static_cast<std::int64_t>(1 + rng_() % static_cast<std::uint64_t>(lots)) : o.leaves.v};
        auto e = message('E', 40, token);
        ouch::put_be32(&e[23], static_cast<std::uint32_t>(q.v));
        ouch::put_be32(&e[27], static_cast<std::uint32_t>(o.price.v));
        e[31] = 'A';
        put64(&e[32], ++match_);
        position_ += sign(o.side) * q.v;
        cash_ -= sign(o.side) * q.v * o.price.v;
        o.leaves = o.leaves - q;
        o.executed = o.executed + q;
        ++st_.executions;
        if (o.leaves.v == 0) open_.erase(token); else ++st_.partial_fills;
        if (chance(faults.repeat_execution)) { publish(e); ++st_.repeats; }
        publish(std::move(e));
    }

    void write() {
        while (logged_in_ && sent_ < log_.size() && log_[sent_].release <= step_ && out_.size() < 32'768) {
            const auto& m = log_[sent_].bytes;
            if (chance(faults.malformed)) { garbage(m); ++st_.malformed_sent; flush(); close(); return; }
            const std::size_t at = out_.size();
            soup::append_packet(out_, 'S', m.data(), m.size());
            if (chance(faults.drop_mid_packet)) {
                out_.resize(at + 1 + rng_() % (out_.size() - at - 1));
                flush();
                drop();
                return;
            }
            ++sent_;
            last_tx_ = now_;
        }
        // Heartbeats mean "nothing to send": never while messages are waiting.
        if (logged_in_ && sent_ == log_.size() && now_ - last_tx_ >= heartbeat_ns_) { soup::append_packet(out_, 'H', nullptr, 0); last_tx_ = now_; }
        flush();
        if (now_ - last_rx_ > 15 * heartbeat_ns_) drop();
    }
    void garbage(const std::vector<std::uint8_t>& good) {
        std::vector<std::uint8_t> m = good;
        switch (rng_() % 5) {
            case 0: m.resize(rng_() % m.size()); soup::append_packet(out_, 'S', m.data(), m.size()); break;  // cut short
            case 1: m[0] = '?'; soup::append_packet(out_, 'S', m.data(), m.size()); break;                    // unknown type
            case 2: out_.push_back(0xFF); out_.push_back(0xFF); out_.push_back('S'); break;                   // huge length
            case 3: out_.push_back(0); out_.push_back(0); break;                                              // zero length
            default: std::memset(&m[9], 'z', 14); soup::append_packet(out_, 'S', m.data(), m.size()); break;  // foreign token
        }
    }
    void flush() {
        while (!out_.empty()) {
            const ssize_t n = ::send(conn_.get(), out_.data(), out_.size(), MSG_NOSIGNAL);
            if (n <= 0) { if (errno != EAGAIN && errno != EWOULDBLOCK) close(); return; }
            out_.erase(out_.begin(), out_.begin() + n);
        }
    }

    static constexpr char kSession[11] = "QAMOCK0001";
    struct Logged { std::vector<std::uint8_t> bytes; std::uint64_t release; };
    net::Fd listen_, conn_;
    Credentials cred_;
    std::mt19937_64 rng_;
    std::int64_t heartbeat_ns_, now_{0}, last_tx_{0}, last_rx_{0};
    soup::Framer framer_;
    std::vector<std::uint8_t> out_;
    std::vector<Logged> log_;       // the day's sequenced messages
    std::uint64_t sent_{0}, step_{0}, release_{0}, ref_{0}, match_{0};
    bool logged_in_{false}, silent_{false};
    std::map<std::uint64_t, Open> open_;
    std::set<std::uint64_t> used_;
    std::int64_t position_{0}, cash_{0};
    ExchangeStats st_;
};

}  // namespace qa::mock
