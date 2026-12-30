// Outbound adapter: OUCH orders over a SoupBinTCP session, behind the OrderGateway port.
//
// What we know about our orders comes from one place: the exchange's sequenced stream. Position and cash are
// sums over its executions, so after any number of drops, resumes and replays they equal the exchange's.
// A restarted process logs in from sequence 1 and rebuilds everything the same way.
//
// Around a disconnect:
//   1. nothing is sent while the session is down (send and replace are refused with a Rejected/Replaced report);
//   2. after the login the exchange replays what we missed; trading stays blocked (Reconciling);
//   3. the first server heartbeat means the exchange had nothing more to send, so the replay is complete. The old
//      connection is gone too, so a request still unanswered never arrived. Orders are NEVER sent again;
//   4. any order still live (no cancel-on-disconnect at the venue) is cancelled, and trading resumes only when
//      no order is open. Should a request given up on in 3 surface after all, it is counted and cancelled at once.
// Tokens only grow and are never reused, so the exchange cannot accept one order twice. The stream alone does not
// tell a restarted process every token it ever used (the exchange may ignore a replace without a word), so each
// process starts its tokens from the wall clock: see token_base().
//
// Impossible messages (an execution larger than the order, a replace of nothing) halt the session: our picture of
// the venue is wrong and a person has to look.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "adapters/outbound/ouch/ouch42_messages.hpp"
#include "adapters/outbound/soupbintcp/soupbintcp.hpp"
#include "application/ports.hpp"

namespace qa::ouch {

class OrderClient {
public:
    static constexpr std::size_t kMaxReports = 1 << 16;
    static constexpr std::size_t kMaxMatches = 4'000'000;  // executions a day
    enum class Phase : std::uint8_t { Down, Reconciling, Ready, Halted };

    // 14 digits, ten tokens per millisecond: above every token of an earlier process unless that one averaged more
    // than 10,000 requests a second from its start to this one's. Milliseconds, so a quick crash loop is safe too.
    [[nodiscard]] static constexpr std::uint64_t token_base(std::int64_t unix_ms) noexcept {
        return static_cast<std::uint64_t>(unix_ms) * 10;
    }
    OrderClient(std::string_view stock, std::string_view firm, const Credentials& c, soup::ClientConfig cfg, std::uint64_t first_token)
        : enc_(stock, firm), session_(*this, c, cfg), last_token_(first_token) {}
    OrderClient(const OrderClient&) = delete;
    OrderClient& operator=(const OrderClient&) = delete;

    // ---- OrderGateway port ---------------------------------------------------------------------
    // Every refused request is answered with a report, so the caller's state machine never waits for ever.
    bool send(const NewOrder& o, Timestamp t) noexcept {
        if (phase() != Phase::Ready || o.qty.v <= 0 || o.qty.v > kMaxShares || o.price.v <= 0 || o.price.v > kMaxPrice || o.id.v == 0) {
            report(t, o.id, ExecType::Rejected, o.side, o.price, o.qty, Qty{0});
            return false;
        }
        const std::uint64_t token = ++last_token_;
        std::array<std::uint8_t, kEnterOrderLen> m;
        NewOrder wire = o;
        wire.id = OrderId{token};
        enc_.encode(wire, m.data());
        if (o.immediate_or_cancel) put_be32(&m[32], 0);
        if (!session_.send(m.data(), m.size(), now_)) { report(t, o.id, ExecType::Rejected, o.side, o.price, o.qty, Qty{0}); return false; }
        Ord x;
        x.owner = o.id; x.side = o.side; x.price = o.price; x.total = o.qty; x.state = St::Sent;
        orders_[token] = x;
        token_of_[o.id.v] = token;
        ++sent_;
        return true;
    }
    bool cancel(OrderId id, Timestamp) noexcept {
        const auto it = token_of_.find(id.v);
        if (it == token_of_.end()) return false;
        Ord& x = orders_.at(it->second);
        x.cancel_wanted = true;  // if the session is down, reconciling cancels it
        const auto m = encode_cancel(it->second);
        return phase() == Phase::Ready && session_.send(m.data(), m.size(), now_);
    }
    // q is what should rest from now on. The wire field counts shares already executed too, so an execution that
    // crosses the replace on the way shrinks the new order instead of adding exposure.
    bool replace(OrderId id, Price px, Qty q, Timestamp t) noexcept {
        const auto it = token_of_.find(id.v);
        if (it == token_of_.end()) { report(t, id, ExecType::Rejected, Side::Buy, px, q, Qty{0}); return false; }
        const std::uint64_t old = it->second;
        Ord& x = orders_.at(old);
        const Qty total{q.v + x.executed.v};
        const bool ok = phase() == Phase::Ready && x.state == St::Live && x.replacement == 0 && q.v > 0 && total.v <= kMaxShares && px.v > 0 && px.v <= kMaxPrice;
        const std::uint64_t token = ok ? ++last_token_ : 0;
        if (ok) {
            const auto m = encode_replace(old, token, total, px);
            if (session_.send(m.data(), m.size(), now_)) { x.replacement = token; ++replaces_; return true; }
        }
        report(t, id, ExecType::Replaced, x.side, x.price, x.leaves, x.leaves);  // unchanged
        return false;
    }

