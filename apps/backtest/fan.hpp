// Fans one instrument's events out to several sessions (one per latency setting).
#pragma once

#include <vector>

#include "apps/simulation/replay.hpp"

namespace qa::backtest {

struct Fan {
    std::vector<ReplaySession*> sessions;
    void on_event(const MarketEvent& e) noexcept { for (auto* s : sessions) s->on_event(e); }
    void on_level(Side sd, Price p, Qty q) noexcept { for (auto* s : sessions) s->on_level(sd, p, q); }
    void on_level_delta(Side sd, Price p, Qty d) noexcept { for (auto* s : sessions) s->on_level_delta(sd, p, d); }
    void on_message_end(Timestamp t) noexcept { for (auto* s : sessions) s->on_message_end(t); }
    void on_cross(const AuctionCross& c) noexcept { for (auto* s : sessions) s->on_cross(c); }
    void on_feed_state(bool healthy, Timestamp t) noexcept { for (auto* s : sessions) s->on_feed_state(healthy, t); }
};

}  // namespace qa::backtest
