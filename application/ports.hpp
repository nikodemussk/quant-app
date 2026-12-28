// Driven ports, expressed as C++20 concepts. Adapters are chosen as template
// arguments in a composition root, so the compiler inlines straight through them:
// the hexagon's boundary exists in the source and the dependency graph, not at runtime.
#pragma once

#include <concepts>
#include <cstdint>

#include "domain/orders/order.hpp"

namespace qa {

template <class G>
concept OrderGateway = requires(G g, const NewOrder& o, OrderId id, Price px, Qty q, Timestamp t) {
    { g.send(o, t) } noexcept -> std::same_as<bool>;
    { g.cancel(id, t) } noexcept -> std::same_as<bool>;
    { g.replace(id, px, q, t) } noexcept -> std::same_as<bool>;
};

template <class C>
concept Clock = requires(const C c) {
    { c.now() } noexcept -> std::same_as<Timestamp>;
};

enum class JournalKind : std::uint8_t {
    OrderSent, ReplaceSent, CancelSent, Ack, Fill, Replaced, Cancelled, Rejected, RiskBreach, KillSwitch, FeedGap, FeedRecovered, ParamsChanged, Overlay
};

struct JournalEvent {
    Timestamp ts{};
    JournalKind kind{};
    Side side{};
    std::uint8_t detail{0};  // risk verdict code, liquidity flag, ...
    OrderId id{};
    Price price{};
    Qty qty{};
};

template <class J>
concept EventJournal = requires(J j, const JournalEvent& e) {
    { j.record(e) } noexcept;
};

}  // namespace qa
