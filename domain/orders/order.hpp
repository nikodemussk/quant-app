// Order Management context: the lifecycle of our own orders on a venue.
// The state machine is the aggregate's invariant: an illegal transition is a bug,
// and the application trips the kill switch when one is attempted.
#pragma once

#include <array>
#include <cstdint>

#include "domain/shared_kernel/types.hpp"

namespace qa {

enum class OrderState : std::uint8_t {
    Idle, PendingNew, Live, PartiallyFilled, PendingReplace, PendingCancel, Filled, Cancelled, Rejected
};

[[nodiscard]] constexpr bool is_terminal(OrderState s) noexcept {
    return s == OrderState::Filled || s == OrderState::Cancelled || s == OrderState::Rejected;
}
[[nodiscard]] constexpr bool is_working(OrderState s) noexcept {
    return s == OrderState::Live || s == OrderState::PartiallyFilled;
}

[[nodiscard]] constexpr bool can_transition(OrderState from, OrderState to) noexcept {
    using S = OrderState;
    switch (from) {
        case S::Idle: return to == S::PendingNew;
        case S::PendingNew:  // Cancelled covers the unfilled remainder of an immediate-or-cancel order
            return to == S::Live || to == S::Rejected || to == S::PartiallyFilled || to == S::Filled ||
                   to == S::Cancelled;
        case S::Live:
        case S::PartiallyFilled:  // Cancelled: unsolicited venue cancel (IOC remainder, cancel-on-disconnect)
            return to == S::PartiallyFilled || to == S::Filled || to == S::PendingCancel || to == S::PendingReplace ||
                   to == S::Cancelled;
        case S::PendingReplace:
            return to == S::Live || to == S::PartiallyFilled || to == S::Filled || to == S::Rejected ||
                   to == S::PendingReplace;
        case S::PendingCancel: return to == S::Cancelled || to == S::PartiallyFilled || to == S::Filled;
        case S::Filled:
        case S::Cancelled:
        case S::Rejected: return to == S::PendingNew;  // slot reuse for the next order
    }
    return false;
}

// One working order per side per instrument: the market maker's resting quote.
struct Order {
    OrderId id{};
    Side side{Side::Buy};
    Price price{Price::none()};
    Qty qty{};
    Qty leaves{};
    Qty filled{};
    OrderState state{OrderState::Idle};
    Price pending_price{Price::none()};  // target of an in-flight replace
    Qty pending_qty{};
    bool cancel_chased{false};           // a cancel already follows the message in flight

    // Returns false on an illegal transition; the state is left unchanged.
    [[nodiscard]] bool transition(OrderState to) noexcept {
        if (!can_transition(state, to)) return false;
        state = to;
        return true;
    }

    [[nodiscard]] bool working() const noexcept { return is_working(state); }
    [[nodiscard]] bool in_flight() const noexcept {
        return state == OrderState::PendingNew || state == OrderState::PendingReplace ||
               state == OrderState::PendingCancel;
    }
    [[nodiscard]] bool free() const noexcept { return state == OrderState::Idle || is_terminal(state); }
};

// Venue -> us. One plain struct for every report type, carried on rings and journalled.
enum class ExecType : std::uint8_t { Ack, Fill, Replaced, Cancelled, Rejected };

struct ExecutionReport {
    Timestamp ts{};
    OrderId id{};
    ExecType type{ExecType::Ack};
    Side side{Side::Buy};
    Price price{};   // fill price, or the new price on Replaced
    Qty qty{};       // fill quantity, or new quantity on Replaced
    Qty leaves{};
    bool removed_liquidity{false};  // true when we were the aggressor (taker fee applies)
};

struct NewOrder {
    OrderId id{};
    InstrumentId instrument{};
    Side side{Side::Buy};
    Price price{};
    Qty qty{};
    bool immediate_or_cancel{false};  // marketable flatten orders only; quotes always rest
};

}  // namespace qa
