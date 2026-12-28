// A pretend FIX 5.0 venue for tests and demos: keeps orders, fills them at random, answers cancels, replaces and
// status requests, and keeps its own books so both sides can be compared. Not a matching engine.
#pragma once

#include <map>
#include <random>
#include <set>
#include <string>

#include "adapters/fix/credentials.hpp"
#include "adapters/fix/session.hpp"

namespace qa::fix {

class MockVenue final : public SessionApp {
public:
    struct Rules {
        double reject_new{0}, reject_cancel{0}, reject_replace{0}, unsolicited_cancel{0};
        bool cancel_on_disconnect{false}, mass_status{true};
        std::string username, password;
    } rules;
    struct Order {
        std::string first_id, cur_id, venue_id;
        char side{'1'};
        std::int64_t price{0}, total{0}, cum{0}, value{0};
        bool open{false};
        [[nodiscard]] std::int64_t leaves() const { return open ? total - cum : 0; }
    };

    explicit MockVenue(std::uint64_t seed) : rng_(seed) {}
    void attach(Session& s) { session_ = &s; }

    std::uint64_t new_orders{0}, duplicate_ids{0}, poss_dup_orders{0}, trades{0};
    std::int64_t shares{0}, cash_e4{0};  // from the client's point of view
    std::vector<Order> orders;
    [[nodiscard]] std::size_t open_count() const { std::size_t n = 0; for (std::size_t i : open_) n += orders[i].open; return n; }
    [[nodiscard]] const std::set<std::size_t>& open_set() const { return open_; }
    [[nodiscard]] bool chance(double p) { return p > 0 && std::uniform_real_distribution<>(0, 1)(rng_) < p; }

    // Trades part or all of a random open order, sometimes a little better than its limit.
    void trade_one() {
        if (open_.empty()) return;
        Order& o = pick();
        const std::int64_t left = o.leaves(), q = chance(0.3) ? left : 1 + static_cast<std::int64_t>(rng_() % static_cast<std::uint64_t>(left));
        trade(o, q, o.price + (o.side == '1' ? -1 : 1) * static_cast<std::int64_t>(rng_() % 60));
    }
    void trade(Order& o, std::int64_t q, std::int64_t px) {
        const int s = o.side == '1' ? 1 : -1;
        o.cum += q; o.value += q * px;
        shares += s * q; cash_e4 -= s * q * px;
        ++trades;
        if (o.cum >= o.total) close(o);
        report(o, 'F', o.open ? '1' : '2', o.cur_id, {}, q, px);
    }
    void cancel_one() { if (!open_.empty() && chance(rules.unsolicited_cancel)) { Order& o = pick(); close(o); report(o, '4', '4', o.cur_id, {}); } }

    void on_logon() noexcept override {}
    void on_logout(std::string_view) noexcept override {
        if (!rules.cancel_on_disconnect) return;
        while (!open_.empty()) { Order& o = orders[*open_.begin()]; close(o); report(o, '4', '4', o.cur_id, {}); }
    }
    void on_messages_lost() noexcept override {}
    void on_not_delivered(const Message&, bool) noexcept override {}
    bool may_resend(std::string_view) noexcept override { return true; }
    bool authenticate(const Message& m) noexcept override {
        const bool ok = same_secret(m.get(tag::Username), rules.username) && same_secret(m.get(tag::Password), rules.password);
        changed_ = ok && m.has(tag::NewPassword);
        if (changed_) rules.password = m.get(tag::NewPassword);
        return ok;
    }
    void logon_fields(Encoder& e) noexcept override { if (changed_) e.num(tag::SessionStatus, 1); }

    bool on_message(const Message& m) noexcept override {
        const auto t = m.type();
        if (t == "D") new_order(m);
        else if (t == "F" || t == "G") change(m, t == "G");
        else if (t == "H") status(m);
        else if (t == "AF" && rules.mass_status) mass_status(m);
        else return t == "3" || t == "j";
        return true;
    }

private:
    Order& pick() { auto it = open_.begin(); std::advance(it, static_cast<long>(rng_() % open_.size())); return orders[*it]; }
    void close(Order& o) { o.open = false; open_.erase(static_cast<std::size_t>(&o - orders.data())); }

