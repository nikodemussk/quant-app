// Outbound adapter: SoupBinTCP 3.00, the session layer under OUCH.
//
// Packet: [length:2][type:1][payload:length-1]. The server's sequenced packets ('S') are numbered implicitly from
// the sequence the login was accepted at; after a drop the client logs in again asking for the next one it needs,
// and the server replays from there. Client-to-server packets are NOT sequenced: whatever was in flight when the
// connection died may or may not have arrived. The order layer (ouch/order_client.hpp) deals with that.
//
// SoupBinTCP is plaintext, password included. It belongs on a private cross-connect or inside a VPN/TLS tunnel.
//
// This file is transport-agnostic: bytes in, bytes out, time passed in. The owner moves bytes to a socket.
// Every length is checked before use, and all buffers are bounded; anything unexpected closes the connection.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch50.hpp"
#include "platform/credentials.hpp"

namespace qa::soup {

inline constexpr std::size_t kMaxPayload = 1024;       // far above any OUCH message; larger means a broken peer
inline constexpr std::size_t kMaxOutbound = 64 * 1024;  // unsent bytes before the connection counts as stuck

// Splits a byte stream into packets. feed() returns false on a protocol error; the connection must then close.
class Framer {
public:
    // handler: bool(char type, const std::uint8_t* payload, std::size_t len); returning false stops with an error.
    template <class H>
    bool feed(const std::uint8_t* p, std::size_t n, H&& handler) {
        while (n > 0) {
            const std::size_t want = have_ < 2 ? 2 - have_ : 2 + itch::be16(buf_.data()) - have_;
            const std::size_t take = std::min(want, n);
            std::memcpy(buf_.data() + have_, p, take);
            have_ += take;
            p += take;
            n -= take;
            if (have_ < 2) return true;
            const std::size_t len = itch::be16(buf_.data());
            if (len == 0 || len > 1 + kMaxPayload) return false;  // checked before any of the body is buffered
            if (have_ < 2 + len) continue;
            have_ = 0;
            if (!handler(static_cast<char>(buf_[2]), buf_.data() + 3, len - 1)) return false;
        }
        return true;
    }
    void reset() noexcept { have_ = 0; }

private:
    std::array<std::uint8_t, 2 + 1 + kMaxPayload> buf_{};
    std::size_t have_{0};
};

inline void append_packet(std::vector<std::uint8_t>& out, char type, const std::uint8_t* payload, std::size_t len) {
    const std::size_t at = out.size();
    out.resize(at + 3 + len);
    out[at] = static_cast<std::uint8_t>((len + 1) >> 8);
    out[at + 1] = static_cast<std::uint8_t>(len + 1);
    out[at + 2] = static_cast<std::uint8_t>(type);
    if (len > 0) std::memcpy(out.data() + at + 3, payload, len);
}

// Sequence numbers travel as ASCII, right-aligned, space-padded, 20 wide. Returns false on anything else.
inline bool parse_seq(const std::uint8_t* p, std::uint64_t& v) noexcept {
    std::size_t i = 0;
    while (i < 20 && p[i] == ' ') ++i;
    if (i == 20) return false;
    v = 0;
    for (; i < 20; ++i) {
        if (p[i] < '0' || p[i] > '9' || v > (std::uint64_t{1} << 59)) return false;
        v = v * 10 + (p[i] - '0');
    }
    return true;
}
inline void put_seq(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 19; i >= 0; --i) {
        p[i] = v != 0 || i == 19 ? static_cast<std::uint8_t>('0' + v % 10) : static_cast<std::uint8_t>(' ');
        v /= 10;
    }
}

