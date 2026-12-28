// Joins a market maker to the FIX gateway: hands over execution reports, stops quoting while order entry is down or
// recovering, and trips the kill switch when the gateway finds something only a person can settle.
#pragma once

#include "adapters/fix/order_gateway.hpp"

namespace qa::fix {

template <class MarketMakerT>
class TradingLoop {
public:
    TradingLoop(MarketMakerT& mm, FixOrderGateway& gw) : mm_(mm), gw_(gw) {}

    void run(Timestamp now) noexcept {
        gw_.poll(now.ns);
        ExecutionReport r;
        while (gw_.pop(r)) mm_.on(r);
        if (gw_.trouble() != nullptr && !mm_.killed()) mm_.trip_kill_switch(now);
        if (const bool ready = gw_.ready(); ready != ready_) { ready_ = ready; mm_.enable(ready, now); }
    }

private:
    MarketMakerT& mm_;
    FixOrderGateway& gw_;
    bool ready_{false};
};

}  // namespace qa::fix