    void report(const Order& o, char exec, char st, std::string_view id, std::string_view orig, std::int64_t last_q = 0, std::int64_t last_px = 0,
                std::string_view mass = {}, bool last = false) {
        Encoder& e = session_->start("8", session_->now());
        e.str(tag::OrderID, o.venue_id);
        e.str(tag::ClOrdID, id);
        if (!orig.empty()) e.str(tag::OrigClOrdID, orig);
        if (!mass.empty()) { e.str(tag::MassStatusReqID, mass); e.num(tag::TotNumReports, open_.size()); if (last) e.ch(tag::LastRptRequested, 'Y'); }
        e.num(tag::ExecID, ++exec_id_);
        e.ch(tag::ExecType, exec);
        e.ch(tag::OrdStatus, st);
        e.str(tag::Symbol, "TEST");
        e.ch(tag::Side, o.side);
        e.num(tag::OrderQty, static_cast<std::uint64_t>(o.total));
        e.ch(tag::OrdType, '2');
        e.price(tag::Price, Price{o.price});
        if (exec == 'F') { e.num(tag::LastQty, static_cast<std::uint64_t>(last_q)); e.price(tag::LastPx, Price{last_px}); e.num(tag::LastLiquidityInd, 1); }
        e.num(tag::LeavesQty, static_cast<std::uint64_t>(o.leaves()));
        e.num(tag::CumQty, static_cast<std::uint64_t>(o.cum));
        if (o.cum > 0) {
            char b[40];
            const long double avg = static_cast<long double>(o.value) / static_cast<long double>(o.cum) / 10'000.0L;
            e.str(tag::AvgPx, {b, static_cast<std::size_t>(std::snprintf(b, sizeof b, "%.8Lf", avg))});
        } else e.num(tag::AvgPx, 0);
        e.time(tag::TransactTime, session_->now());
        (void)session_->commit();
    }
    static char state(const Order& o) { return o.open ? (o.cum > 0 ? '1' : '0') : o.cum >= o.total ? '2' : '4'; }

    void new_order(const Message& m) {
        const std::string id(m.get(tag::ClOrdID));
        ++new_orders;
        if (m.yes(tag::PossDupFlag)) ++poss_dup_orders;
        if (by_id_.contains(id)) { ++duplicate_ids; return; }
        const auto q = parse_qty(m.get(tag::OrderQty)), px = parse_e4(m.get(tag::Price));
        if (id.empty() || !q || !px || *q == 0 || m.get(tag::Side).size() != 1) { session_->business_reject(m, 5, "ClOrdID, Side, OrderQty and Price are required"); return; }
        Order o;
        o.first_id = o.cur_id = id; o.venue_id = "V" + std::to_string(orders.size() + 1); o.side = m.ch(tag::Side); o.price = *px; o.total = *q; o.open = true;
        orders.push_back(o);
        by_id_[id] = orders.size() - 1;
        open_.insert(orders.size() - 1);
        Order& r = orders.back();
        if (chance(rules.reject_new)) { close(r); report(r, '8', '8', id, {}); return; }
        report(r, '0', '0', id, {});
        if (m.ch(tag::TimeInForce) == '3') { if (chance(0.7)) trade(r, r.total, r.price); if (r.open) { close(r); report(r, '4', '4', id, {}); } }
    }
    void change(const Message& m, bool replace) {
        const std::string id(m.get(tag::ClOrdID)), orig(m.get(tag::OrigClOrdID));
        const auto it = by_id_.find(orig);
        if (by_id_.contains(id)) { ++duplicate_ids; return; }
        const auto q = parse_qty(m.get(tag::OrderQty)), px = parse_e4(m.get(tag::Price));
        const int why = it == by_id_.end() ? 1 : !orders[it->second].open ? 0 : chance(replace ? rules.reject_replace : rules.reject_cancel) ? 2 : replace && (!q || !px) ? 99 : -1;
        if (why >= 0) {
            Encoder& e = session_->start("9", session_->now());
            e.str(tag::OrderID, it == by_id_.end() ? "NONE" : orders[it->second].venue_id);
            e.str(tag::ClOrdID, id);
            e.str(tag::OrigClOrdID, orig);
            e.ch(tag::OrdStatus, it == by_id_.end() ? '8' : state(orders[it->second]));
            e.ch(tag::CxlRejResponseTo, replace ? '2' : '1');
            e.num(tag::CxlRejReason, static_cast<unsigned>(why));
            (void)session_->commit();
            return;
        }
        Order& o = orders[it->second];
        by_id_[id] = it->second;
        o.cur_id = id;
        if (!replace) { close(o); report(o, '4', '4', id, orig); return; }
        o.price = *px;
        o.total = std::max(*q, o.cum);  // less than already traded: nothing is left
        if (o.total == o.cum) close(o);
        report(o, '5', state(o), id, orig);
    }
    void status(const Message& m) {
        const auto it = by_id_.find(std::string(m.get(tag::ClOrdID)));
        if (it != by_id_.end()) { const Order& o = orders[it->second]; report(o, 'I', state(o), o.cur_id, {}); return; }
        Order none;
        none.venue_id = "NONE"; none.side = m.ch(tag::Side);
        report(none, 'I', '8', m.get(tag::ClOrdID), {});
    }
    void mass_status(const Message& m) {
        const std::string req(m.get(tag::MassStatusReqID));
        std::size_t left = open_.size();
        if (left == 0) { Order none; none.venue_id = none.cur_id = "NONE"; report(none, 'I', '8', "NONE", {}, 0, 0, req, true); return; }
        for (std::size_t i : open_) report(orders[i], 'I', state(orders[i]), orders[i].cur_id, {}, 0, 0, req, --left == 0);
    }

    Session* session_{nullptr};
    std::map<std::string, std::size_t> by_id_;
    std::set<std::size_t> open_;
    std::mt19937_64 rng_;
    std::uint64_t exec_id_{0};
    bool changed_{false};
};

}  // namespace qa::fix
