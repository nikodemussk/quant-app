// Quoting context: what our place in a price level's queue is worth.
//
// QueueTracker   estimates how many shares stand in front of one of our orders, from public information only:
//                the displayed size when the venue's acknowledgement reaches us, then every cancel and execution
//                of an order that was already there. It needs no table of order ids: Nasdaq hands out order
//                reference numbers in increasing order, so an order is ahead of us exactly when its reference is
//                not above the highest one seen when we joined. (An assumption about the venue; one that numbers
//                orders differently needs an id table instead.) O(1) per event, no allocation.
// resting_value  expected profit per share of leaving an order where it is, in Price units (USD x 10^4).
//
// The value model. Two queues race: the shares in front of us (ahead) against the other side's touch (opposite).
// With order flow that hits both queues alike, the chance that the first n shares on our side go before the
// opposite touch does is about opposite / (opposite + n). So
//     P(fill)  = opposite / (opposite + ahead)          our turn comes before the price moves away
//     P(clear) = opposite / (opposite + total)          the whole level goes, and the price moves through us
// total >= ahead, so P(clear) <= P(fill). A fill that is not followed by a clear earns the distance to the
// reservation price (gross) plus fees (net_fee, positive = we are paid). A fill followed by a clear earns the
// fees but loses `adverse`, how far beyond our price fair value then sits:
//     value = P(fill) x (gross + net_fee) - P(clear) x (gross + adverse)
// Being first in a long queue is therefore worth the most, and being last in any queue the least.
#pragma once

#include <algorithm>
#include <cstdint>

#include "domain/market_data/market_event.hpp"
#include "domain/orders/order.hpp"

namespace qa {

struct QueueValuePolicy {
    bool hold{false};             // keep a resting order when its place is worth more than the re-priced quote
    double hold_margin_ticks{0.0};   // re-price only when that gains more than this over holding
    bool gate{false};             // pull (or don't send) a quote whose expected loss exceeds max_loss_ticks
    double max_loss_ticks{0.0};
    double adverse_ticks{0.5};    // where fair value sits beyond our price once the level clears
    int max_behind_ticks{3};      // an order further than this behind the touch has no queue value worth keeping
    bool observe{false};          // track queue position without acting on it (research)
    [[nodiscard]] constexpr bool acts() const noexcept { return hold || gate; }
    [[nodiscard]] constexpr bool tracks() const noexcept { return acts() || observe; }
};

class QueueTracker {
public:
    // The venue confirmed our order at the back of a level where other traders show `others`.
    void on_joined(OrderId id, Side side, Price px, Qty others, std::uint64_t last_order_ref) noexcept {
        id_ = id;
        side_ = side;
        price_ = px;
        ahead_ = std::max<std::int64_t>(others.v, 0);
        last_ref_ = last_order_ref;
        valid_ = true;
    }
    void on_own_fill(OrderId id) noexcept { if (valid_ && id == id_) ahead_ = 0; }  // we trade only at the front

    // A market event, before or after the book reflects it.
    void on_event(const MarketEvent& e) noexcept {
        if (!valid_ || e.side != side_) return;
        switch (e.type) {
            case MarketEventType::Execute:
                if (side_ == Side::Buy ? e.trade_price() > price_ : e.trade_price() < price_) {
                    // Displayed at our price, traded at a better one: it says nothing about the orders in front of it.
                    if (e.price == price_ && e.order_id <= last_ref_) ahead_ = std::max<std::int64_t>(0, ahead_ - e.qty.v);
                } else if (e.price == price_) {
                    // An order from behind us trading means everything ahead is gone (our fill report is on its way).
                    ahead_ = e.order_id <= last_ref_ ? std::max<std::int64_t>(0, ahead_ - e.qty.v) : 0;
                } else if (side_ == Side::Buy ? e.price < price_ : e.price > price_) {
                    ahead_ = 0;
                }
                break;
            case MarketEventType::PartialCancel:
            case MarketEventType::Delete:
                if (e.price == price_ && e.order_id <= last_ref_) ahead_ = std::max<std::int64_t>(0, ahead_ - e.qty.v);
                break;
            default: break;
        }
    }

    [[nodiscard]] bool tracks(OrderId id, Price px) const noexcept { return valid_ && id == id_ && px == price_; }
    [[nodiscard]] std::int64_t ahead() const noexcept { return ahead_; }

private:
    OrderId id_{};
    Side side_{Side::Buy};
    Price price_{Price::none()};
    std::int64_t ahead_{0};
    std::uint64_t last_ref_{0};
    bool valid_{false};
};

struct QueueView {
    std::int64_t ahead{0};     // shares that must go before us: better prices, plus those in front at our price
    std::int64_t total{0};     // all other shares at our price or better
    std::int64_t opposite{0};  // the other side's touch
};

[[nodiscard]] inline double resting_value(const QueueView& q, double gross, double net_fee, double adverse) noexcept {
    const double opp = static_cast<double>(std::max<std::int64_t>(q.opposite, 1));
    const double total = static_cast<double>(std::max<std::int64_t>(q.total, 0));
    const double ahead = std::clamp(static_cast<double>(q.ahead), 0.0, total);
    return opp / (opp + ahead) * (gross + net_fee) - opp / (opp + total) * (gross + adverse);
}

}  // namespace qa
