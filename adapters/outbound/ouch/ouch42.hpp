// Outbound adapter: Nasdaq OUCH 4.2 "Enter Order" encoding.
// A template message is pre-filled once per instrument and side; sending an order only
// patches the token, shares and price fields (big-endian) into a pre-allocated buffer.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "domain/orders/order.hpp"

namespace qa::ouch {

// OUCH 4.2 Enter Order: type(1) token(14) side(1) shares(4) stock(8) price(4) tif(4) firm(4)
// display(1) capacity(1) iso(1) min_qty(4) cross(1) customer(1) = 49 bytes.
inline constexpr std::size_t kEnterOrderLen = 49;

inline void put_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v >> 24); p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8);  p[3] = static_cast<std::uint8_t>(v);
}

class EnterOrderEncoder {
public:
    EnterOrderEncoder(std::string_view stock, std::string_view firm) {
        tmpl_.fill(' ');
        tmpl_[0] = 'O';
        std::memcpy(&tmpl_[20], stock.data(), stock.size() < 8 ? stock.size() : 8);
        put_be32(&tmpl_[32], 99'998);  // time in force: day (market hours)
        std::memcpy(&tmpl_[36], firm.data(), firm.size() < 4 ? firm.size() : 4);
        tmpl_[40] = 'Y';               // displayed
        tmpl_[41] = 'P';               // principal capacity
        tmpl_[42] = 'N';               // not an intermarket sweep
        put_be32(&tmpl_[43], 0);       // no minimum quantity
        tmpl_[47] = 'N';               // no cross
        tmpl_[48] = 'R';               // customer type
    }

    // Writes the message into out (49 bytes). Token is the order id in decimal, right-aligned.
    void encode(const NewOrder& o, std::uint8_t* out) const noexcept {
        std::memcpy(out, tmpl_.data(), kEnterOrderLen);
        std::uint64_t id = o.id.v;
        for (int i = 14; i >= 1 && id != 0; --i) { out[i] = static_cast<std::uint8_t>('0' + id % 10); id /= 10; }
        out[15] = o.side == Side::Buy ? 'B' : 'S';
        put_be32(out + 16, static_cast<std::uint32_t>(o.qty.v));
        put_be32(out + 28, static_cast<std::uint32_t>(o.price.v));
    }

private:
    std::array<std::uint8_t, kEnterOrderLen> tmpl_{};
};

// A gateway that only encodes into a send buffer: the hot path up to the socket write.
// Used by the latency benchmark, where no network is involved.
class EncodeOnlyGateway {
public:
    explicit EncodeOnlyGateway(std::string_view stock) : enc_(stock, "QAPP") {}
    bool send(const NewOrder& o, Timestamp) noexcept { enc_.encode(o, buf_.data()); ++sent_; return true; }
    bool cancel(OrderId, Timestamp) noexcept { ++sent_; return true; }
    bool replace(OrderId id, Price px, Qty q, Timestamp t) noexcept {
        return send(NewOrder{id, {}, Side::Buy, px, q, false}, t);
    }
    [[nodiscard]] std::uint64_t sent() const noexcept { return sent_; }
    [[nodiscard]] const std::uint8_t* last() const noexcept { return buf_.data(); }

private:
    EnterOrderEncoder enc_;
    alignas(64) std::array<std::uint8_t, 64> buf_{};
    std::uint64_t sent_{0};
};

}  // namespace qa::ouch
