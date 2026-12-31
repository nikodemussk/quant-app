// Market Data context: one order-book event as the venue reported it, independent of feed format.
// ITCH and LOBSTER adapters both translate into this, so the simulated venue and the replay
// session never depend on a particular feed.
#pragma once

#include <cstdint>

#include "domain/shared_kernel/types.hpp"

namespace qa {

enum class MarketEventType : std::uint8_t {
    Submit = 1,         // a displayed limit order joined the book
    PartialCancel = 2,  // part of a resting order was cancelled
    Delete = 3,         // the rest of a resting order was cancelled
    Execute = 4,        // a displayed resting order traded
    ExecuteHidden = 5,  // a non-displayed resting order traded
    Cross = 6,          // auction print
    Halt = 7            // trading halted or paused
};

// The official print of an auction. Reported apart from MarketEvent: it changes no book.
struct AuctionCross {
    Timestamp ts;
    char type;      // 'O' opening, 'C' closing, 'H' halt or IPO, 'I' intraday
    Price price;
    Qty shares;     // both sides matched
};

struct MarketEvent {
    Timestamp ts;
    MarketEventType type;
    Side side;  // side of the resting order the event refers to
    Price price;
    Qty qty;
    std::uint64_t order_id;
    // Execute: the price it traded at if that is not the displayed `price`. Nasdaq shows some orders a tick away from
    // the price they trade at (a post-only or price-to-comply order that would lock another market).
    Price traded{Price::none()};

    [[nodiscard]] constexpr Price trade_price() const noexcept { return traded.is_none() ? price : traded; }
};

}  // namespace qa
