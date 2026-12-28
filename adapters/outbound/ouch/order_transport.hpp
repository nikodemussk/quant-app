// Moves bytes between an ouch::OrderClient and a TCP socket, reconnecting with the session's back-off.
//
// ORDER ENTRY IS LOOPBACK ONLY. Reaching any other host takes both the address in the network policy and
// RealOrderEntry::kIUnderstandThisSendsRealOrders, passed in code. No program in this repository does that,
// and no command-line flag or environment variable can.
#pragma once

#include <array>
#include <poll.h>
#include <sys/socket.h>

#include "adapters/outbound/ouch/order_client.hpp"
#include "platform/net_socket.hpp"

namespace qa::ouch {

enum class RealOrderEntry : std::uint8_t { kDisabled, kIUnderstandThisSendsRealOrders };

class OrderTransport {
public:
    OrderTransport(OrderClient& c, net::Endpoint to, net::Policy policy = {}, RealOrderEntry real = RealOrderEntry::kDisabled)
        : c_(c), to_(to), policy_(std::move(policy)) {
        policy_.require(to_);
        if (!to_.loopback() && real != RealOrderEntry::kIUnderstandThisSendsRealOrders)
            throw std::runtime_error("refused: order entry to a non-loopback address is disabled");
    }

    void step(std::int64_t now) {
        c_.set_now(now);
        auto& s = c_.session();
        if (!fd_) {
            if (!s.wants_connection(now)) return;
            fd_ = net::tcp_connect(to_, policy_);
            s.connecting(now);
            connected_ = false;
            if (!fd_) { s.on_closed(now); return; }
        }
        if (!connected_) {
            ::pollfd p{fd_.get(), POLLOUT, 0};
            if (::poll(&p, 1, 0) == 1) {
                if (net::connect_result(fd_.get()) != 0) { close(now); return; }
                connected_ = true;
                s.on_connected(now);
            }
        }
        if (connected_) {
            std::array<std::uint8_t, 4096> buf;
            for (int i = 0; i < 64; ++i) {
                const ssize_t n = ::recv(fd_.get(), buf.data(), buf.size(), 0);
                if (n > 0) { if (!s.on_bytes(buf.data(), static_cast<std::size_t>(n), now)) { close(now); return; } continue; }
                if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { close(now); return; }
                break;
            }
        }
        if (!s.tick(now)) { close(now); return; }
        flush(now);
    }
    // Pushes queued requests out now rather than on the next step.
    void flush(std::int64_t now) {
        auto& s = c_.session();
        while (connected_ && !s.tx().empty()) {
            const ssize_t n = ::send(fd_.get(), s.tx().data(), s.tx().size(), MSG_NOSIGNAL);
            if (n > 0) { s.consumed(static_cast<std::size_t>(n)); continue; }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) close(now);
            return;
        }
    }
    [[nodiscard]] bool connected() const noexcept { return connected_; }

private:
    void close(std::int64_t now) { fd_.reset(); connected_ = false; c_.session().on_closed(now); }

    OrderClient& c_;
    net::Endpoint to_;
    net::Policy policy_;
    net::Fd fd_;
    bool connected_{false};
};

}  // namespace qa::ouch
