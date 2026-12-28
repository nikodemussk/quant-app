// Order entry over FIX 5.0: implements the OrderGateway port on a FIXT session, so the MarketMaker trades through it
// unchanged. One gateway serves one instrument and one market maker.
//
// What the domain sees and what the venue says are kept apart here:
//  - reports are queued and taken with pop(); nothing is called back from inside send/cancel/replace;
//  - position is driven by CumQty, not by counting messages: a repeated report changes nothing, and a fill whose
//    report never came is recovered from CumQty and AvgPx (counted in recovered_fills);
//  - a refused replace leaves the old order resting, so the domain is told the old price and size are back;
//  - a refused cancel is tried again; the domain never believes an order is gone while the venue may still hold it;
//  - after any loss of connection nothing new is sent until the venue has said what every open order became.
// What cannot be settled automatically sets trouble(): the owner must trip the kill switch and a person must look.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "adapters/fix/session.hpp"
#include "application/market_maker.hpp"
#include "domain/orders/order.hpp"
#include "domain/position/position.hpp"

namespace qa::fix {

struct GatewayConfig {
    std::string prefix;   // up to 4 letters or digits in front of every ClOrdID
    std::string symbol;
    std::string account;  // optional
    FeeSchedule fees;     // for position(), as the market maker charges them
    std::int64_t answer_timeout_ns{5 * kNsPerSec};
    std::int64_t retry_ns{100 * kNsPerMs};  // first wait before a refused cancel is tried again; doubles
    int max_tries{6};
    int max_refused_replaces{10};           // in a row
};

class FixOrderGateway final : public SessionApp {
public:
    // Reads the message store: orders and position from before a restart. Orders that were open then belong to no
    // market maker any more and are cancelled after the next logon.
    FixOrderGateway(GatewayConfig cfg, const MessageStore& store) : cfg_(std::move(cfg)), orders_(kSlots), out_(kReports) {
        auto id_chars = [](std::string_view s) { for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false; return true; };
        if (cfg_.prefix.empty() || cfg_.prefix.size() > 4 || !id_chars(cfg_.prefix)) throw StoreError("ClOrdID prefix must be 1-4 letters or digits");
        if (!clean(cfg_.symbol) || cfg_.symbol.size() > 16) throw StoreError("symbol must be 1-16 printable characters");
        if (!cfg_.account.empty() && (!clean(cfg_.account) || cfg_.account.size() > 32)) throw StoreError("bad account");
        cfg_.prefix += store.tag();
        live_.reserve(256);
        rebuilding_ = true;
        store.replay([&](bool outgoing, std::string_view raw) {
            if (!parse(raw.data(), raw.size(), rebuild_)) return;
            if (outgoing) replay_request(rebuild_); else (void)on_message(rebuild_);
        });
        rebuilding_ = false;
        for (const std::uint64_t id : live_) {
            Ord& o = *find(id);
            o.dom = Dom::None; o.wait = Wait::Nothing; o.want_cancel = o.need_status = o.cancelling = false; o.tries = 0; o.not_before = 0;
        }
        refused_replaces_ = 0;
        orphans_at_start_ = live_.size();
    }
    void attach(Session& s) noexcept { session_ = &s; }