struct ClientConfig {
    std::int64_t heartbeat_ns{1'000'000'000};
    std::int64_t timeout_ns{15'000'000'000};       // no byte from the server for this long: dead
    std::int64_t backoff_min_ns{100'000'000};
    std::int64_t backoff_max_ns{10'000'000'000};
    int max_bad_at_same_seq{3};                    // a message we can't use, replayed this often: stop, don't loop
};

enum class State : std::uint8_t { Idle, Connecting, LoggingIn, Active, Halted };

// Handler:
//   bool on_sequenced(const std::uint8_t*, std::size_t)  false = undecodable; the connection is dropped
//   void on_login(std::int64_t now)     sequenced data from the resume point follows
//   void on_server_idle(std::int64_t now)  a heartbeat: the server had nothing left to send
//   void on_disconnect(std::int64_t now)
template <class Handler>
class ClientSession {
public:
    ClientSession(Handler& h, const Credentials& c, ClientConfig cfg) : h_(h), cred_(c), cfg_(cfg) { session_.fill(' '); }

    // The owner should open a transport when this is true, then call connecting().
    [[nodiscard]] bool wants_connection(std::int64_t now) const noexcept { return state_ == State::Idle && now >= retry_at_ && !ended_; }
    void connecting(std::int64_t now) noexcept { state_ = State::Connecting; last_rx_ = last_tx_ = now; }

    void on_connected(std::int64_t now) {
        if (state_ != State::Connecting) return;
        framer_.reset();
        tx_.clear();
        std::array<std::uint8_t, 46> m;
        m.fill(' ');
        std::memcpy(m.data(), cred_.user().data(), cred_.user().size());
        std::memcpy(m.data() + 6, cred_.password().data(), cred_.password().size());
        std::memcpy(m.data() + 16, session_.data(), 10);  // blank on the first login: the current session
        put_seq(m.data() + 26, next_seq_);
        append_packet(tx_, 'L', m.data(), m.size());
        volatile std::uint8_t* w = m.data();
        for (std::size_t i = 6; i < 16; ++i) w[i] = 0;
        state_ = State::LoggingIn;
        last_rx_ = last_tx_ = now;
    }

    // Returns false when the connection must be closed (the owner then calls on_closed).
    bool on_bytes(const std::uint8_t* p, std::size_t n, std::int64_t now) {
        if (state_ != State::LoggingIn && state_ != State::Active) return false;
        last_rx_ = now;
        return framer_.feed(p, n, [&](char t, const std::uint8_t* m, std::size_t len) { return packet(t, m, len, now); });
    }

    void on_closed(std::int64_t now) {
        const bool was = state_ == State::Active;
        tx_.clear();
        framer_.reset();
        if (state_ != State::Halted) {
            state_ = State::Idle;
            retry_at_ = now + backoff_;
            backoff_ = std::min(backoff_ * 2, cfg_.backoff_max_ns);
        }
        if (was) h_.on_disconnect(now);
    }

    // Heartbeats and timeouts. Returns false when the connection must be closed.
    bool tick(std::int64_t now) {
        if (state_ == State::Idle) return true;
        if (state_ == State::Halted) return false;
        if (now - last_rx_ > cfg_.timeout_ns || tx_.size() > kMaxOutbound) return false;
        if (state_ == State::Active && now - last_tx_ >= cfg_.heartbeat_ns) { append_packet(tx_, 'R', nullptr, 0); last_tx_ = now; }
        return true;
    }

    // Application data; false when there is no session to send it on.
    bool send(const std::uint8_t* p, std::size_t n, std::int64_t now) {
        if (state_ != State::Active || n > kMaxPayload || tx_.size() + n + 3 > kMaxOutbound) return false;
        append_packet(tx_, 'U', p, n);
        last_tx_ = now;
        return true;
    }
    void logout() { if (state_ == State::Active) append_packet(tx_, 'O', nullptr, 0); ended_ = true; }
    void halt(const char* why) { state_ = State::Halted; if (reason_.empty()) reason_ = why; }

    // Bytes waiting for the socket, and how many of them it took.
    [[nodiscard]] const std::vector<std::uint8_t>& tx() const noexcept { return tx_; }
    void consumed(std::size_t n) { tx_.erase(tx_.begin(), tx_.begin() + static_cast<std::ptrdiff_t>(std::min(n, tx_.size()))); }

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] std::uint64_t next_seq() const noexcept { return next_seq_; }
    [[nodiscard]] const std::string& halt_reason() const noexcept { return reason_; }
    [[nodiscard]] std::uint64_t logins() const noexcept { return logins_; }
    [[nodiscard]] bool ended() const noexcept { return ended_; }

private:
    bool packet(char t, const std::uint8_t* m, std::size_t len, std::int64_t now) {
        switch (t) {
            case 'A': {
                std::uint64_t seq = 0;
                if (state_ != State::LoggingIn || len != 30 || !parse_seq(m + 10, seq) || seq == 0) return false;
                const bool first = logins_ == 0;
                if (!first && std::memcmp(session_.data(), m, 10) != 0) { halt("the server is on a different session: sequence numbers no longer match"); return false; }
                // A later start than we asked for means messages are lost for good; an earlier one is just repeats.
                if (seq > next_seq_) { halt("the server cannot replay the messages we missed"); return false; }
                std::memcpy(session_.data(), m, 10);
                rx_seq_ = seq;
                state_ = State::Active;
                ++logins_;
                h_.on_login(now);
                return state_ == State::Active;
            }
            case 'J':
                // Never retry a refused login by itself: that is how accounts get locked.
                if (state_ != State::LoggingIn) return false;
                halt(len == 1 && m[0] == 'A' ? "login refused: not authorised" : "login refused: session not available");
                return false;
            case 'S': {
                if (state_ != State::Active) return false;
                if (len == 0) return false;  // sequenced messages are never empty
                if (rx_seq_ < next_seq_) { ++rx_seq_; ++repeats_; return true; }
                if (!h_.on_sequenced(m, len)) {
                    // Not counted as received: after the reconnect the server sends it again.
                    bad_count_ = bad_seq_ == next_seq_ ? bad_count_ + 1 : 1;
                    bad_seq_ = next_seq_;
                    if (bad_count_ >= cfg_.max_bad_at_same_seq) halt("a sequenced message cannot be decoded");
                    return false;
                }
                ++rx_seq_;
                ++next_seq_;
                backoff_ = cfg_.backoff_min_ns;
                return state_ == State::Active;
            }
            case 'H':
                if (len != 0 || state_ != State::Active) return false;
                backoff_ = cfg_.backoff_min_ns;
                h_.on_server_idle(now);
                return state_ == State::Active;
            case 'Z': halt("the server ended the session"); return false;
            case '+': return true;                       // debug text: ignored
            case 'U': return state_ == State::Active;    // unsequenced data: nothing in OUCH uses it
            default: return false;
        }
    }

    Handler& h_;
    Credentials cred_;
    ClientConfig cfg_;
    Framer framer_;
    std::vector<std::uint8_t> tx_;
    std::array<std::uint8_t, 10> session_{};
    State state_{State::Idle};
    std::uint64_t next_seq_{1}, rx_seq_{1}, logins_{0}, repeats_{0}, bad_seq_{0};
    int bad_count_{0};
    std::int64_t last_rx_{0}, last_tx_{0}, retry_at_{0}, backoff_{cfg_.backoff_min_ns};
    bool ended_{false};
    std::string reason_;
};

}  // namespace qa::soup