    // Reports for the application, in order.
    template <class F>
    void drain(F&& f) {
        std::vector<ExecutionReport> r;
        r.swap(reports_);
        for (const auto& x : r) f(x);
    }

    // ---- driven by the transport ------------------------------------------------------------------
    [[nodiscard]] auto& session() noexcept { return session_; }
    void set_now(std::int64_t now) noexcept { now_ = now; }

    // ---- soup::ClientSession handler ----------------------------------------------------------------
    bool on_sequenced(const std::uint8_t* p, std::size_t n) {
        const auto m = decode(p, n);
        if (!m) return false;
        apply(*m);
        return true;
    }
    void on_login(std::int64_t now) { now_ = now; ready_ = false; caught_up_ = false; }
    void on_server_idle(std::int64_t now) {
        now_ = now;
        if (ready_) return;
        if (!caught_up_) { caught_up_ = true; give_up_unanswered(); }
        for (auto& [token, x] : orders_)
            if (x.state == St::Live) { const auto m = encode_cancel(token); (void)session_.send(m.data(), m.size(), now_); }
        ready_ = open_orders() == 0;
    }
    void on_disconnect(std::int64_t now) { now_ = now; ready_ = false; caught_up_ = false; ++disconnects_; }

    // ---- queries --------------------------------------------------------------------------------------
    [[nodiscard]] Phase phase() const noexcept {
        if (session_.state() == soup::State::Halted) return Phase::Halted;
        if (session_.state() != soup::State::Active) return Phase::Down;
        return ready_ ? Phase::Ready : Phase::Reconciling;
    }
    [[nodiscard]] std::int64_t position() const noexcept { return position_; }
    [[nodiscard]] std::int64_t cash_e4() const noexcept { return cash_; }  // Price units x shares, before fees
    [[nodiscard]] std::size_t open_orders() const noexcept {
        std::size_t n = 0;
        for (const auto& [t, x] : orders_) n += x.state == St::Live ? 1 : 0;
        return n;
    }
    struct OpenOrder { std::uint64_t token; Side side; Price price; Qty leaves; };
    [[nodiscard]] std::vector<OpenOrder> open() const {
        std::vector<OpenOrder> v;
        for (const auto& [t, x] : orders_) if (x.state == St::Live) v.push_back({t, x.side, x.price, x.leaves});
        return v;
    }
    [[nodiscard]] std::uint64_t orders_sent() const noexcept { return sent_; }
    [[nodiscard]] std::uint64_t duplicate_matches() const noexcept { return dup_matches_; }
    [[nodiscard]] std::uint64_t given_up() const noexcept { return given_up_; }
    [[nodiscard]] std::uint64_t late_surprises() const noexcept { return late_; }
    [[nodiscard]] std::uint64_t broken_trades() const noexcept { return broken_; }

private:
    enum class St : std::uint8_t { Sent, Live, GivenUp };
    struct Ord {
        OrderId owner{};
        Side side{Side::Buy};
        Price price{};
        Qty total{}, leaves{}, executed{};
        St state{St::Sent};
        std::uint64_t replacement{0};  // token of a replace in flight
        bool cancel_wanted{false};
    };

