// Inbound adapter: a MoldUDP64 re-request client, the live counterpart of mold::RecordedRewinder.
// A request is [session:10][sequence:8][count:2]; the server answers with ordinary MoldUDP64 packets.
// Requests go out in chunks and are retried on a timer, since both directions can lose packets. It gives up
// after a number of tries without progress, and the caller then stays in the gap (fail closed).
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <sys/socket.h>
#include <vector>

#include "adapters/inbound/moldudp64/moldudp64.hpp"
#include "platform/net_socket.hpp"

namespace qa::mold {

class UdpRewinder {
public:
    struct Config {
        std::uint64_t max_gap{2'000'000};    // refuse larger holes: a jump that big is garbage or a lost day
        std::size_t max_bytes{64U << 20};
        std::uint16_t chunk{500};
        std::int64_t retry_ns{20'000'000};
        int max_tries{100};                  // without progress
    };
    UdpRewinder(net::Fd fd, Config cfg) : fd_(std::move(fd)), cfg_(cfg) {}

    void set_session(const std::array<std::uint8_t, 10>& s) noexcept { session_ = s; }

    // ---- Rewinder port -------------------------------------------------------------------
    void request(std::uint64_t first, std::uint64_t count, Timestamp) {
        first_ = next_ = first;
        end_ = first + count;
        bytes_.clear();
        lens_.clear();
        failed_ = count > cfg_.max_gap;
        tries_ = 0;
        due_ = 0;  // send on the next step
        ++requests_;
    }
    [[nodiscard]] bool ready(Timestamp) const noexcept { return failed_ || next_ == end_; }
    template <class F>
    bool fetch(F&& deliver) {
        if (failed_) return false;
        std::size_t off = 0;
        for (std::size_t i = 0; i < lens_.size(); ++i) { deliver(first_ + i, bytes_.data() + off, lens_[i]); off += lens_[i]; }
        bytes_.clear();
        lens_.clear();
        first_ = end_;
        return true;
    }

    // Reads answers and sends or repeats requests; call it whenever the loop wakes up.
    void step(std::int64_t now_ns) {
        std::array<std::uint8_t, 65'536> buf;
        for (int i = 0; i < 1024; ++i) {
            const ssize_t n = ::recv(fd_.get(), buf.data(), buf.size(), 0);
            if (n < 0) break;
            if (!failed_ && next_ < end_) on_answer(buf.data(), static_cast<std::size_t>(n));
        }
        if (failed_ || next_ >= end_) return;
        if (next_ == chunk_end_) due_ = 0;  // this chunk is complete: ask for the next at once
        if (now_ns < due_) return;
        if (next_ != last_asked_) { tries_ = 0; last_asked_ = next_; }
        if (++tries_ > cfg_.max_tries) { failed_ = true; return; }
        const std::uint16_t n = static_cast<std::uint16_t>(std::min<std::uint64_t>(cfg_.chunk, end_ - next_));
        std::array<std::uint8_t, 20> q{};
        std::memcpy(q.data(), session_.data(), 10);
        for (int i = 0; i < 8; ++i) q[10 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(next_ >> (56 - 8 * i));
        q[18] = static_cast<std::uint8_t>(n >> 8);
        q[19] = static_cast<std::uint8_t>(n);
        (void)!::send(fd_.get(), q.data(), q.size(), MSG_NOSIGNAL);
        chunk_end_ = next_ + n;
        due_ = now_ns + cfg_.retry_ns;
    }
    [[nodiscard]] int fd() const noexcept { return fd_.get(); }
    [[nodiscard]] bool busy() const noexcept { return !failed_ && next_ < end_; }
    [[nodiscard]] std::uint64_t requests() const noexcept { return requests_; }

    void on_answer(const std::uint8_t* p, std::size_t n) {
        if (n < kHeader || std::memcmp(p, session_.data(), 10) != 0) return;
        const std::uint64_t seq = itch::be64(p + 10);
        const std::uint16_t count = itch::be16(p + 18);
        if (seq == 0 || seq > kMaxSequence || count == kEndOfSession) return;
        std::size_t off = kHeader;
        for (std::uint64_t i = 0; i < count; ++i) {
            if (off + 2 > n) return;
            const std::size_t len = itch::be16(p + off);
            if (off + 2 + len > n) return;
            if (seq + i == next_ && next_ < end_) {
                if (bytes_.size() + len > cfg_.max_bytes) { failed_ = true; return; }
                bytes_.insert(bytes_.end(), p + off + 2, p + off + 2 + len);
                lens_.push_back(static_cast<std::uint16_t>(len));
                ++next_;
            }
            off += 2 + len;
        }
    }

private:
    net::Fd fd_;
    Config cfg_;
    std::array<std::uint8_t, 10> session_{};
    std::uint64_t first_{0}, next_{0}, end_{0}, chunk_end_{0}, last_asked_{0}, requests_{0};
    std::vector<std::uint8_t> bytes_;
    std::vector<std::uint16_t> lens_;
    bool failed_{false};
    int tries_{0};
    std::int64_t due_{0};
};

}  // namespace qa::mold