    // ---- OrderGateway port --------------------------------------------------------------------------------
    // Refused orders come back as Rejected through pop(); they never left this process.
    bool send(const NewOrder& n, Timestamp t) noexcept {
        Ord* slot = ready() && n.qty.v > 0 && n.qty.v <= 1'000'000'000 && n.price.v > 0 ? claim(n.id.v) : nullptr;
        if (slot == nullptr) { push(n.id, ExecType::Rejected, n.side, n.price, n.qty, Qty{0}); return false; }
        Ord& o = *slot;
        o = Ord{};
        o.id = n.id.v; o.side = n.side; o.price = n.price.v; o.total = o.leaves = n.qty.v; o.rev = 1; o.dom = Dom::New; o.wait = Wait::New;
        Encoder& e = session_->start("D", t.ns);
        put_id(e, tag::ClOrdID, o.id, 1);
        if (!cfg_.account.empty()) e.str(tag::Account, cfg_.account);
        put_order(e, o, o.total);
        e.price(tag::Price, n.price);
        e.ch(tag::TimeInForce, n.immediate_or_cancel ? '3' : '0');
        const auto s = session_->commit();
        if (s == Session::Sent::Refused) { o = Ord{}; push(n.id, ExecType::Rejected, n.side, n.price, n.qty, Qty{0}); return false; }
        o.alive = true;
        o.asked = session_->now();
        live_.push_back(o.id);
        return s == Session::Sent::Ok;
    }
    bool cancel(OrderId id, Timestamp t) noexcept {
        Ord* o = find(id.v);
        if (o == nullptr || !o->alive) return false;
        // While a new or a replace is unanswered, the market maker's order is in that state, not in "cancelling": it is
        // still owed the acknowledgement or the "replaced" before it can be told that the order is gone.
        if (o->dom == Dom::Live) o->dom = Dom::Cancel;
        o->cancelling = true;
        o->tries = 0;
        if (!can_talk() || o->wait != Wait::Nothing) { o->want_cancel = true; return true; }  // poll() sends it
        return request_cancel(*o, t.ns);
    }
    bool replace(OrderId id, Price px, Qty q, Timestamp t) noexcept {
        Ord* o = find(id.v);
        if (o == nullptr || !o->alive) return false;
        o->dom = Dom::Replace;
        if (!ready() || o->wait != Wait::Nothing || !o->known || q.v <= 0 || px.v <= 0 || q.v > 1'000'000'000) { restore_old(*o); return false; }
        o->want_price = px.v;
        o->want_total = o->cum + q.v;  // FIX: OrderQty counts what has already traded, so a racing fill shrinks the rest
        const unsigned from = o->ok_rev;
        Encoder& e = session_->start("G", t.ns);
        put_id(e, tag::ClOrdID, o->id, ++o->rev);
        put_id(e, tag::OrigClOrdID, o->id, from);
        if (o->venue_id[0] != 0) e.str(tag::OrderID, o->venue_id.data());
        if (!cfg_.account.empty()) e.str(tag::Account, cfg_.account);
        put_order(e, *o, o->want_total);
        e.price(tag::Price, px);
        e.ch(tag::TimeInForce, '0');
        const auto s = session_->commit();
        if (s == Session::Sent::Refused) { --o->rev; restore_old(*o); return false; }
        o->wait = Wait::Replace;
        o->asked = session_->now();
        return s == Session::Sent::Ok;
    }

    // ---- the owner's loop ------------------------------------------------------------------------------------
    [[nodiscard]] bool pop(ExecutionReport& r) noexcept {
        if (head_ == tail_) return false;
        r = out_[head_++ % kReports];
        return true;
    }
    // Call regularly: sends deferred cancels and status requests, and notices missing answers.
    void poll(std::int64_t now) noexcept {
        if (!logged_on_ || !session_->active()) return;
        if (recovering_ && !asked_all_ && !session_->in_gap()) ask_all(now);
        for (std::size_t i = 0; i < live_.size(); ++i) {  // may only shrink through on_message, never here
            Ord& o = *find(live_[i]);
            if (o.need_status && !session_->in_gap()) { ask_status(o, now); if (!session_->active()) return; }
            if (o.wait != Wait::Nothing && now - o.asked > cfg_.answer_timeout_ns) {
                if (++o.tries > cfg_.max_tries) { set_trouble("the venue does not answer about an order"); o.wait = Wait::Nothing; continue; }
                o.need_status = true;
                o.asked = now;
            }
            if (recovering_ || o.wait != Wait::Nothing || o.need_status) continue;
            if (o.dom == Dom::None && !o.want_cancel) o.want_cancel = true;  // left over from before a restart
            if (o.want_cancel && now >= o.not_before) { (void)request_cancel(o, now); if (!session_->active()) return; }
        }
        if (recovering_ && asked_all_ && all_done_ && std::none_of(live_.begin(), live_.end(), [&](std::uint64_t id) { const Ord& o = *find(id); return o.wait == Wait::Status || o.need_status; }))
            recovering_ = false;
        if (recovering_ && asked_all_ && !all_done_ && now - all_asked_ > cfg_.answer_timeout_ns) {
            if (++all_tries_ > 3) { set_trouble("the venue does not answer the order status request"); all_done_ = true; }
            else asked_all_ = false;
        }
    }

    // New orders and replaces are accepted. When this turns false the owner should stop quoting.
    [[nodiscard]] bool ready() const noexcept { return can_talk() && trouble_ == nullptr; }
    // No order of ours is open, before or after a restart: safe to hand position() to a new market maker.
    [[nodiscard]] bool settled() const noexcept { return ready() && live_.empty(); }
    [[nodiscard]] const char* trouble() const noexcept { return trouble_; }
    void clear_trouble() noexcept { trouble_ = nullptr; }  // a person has checked with the venue

    [[nodiscard]] const Position& position() const noexcept { return position_; }
    [[nodiscard]] std::int64_t cash_e4() const noexcept { return cash_; }
    [[nodiscard]] std::uint64_t last_order_id() const noexcept { return last_id_; }
    [[nodiscard]] std::size_t open_orders() const noexcept { return live_.size(); }
    [[nodiscard]] std::size_t orphans_at_start() const noexcept { return orphans_at_start_; }
    [[nodiscard]] std::uint64_t recovered_fills() const noexcept { return recovered_fills_; }
    [[nodiscard]] std::uint64_t repeated_reports() const noexcept { return repeated_; }
    [[nodiscard]] std::uint64_t inexact_prices() const noexcept { return inexact_; }
    struct Open { std::uint64_t id; Side side; Price price; Qty leaves, cum; };
    template <class F> void for_open(F&& f) const { for (auto id : live_) { const Ord& o = orders_[id % kSlots]; f(Open{o.id, o.side, Price{o.price}, Qty{o.leaves}, Qty{o.cum}}); } }

    // ---- SessionApp -----------------------------------------------------------------------------------------------
    void on_logon() noexcept override {
        logged_on_ = true;
        begin_recovery();
    }
    void on_logout(std::string_view) noexcept override { logged_on_ = false; recovering_ = true; }
    void on_messages_lost() noexcept override { begin_recovery(); }
    // Only questions may be repeated. A repeated order could trade twice or at a price that is no longer wanted.
    bool may_resend(std::string_view type) noexcept override { return type == "H" || type == "AF"; }
    void on_not_delivered(const Message& ours, bool rejected) noexcept override {
        std::uint64_t id = 0;
        unsigned rev = 0;
        const auto type = ours.type();
        if (rejected && type == "AF") { all_done_ = true; return; }  // not offered here; single status requests remain
        if (!parse_id(ours.get(tag::ClOrdID), id, rev)) return;
        Ord* o = find(id);
        if (o == nullptr || !o->alive) return;
        if (rejected && type != "H") refused(*o, type == "D" ? Wait::New : type == "G" ? Wait::Replace : Wait::Cancel, false);
        else if (rejected) set_trouble("the venue refused an order status request");
        else o->need_status = true;  // skipped: ask what the venue knows before believing anything
    }
    bool on_message(const Message& m) noexcept override {
        const auto type = m.type();
        if (type == "8") on_execution(m);
        else if (type == "9") on_cancel_reject(m);
        else if (type == "j") on_business_reject(m);
        else return false;
        return true;
    }

private:
    static constexpr std::size_t kSlots = 8192, kReports = 4096;
    enum class Dom : std::uint8_t { None, New, Live, Replace, Cancel };       // what the market maker believes
    enum class Wait : std::uint8_t { Nothing, New, Replace, Cancel, Status };  // which answer the venue owes us

    struct Ord {
        std::uint64_t id{0};
        std::int64_t price{0}, total{0}, cum{0}, leaves{0}, value{0};  // value: sum of price x quantity traded
        std::int64_t want_price{0}, want_total{0}, asked{0}, not_before{0};
        unsigned rev{0}, ok_rev{1};
        int tries{0};
        Side side{Side::Buy};
        Dom dom{Dom::None};
        Wait wait{Wait::Nothing}, before_status{Wait::Nothing};
        bool alive{false}, known{false}, told_done{false}, want_cancel{false}, need_status{false};
        bool cancelling{false};  // the market maker asked for this order to go; stays true until it is gone
        std::array<char, 41> venue_id{};
    };

    [[nodiscard]] bool can_talk() const noexcept { return logged_on_ && !recovering_ && session_ != nullptr && session_->active(); }
    [[nodiscard]] Ord* find(std::uint64_t id) noexcept { Ord& o = orders_[id % kSlots]; return id != 0 && o.id == id ? &o : nullptr; }
    [[nodiscard]] Ord* claim(std::uint64_t id) noexcept {
        Ord& o = orders_[id % kSlots];
        if (id <= last_id_ || o.alive || live_.size() >= 256) return nullptr;  // ids only go up: a ClOrdID is never used twice
        last_id_ = id;
        return &o;
    }
    void set_trouble(const char* why) noexcept { if (trouble_ == nullptr) trouble_ = why; }

    // ClOrdID: prefix, order id, '-', revision (every request about an order needs a new one).
    void put_id(Encoder& e, std::uint32_t t, std::uint64_t id, unsigned rev) noexcept {
        std::array<char, 48> b{};
        std::memcpy(b.data(), cfg_.prefix.data(), cfg_.prefix.size());
        char* p = std::to_chars(b.data() + cfg_.prefix.size(), b.data() + 40, id).ptr;
        *p++ = '-';
        p = std::to_chars(p, b.data() + b.size(), rev).ptr;
        e.str(t, {b.data(), static_cast<std::size_t>(p - b.data())});
    }
    [[nodiscard]] bool parse_id(std::string_view s, std::uint64_t& id, unsigned& rev) const noexcept {
        if (!s.starts_with(cfg_.prefix)) return false;
        s.remove_prefix(cfg_.prefix.size());
        const std::size_t dash = s.find('-');
        if (dash == std::string_view::npos) return false;
        const auto a = parse_uint(s.substr(0, dash)), b = parse_uint(s.substr(dash + 1), 1'000'000'000);
        if (!a || !b || *a == 0 || *b == 0) return false;
        id = *a; rev = static_cast<unsigned>(*b);
        return true;
    }
    void put_order(Encoder& e, const Ord& o, std::int64_t total) noexcept {
        e.str(tag::Symbol, cfg_.symbol);
        e.ch(tag::Side, o.side == Side::Buy ? '1' : '2');
        e.time(tag::TransactTime, session_->now());
        e.num(tag::OrderQty, static_cast<std::uint64_t>(total));
        e.ch(tag::OrdType, '2');
    }
    bool request_cancel(Ord& o, std::int64_t t) noexcept {
        Encoder& e = session_->start("F", t);
        put_id(e, tag::ClOrdID, o.id, ++o.rev);
        put_id(e, tag::OrigClOrdID, o.id, o.ok_rev);
        if (o.venue_id[0] != 0) e.str(tag::OrderID, o.venue_id.data());
        if (!cfg_.account.empty()) e.str(tag::Account, cfg_.account);
        e.str(tag::Symbol, cfg_.symbol);
        e.ch(tag::Side, o.side == Side::Buy ? '1' : '2');
        e.time(tag::TransactTime, session_->now());
        e.num(tag::OrderQty, static_cast<std::uint64_t>(o.total));
        o.want_cancel = false;
        o.wait = Wait::Cancel;
        o.asked = session_->now();
        const auto s = session_->commit();
        if (s == Session::Sent::Refused) { o.wait = Wait::Nothing; o.want_cancel = true; return false; }
        return s == Session::Sent::Ok;
    }
    void ask_status(Ord& o, std::int64_t now) noexcept {
        o.need_status = false;
        if (o.wait != Wait::Status) o.before_status = o.wait;
        o.wait = Wait::Status;
        o.asked = now;
        Encoder& e = session_->start("H", now);
        put_id(e, tag::ClOrdID, o.id, o.ok_rev);
        if (o.venue_id[0] != 0) e.str(tag::OrderID, o.venue_id.data());
        e.str(tag::Symbol, cfg_.symbol);
        e.ch(tag::Side, o.side == Side::Buy ? '1' : '2');
        (void)session_->commit();
    }
    void begin_recovery() noexcept { recovering_ = true; asked_all_ = all_done_ = false; all_tries_ = 0; }
    // Every order we think is open, one by one, and then the venue's own list: it may know orders we do not.
    void ask_all(std::int64_t now) noexcept {
        for (const std::uint64_t id : live_) { ask_status(*find(id), now); if (!session_->active()) return; }
        Encoder& e = session_->start("AF", now);
        e.num(tag::MassStatusReqID, ++mass_id_);
        e.num(tag::MassStatusReqType, 7);  // all orders
        (void)session_->commit();
        asked_all_ = true;
        all_asked_ = now;
    }

    // ---- reports to the market maker -------------------------------------------------------------------------------
    void push(OrderId id, ExecType t, Side s, Price px, Qty q, Qty leaves, bool taker = false) noexcept {
        if (rebuilding_) return;
        if (tail_ - head_ == kReports) { set_trouble("execution reports are not being read"); return; }
        out_[tail_++ % kReports] = ExecutionReport{Timestamp{session_ != nullptr ? session_->now() : 0}, id, t, s, px, q, leaves, taker};
    }
    void push(const Ord& o, ExecType t) noexcept { push(OrderId{o.id}, t, o.side, Price{o.price}, Qty{o.leaves}, Qty{t == ExecType::Cancelled || t == ExecType::Rejected ? 0 : o.leaves}); }

    // The order is still there as it was: the domain leaves its pending state through "replaced" by the old terms.
    void restore_old(Ord& o) noexcept {
        if (o.dom != Dom::Replace) return;
        o.dom = Dom::Live;
        push(o, ExecType::Replaced);
    }
    void finish(Ord& o) noexcept {  // terminal at the venue
        if (!o.alive) return;
        o.alive = false;
        // The domain's state machine accepts Rejected, not Cancelled, while a replace is pending; both mean "gone".
        if (o.dom == Dom::New || o.dom == Dom::Replace) push(o, ExecType::Rejected);
        else if (o.dom != Dom::None) push(o, ExecType::Cancelled);  // ignored if the last fill already closed it
        retire(o);
    }
    void retire(Ord& o) noexcept {
        o.alive = false; o.leaves = 0; o.wait = Wait::Nothing; o.need_status = o.want_cancel = false; o.dom = Dom::None;
        std::erase(live_, o.id);
    }
    void acknowledge(Ord& o) noexcept {
        o.known = true;
        if (o.wait == Wait::New) o.wait = Wait::Nothing;
        if (o.dom != Dom::New) return;
        o.dom = Dom::Live;
        push(o, ExecType::Ack);
    }

    void book(Ord& o, std::int64_t px, std::int64_t qty, bool taker) noexcept {
        o.cum += qty;
        o.value += px * qty;
        const std::int64_t fee = (taker ? cfg_.fees.taker_fee_e4 : cfg_.fees.maker_fee_e4) + cfg_.fees.regulatory_e4(o.side, Price{px});
        position_.on_fill(o.side, Price{px}, Qty{qty}, fee);
        cash_ -= sign(o.side) * px * qty;
        if (o.dom == Dom::New) acknowledge(o);  // traded before it was acknowledged
        if (o.leaves == 0) o.told_done = true;
        push(OrderId{o.id}, ExecType::Fill, o.side, Price{px}, Qty{qty}, Qty{o.leaves}, taker);
        if (!o.alive) set_trouble("a fill arrived for an order that was finished");
    }

    // Brings the position up to CumQty. Returns false if the report contradicts what we know.
    bool absorb(Ord& o, const Message& m, std::int64_t cum, std::int64_t leaves) noexcept {
        if (cum < o.cum) return false;
        o.leaves = leaves;
        if (cum == o.cum) return true;
        const std::int64_t missing = cum - o.cum;
        const auto last_q = parse_qty(m.get(tag::LastQty));
        bool exact = true;
        const auto last_px = parse_e4(m.get(tag::LastPx), &exact);
        const bool taker = m.ch(tag::LastLiquidityInd) == '2';
        const char et = m.ch(tag::ExecType);
        if (et == 'F' && last_q && last_px && *last_q == missing && *last_px > 0) {
            if (!exact) ++inexact_;  // sub-0.0001 price: shares are right, cash is off by less than 0.0001 a share
            book(o, *last_px, missing, taker);
            return true;
        }
        // A fill we were never told about. AvgPx x CumQty gives its value; the remainder goes into one share's price.
        // Eight decimals make the sum exact to 0.0001 for any order of fewer than 10,000 shares.
        const auto avg = parse_fixed<8>(m.get(tag::AvgPx), &exact);
        if (!avg || *avg <= 0) { ++recovered_fills_; book(o, o.price, missing, false); set_trouble("a fill was recovered without its price"); return true; }
        const std::int64_t value = std::max<std::int64_t>(std::llround(static_cast<long double>(*avg) * static_cast<long double>(cum) / 10'000.0L) - o.value, missing);
        ++recovered_fills_;
        const std::int64_t px = value / missing, rest = value - px * missing;
        if (rest != 0) {
            const std::int64_t keep = o.leaves;
            o.leaves += missing - rest;
            book(o, px + 1, rest, false);
            o.leaves = keep;
        }
        if (missing != rest) book(o, px, missing - rest, false);
        return true;
    }

    void on_execution(const Message& m) noexcept {
        const char et = m.ch(tag::ExecType), st = m.ch(tag::OrdStatus);
        const bool mass = et == 'I' && m.has(tag::MassStatusReqID);
        if (mass) {
            const bool current = parse_uint(m.get(tag::MassStatusReqID)) == mass_id_;
            const bool none = m.get(tag::TotNumReports) == "0";
            if (current && (none || m.yes(tag::LastRptRequested))) all_done_ = true;
            if (none) return;
        }
        const auto cum = parse_qty(m.get(tag::CumQty)), leaves = parse_qty(m.get(tag::LeavesQty));
        if (et == 0 || st == 0 || !cum || !leaves || !m.has(tag::Side)) {
            if (!rebuilding_) session_->business_reject(m, 5, "ExecType, OrdStatus, Side, CumQty and LeavesQty are required");
            set_trouble("an execution report could not be read");
            return;
        }
        std::uint64_t id = 0;
        unsigned rev = 0;
        if (!parse_id(m.get(tag::ClOrdID), id, rev) && !parse_id(m.get(tag::OrigClOrdID), id, rev)) {
            if (*leaves > 0 || et == 'F') set_trouble("the venue reports an order that is not ours");
            return;
        }
        const Side side = m.ch(tag::Side) == '1' ? Side::Buy : Side::Sell;  // 5 and 6 are short sales
        const auto symbol = m.get(tag::Symbol);
        Ord* o = find(id);
        if (o == nullptr) { unknown_order(m, id, rev, side, *cum, *leaves); return; }
        if (o->side != side || (symbol.data() != nullptr && symbol != cfg_.symbol)) { set_trouble("an execution report contradicts our order"); return; }
        if (const auto v = m.get(tag::OrderID); clean(v) && v.size() < o->venue_id.size() && v != "NONE") { o->venue_id = {}; std::memcpy(o->venue_id.data(), v.data(), v.size()); }

        if (et == 'H' || et == 'G' || et == 'D') { set_trouble("the venue cancelled, corrected or restated a trade or order"); return; }
        if (!o->alive) {  // finished: only news about fills matters
            if (*cum > o->cum) (void)absorb(*o, m, *cum, 0);
            else if (*leaves > 0 && et == 'I') set_trouble("the venue still holds an order we believed finished");
            else ++repeated_;
            return;
        }
        if (et == 'I' && st == '8' && *cum == 0) { o->wait = Wait::Nothing; finish(*o); return; }  // the venue never had it
        if (*cum < o->cum) { if (et == 'F') { ++repeated_; return; } set_trouble("the venue reports fewer shares traded than before"); return; }
        if (et == 'F' && *cum == o->cum) { ++repeated_; return; }
        const bool done = et == '4' || et == '8' || et == 'C' || et == '3' || (et != 'F' && et != '5' && (st == '4' || st == '8' || st == 'C' || st == '3' || st == '2'));
        // A replace that succeeded while its answer was lost shows up as the new ClOrdID in a status report.
        const bool replaced = et == '5' || (et == 'I' && o->before_status == Wait::Replace && o->wait == Wait::Status && rev == o->rev && rev != o->ok_rev && !done);
        if (!absorb(*o, m, *cum, done ? 0 : *leaves)) return;
        if (!o->alive) return;
        if (done) { finish(*o); return; }
        if (replaced) {
            const auto px = parse_e4(m.get(tag::Price));
            const auto total = parse_qty(m.get(tag::OrderQty));
            o->price = px && *px > 0 ? *px : o->want_price;
            o->total = total ? *total : o->cum + o->leaves;
            o->ok_rev = rev;
            refused_replaces_ = 0;
            if (o->wait == Wait::Replace || o->wait == Wait::Status) o->wait = Wait::Nothing;
            if (o->dom == Dom::Replace && o->leaves > 0) { o->dom = Dom::Live; push(*o, ExecType::Replaced); }
            else if (o->dom == Dom::Live) set_trouble("the venue replaced an order nobody asked it to");
        } else if (et == '0') {
            acknowledge(*o);
        } else if (et == 'I') {
            if (o->wait == Wait::Status) {
                if (st == 'E' || st == 'A' || st == '6') { o->wait = o->before_status; o->asked = session_ != nullptr ? session_->now() : 0; return; }  // still being worked on
                o->wait = Wait::Nothing;
                acknowledge(*o);
                restore_old(*o);  // it never got the replace
                if (o->cancelling) o->want_cancel = true;  // nor the cancel
            } else if (!mass) acknowledge(*o);
        }
        if (o->leaves == 0) {  // filled; normally the last fill report has told the market maker already
            if (o->told_done) retire(*o); else finish(*o);
        }
    }

    void unknown_order(const Message& m, std::uint64_t id, unsigned rev, Side side, std::int64_t cum, std::int64_t leaves) noexcept {
        // Our ClOrdID, but not in our store: the store was lost, or the order is older than we remember.
        if (leaves == 0 && (cum == 0 || id <= last_id_)) return;  // long finished, out of our memory
        set_trouble("the venue holds an order of ours that our records do not show");
        Ord& o = orders_[id % kSlots];
        if (leaves == 0 || o.alive || live_.size() >= 256) return;
        o = Ord{};
        o.id = id; o.side = side; o.cum = cum; o.leaves = leaves; o.total = cum + leaves; o.rev = o.ok_rev = rev; o.known = o.alive = o.want_cancel = true;
        o.price = parse_e4(m.get(tag::Price)).value_or(0);
        o.value = parse_e4(m.get(tag::AvgPx)).value_or(0) * cum;
        last_id_ = std::max(last_id_, id);
        live_.push_back(id);
    }

    void on_cancel_reject(const Message& m) noexcept {
        std::uint64_t id = 0;
        unsigned rev = 0;
        if (!parse_id(m.get(tag::ClOrdID), id, rev)) return;
        Ord* o = find(id);
        if (o == nullptr || !o->alive || rev != o->rev) return;  // about a request that is settled
        refused(*o, m.ch(tag::CxlRejResponseTo) == '2' ? Wait::Replace : Wait::Cancel, m.ch(tag::CxlRejReason) == '1' && m.get(tag::CxlRejReason).size() == 1);
    }
    void on_business_reject(const Message& m) noexcept {
        const auto type = m.get(tag::RefMsgType);
        if (type == "AF") { all_done_ = true; return; }
        std::uint64_t id = 0;
        unsigned rev = 0;
        if (!parse_id(m.get(tag::BusinessRejectRefID), id, rev)) { set_trouble("the venue refused a message"); return; }
        Ord* o = find(id);
        if (o == nullptr || !o->alive) return;
        if (type == "H") { set_trouble("the venue refused an order status request"); return; }
        refused(*o, type == "D" ? Wait::New : type == "G" ? Wait::Replace : Wait::Cancel, false);
    }
    // The venue did not carry out a request. `ask`: it does not know the order, so find out what became of it.
    void refused(Ord& o, Wait what, bool ask) noexcept {
        if (what == Wait::New) { if (!o.known) { o.wait = Wait::Nothing; finish(o); } return; }
        if (o.wait == what) o.wait = Wait::Nothing;
        if (ask) o.need_status = true;
        if (what == Wait::Replace) {
            if (++refused_replaces_ > cfg_.max_refused_replaces) set_trouble("the venue keeps refusing replaces");
            restore_old(o);
            return;
        }
        if (++o.tries > cfg_.max_tries) { set_trouble("the venue keeps refusing to cancel an order"); return; }
        o.want_cancel = true;
        o.not_before = (session_ != nullptr ? session_->now() : 0) + (cfg_.retry_ns << std::min(o.tries - 1, 10));
    }

    // ---- reading our own requests back from the store ---------------------------------------------------------------
    void replay_request(const Message& m) noexcept {
        std::uint64_t id = 0;
        unsigned rev = 0;
        const auto type = m.type();
        if (type == "AF") { mass_id_ = std::max(mass_id_, parse_uint(m.get(tag::MassStatusReqID)).value_or(0)); return; }
        if ((type != "D" && type != "F" && type != "G") || !parse_id(m.get(tag::ClOrdID), id, rev)) return;
        const auto q = parse_qty(m.get(tag::OrderQty)), px = parse_e4(m.get(tag::Price));
        if (type == "D") {
            Ord* slot = q && px ? claim(id) : nullptr;
            if (slot == nullptr) { set_trouble("the message store does not make sense"); return; }
            *slot = Ord{};
            slot->id = id; slot->side = m.ch(tag::Side) == '1' ? Side::Buy : Side::Sell; slot->price = *px; slot->total = slot->leaves = *q;
            slot->rev = 1; slot->dom = Dom::New; slot->wait = Wait::New; slot->alive = true;
            live_.push_back(id);
            return;
        }
        Ord* o = find(id);
        if (o == nullptr) return;
        o->rev = std::max(o->rev, rev);
        if (type == "G") { o->want_price = px.value_or(0); o->want_total = q.value_or(0); o->dom = Dom::Replace; o->wait = Wait::Replace; }
        else { o->dom = Dom::Cancel; o->wait = Wait::Cancel; }
    }

    GatewayConfig cfg_;
    Session* session_{nullptr};
    std::vector<Ord> orders_;
    std::vector<std::uint64_t> live_;
    std::vector<ExecutionReport> out_;
    std::size_t head_{0}, tail_{0}, orphans_at_start_{0};
    Position position_;
    std::int64_t cash_{0}, all_asked_{0};
    std::uint64_t last_id_{0}, mass_id_{0}, recovered_fills_{0}, repeated_{0}, inexact_{0};
    int refused_replaces_{0}, all_tries_{0};
    bool logged_on_{false}, recovering_{true}, asked_all_{false}, all_done_{false}, rebuilding_{false};
    const char* trouble_{nullptr};
    Message rebuild_;
};

static_assert(OrderGateway<FixOrderGateway>);

}  // namespace qa::fix