    void apply(const Inbound& m) {
        using T = Inbound::Type;
        const Timestamp ts{static_cast<std::int64_t>(m.ts_ns)};
        if (m.token > last_token_) last_token_ = m.token;  // a restarted process learns which tokens are used
        switch (m.type) {
            case T::Accepted: {
                auto it = orders_.find(m.token);
                if (it == orders_.end()) {  // from before a restart: adopt it
                    it = orders_.emplace(m.token, Ord{}).first;
                } else if (it->second.state == St::Live) {
                    return breach("an order was accepted twice");
                }
                Ord& x = it->second;
                const bool late = x.state == St::GivenUp;
                x.side = m.side; x.price = m.price; x.total = m.shares; x.leaves = m.shares; x.state = St::Live;
                if (m.code == 'D') { finish(it, ts, ExecType::Cancelled); return; }
                if (late) { ++late_; cancel_now(m.token); return; }
                if (x.owner.v != 0) report(ts, x.owner, ExecType::Ack, x.side, x.price, x.leaves, x.leaves);
                return;
            }
            case T::Replaced: {
                const auto it = orders_.find(m.previous_token);
                if (it == orders_.end() || it->second.state != St::Live || m.token == m.previous_token || orders_.count(m.token) != 0)
                    return breach("a replace of an order that is not open");
                Ord x = it->second;
                const bool expected = x.replacement == m.token;
                orders_.erase(it);
                x.price = m.price; x.leaves = m.shares; x.replacement = 0;
                x.total = Qty{x.executed.v + m.shares.v};
                orders_[m.token] = x;
                if (x.owner.v != 0) {
                    token_of_[x.owner.v] = m.token;
                    report(ts, x.owner, ExecType::Replaced, x.side, x.price, x.leaves, x.leaves);
                }
                if (m.code == 'D' || m.shares.v == 0) { finish(orders_.find(m.token), ts, ExecType::Cancelled); return; }
                if (!expected && x.owner.v != 0) { ++late_; cancel_now(m.token); }
                else if (x.cancel_wanted) cancel_now(m.token);  // the cancel sent before named the old token: nothing at the exchange
                return;
            }
            case T::Canceled: {
                const auto it = orders_.find(m.token);
                if (it == orders_.end()) return;  // e.g. an order we already saw filled
                Ord& x = it->second;
                if (x.state != St::Live || m.shares > x.leaves) return breach("a cancel larger than the order");
                x.leaves = x.leaves - m.shares;
                if (x.leaves.v == 0) finish(it, ts, ExecType::Cancelled);
                return;
            }
            case T::Executed: {
                // The match number names the trade; the same one again is a repeat, never a second fill.
                if (seen_.count(m.match) != 0) { ++dup_matches_; return; }
                const auto it = orders_.find(m.token);
                if (it == orders_.end() || it->second.state != St::Live || m.shares > it->second.leaves)
                    return breach("an execution we cannot attribute");
                if (seen_.size() >= kMaxMatches) return breach("more executions than this process is sized for");
                seen_.insert(m.match);
                Ord& x = it->second;
                x.leaves = x.leaves - m.shares;
                x.executed = x.executed + m.shares;
                position_ += sign(x.side) * m.shares.v;
                cash_ -= sign(x.side) * m.shares.v * m.price.v;
                if (x.owner.v != 0) report(ts, x.owner, ExecType::Fill, x.side, m.price, m.shares, x.leaves, removed_liquidity(m.code));
                if (x.leaves.v == 0) forget(it);
                return;
            }
            case T::Broken:
                // Reversing a trade needs its size and price, and a decision about the hedge: a person's job.
                ++broken_;
                return breach("a trade was broken: reconcile by hand");
            case T::Rejected: {
                const auto it = orders_.find(m.token);
                if (it == orders_.end()) return;
                if (it->second.state == St::Live) return breach("a live order was rejected");
                finish(it, ts, ExecType::Rejected);
                return;
            }
            default: return;
        }
    }

    // Terminal without a fill. A caller waiting for a replace hears Rejected: its state machine has no
    // "cancelled while replacing", and Rejected is terminal too.
    void finish(std::unordered_map<std::uint64_t, Ord>::iterator it, Timestamp ts, ExecType type) {
        const Ord& x = it->second;
        if (x.replacement != 0 && !x.cancel_wanted) type = ExecType::Rejected;
        if (x.owner.v != 0) report(ts, x.owner, type, x.side, x.price, x.leaves, Qty{0});
        forget(it);
    }
    void forget(std::unordered_map<std::uint64_t, Ord>::iterator it) {
        const auto t = token_of_.find(it->second.owner.v);
        if (t != token_of_.end() && t->second == it->first) token_of_.erase(t);
        orders_.erase(it);
    }
    void give_up_unanswered() {
        for (auto& [token, x] : orders_) {
            if (x.state == St::Sent) {
                x.state = St::GivenUp;  // remembered, in case it surfaces after all
                ++given_up_;
                report(Timestamp{now_}, x.owner, ExecType::Rejected, x.side, x.price, x.total, Qty{0});
                token_of_.erase(x.owner.v);
                x.owner = OrderId{0};
            } else if (x.state == St::Live && x.replacement != 0) {
                x.replacement = 0;
                ++given_up_;
                if (x.owner.v != 0) report(Timestamp{now_}, x.owner, ExecType::Replaced, x.side, x.price, x.leaves, x.leaves);
            }
        }
    }
    void cancel_now(std::uint64_t token) { const auto m = encode_cancel(token); (void)session_.send(m.data(), m.size(), now_); }
    void breach(const char* why) { ready_ = false; session_.halt(why); }
    void report(Timestamp ts, OrderId id, ExecType type, Side side, Price px, Qty q, Qty leaves, bool taker = false) noexcept {
        if (reports_.size() >= kMaxReports) { breach("execution reports are not being read"); return; }
        reports_.push_back(ExecutionReport{ts, id, type, side, px, q, leaves, taker});
    }

    EnterOrderEncoder enc_;
    soup::ClientSession<OrderClient> session_;
    std::unordered_map<std::uint64_t, Ord> orders_;           // open, in flight or given up, by token
    std::unordered_map<std::uint64_t, std::uint64_t> token_of_;  // the application's id -> current token
    std::unordered_set<std::uint64_t> seen_;
    std::vector<ExecutionReport> reports_;
    std::uint64_t last_token_{0}, sent_{0}, replaces_{0}, disconnects_{0}, dup_matches_{0}, given_up_{0}, late_{0}, broken_{0};
    std::int64_t position_{0}, cash_{0}, now_{0};
    bool ready_{false}, caught_up_{false};
};

static_assert(OrderGateway<OrderClient>);

}  // namespace qa::ouch
