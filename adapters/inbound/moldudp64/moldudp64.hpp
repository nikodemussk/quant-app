// Inbound adapter: MoldUDP64, the sequenced UDP transport Nasdaq uses for TotalView-ITCH.
//
// Packet: session (10 bytes) | sequence number of the first message (8) | message count (2) | messages,
// each [length:2][bytes]. Count 0 is a heartbeat carrying the next expected sequence number;
// count 0xFFFF marks the end of the session.
//
// The session hands messages to the handler strictly in sequence. It also arbitrates between redundant
// lines for free: a packet whose messages were already delivered (from the other line) is dropped,
// and a partial overlap delivers only the new tail.
//
// When a sequence number jumps, the book can no longer be trusted. The session tells the handler
// (on_gap), asks the rewinder for the missing range, and holds later messages until the gap is filled;
// then it delivers the missing messages and the held ones in order and tells the handler it has
// recovered (on_recovered). The market maker pulls its quotes in between. If the rewinder cannot supply
// the range, the session stays in the gap state (on_unrecoverable): only a snapshot can rebuild the book.
//
// Handler:  on_message(const std::uint8_t*, std::size_t, Timestamp rx)
//           on_gap(std::uint64_t expected, std::uint64_t got, Timestamp)
//           on_recovered(Timestamp)  on_unrecoverable(Timestamp)
// Rewinder: request(std::uint64_t first, std::uint64_t count, Timestamp now)
//           bool ready(Timestamp now)
//           bool fetch(auto&& deliver)   // deliver(seq, const std::uint8_t*, std::size_t) for the range
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "adapters/inbound/itch/itch50.hpp"
#include "domain/shared_kernel/types.hpp"

namespace qa::mold {

inline constexpr std::size_t kHeader = 20;
inline constexpr std::uint16_t kEndOfSession = 0xFFFF;
// Messages held while a gap is being filled. Past either limit new messages are dropped (and counted): they
// become an ordinary gap after the recovery, so a stalled recovery or a hostile sender cannot exhaust memory.
inline constexpr std::size_t kMaxHeldMessages = std::size_t{1} << 20;
inline constexpr std::size_t kMaxHeldBytes = std::size_t{64} << 20;
inline constexpr std::uint64_t kMaxSequence = std::uint64_t{1} << 62;  // anything above is garbage, not a sequence number

struct SessionStats {
    std::uint64_t packets{0}, messages{0}, duplicates{0}, gaps{0}, recovered{0}, heartbeats{0}, malformed{0}, foreign_session{0}, held_dropped{0};
};

template <class Handler, class Rewinder>
class Session {
public:
    Session(Handler& h, Rewinder& r) : h_(h), r_(r) { held_.reserve(1 << 12); }

    void on_packet(const std::uint8_t* p, std::size_t n, Timestamp rx) {
        ++st_.packets;
        if (n < kHeader) { ++st_.malformed; return; }
        const std::uint64_t seq = itch::be64(p + 10);
        const std::uint16_t count = itch::be16(p + 18);
        if (seq == 0 || seq > kMaxSequence) { ++st_.malformed; return; }
        if (!have_session_) {
            std::memcpy(session_.data(), p, 10);
            have_session_ = true;
        } else if (std::memcmp(session_.data(), p, 10) != 0) {
            ++st_.foreign_session;
            return;
        }
        if (count == 0 || count == kEndOfSession) {  // heartbeat / end: seq is the next one to expect
            ++st_.heartbeats;
            if (seq > next_ && !recovering_) start_gap(seq, rx);
            poll(rx);
            return;
        }
        std::size_t off = kHeader;
        for (std::uint64_t i = 0; i < count; ++i) {
            if (off + 2 > n) { ++st_.malformed; return; }
            const std::size_t len = itch::be16(p + off);
            if (off + 2 + len > n) { ++st_.malformed; return; }
            accept(seq + i, p + off + 2, len, rx);
            off += 2 + len;
        }
        poll(rx);
    }

    // Completes a pending recovery once the rewinder's answer has arrived.
    void poll(Timestamp now) {
        if (!recovering_ || !r_.ready(now)) return;
        const bool ok = r_.fetch([&](std::uint64_t seq, const std::uint8_t* m, std::size_t len) {
            if (seq == next_) { deliver(m, len, now); ++next_; }
        });
        if (!ok || next_ < gap_end_) {
            if (!unrecoverable_) { unrecoverable_ = true; h_.on_unrecoverable(now); }
            return;
        }
        recovering_ = false;
        ++st_.recovered;
        // Release what was held, in order; a second hole among the held messages starts a new recovery.
        std::sort(held_.begin(), held_.end(), [](const Held& a, const Held& b) { return a.seq < b.seq; });
        std::size_t i = 0;
        for (; i < held_.size(); ++i) {
            const Held& m = held_[i];
            if (m.seq < next_) { ++st_.duplicates; continue; }
            if (m.seq > next_) break;
            deliver(held_bytes_.data() + m.off, m.len, now);
            ++next_;
        }
        if (i < held_.size()) {
            std::vector<Held> rest(held_.begin() + static_cast<std::ptrdiff_t>(i), held_.end());
            std::vector<std::uint8_t> bytes;
            for (auto& m : rest) {
                const std::size_t o = bytes.size();
                bytes.insert(bytes.end(), held_bytes_.begin() + static_cast<std::ptrdiff_t>(m.off),
                             held_bytes_.begin() + static_cast<std::ptrdiff_t>(m.off + m.len));
                m.off = o;
            }
            held_ = std::move(rest);
            held_bytes_ = std::move(bytes);
            start_gap(held_.front().seq, now);
            return;
        }
        held_.clear();
        held_bytes_.clear();
        h_.on_recovered(now);
    }

    [[nodiscard]] bool healthy() const noexcept { return !recovering_; }
    [[nodiscard]] std::uint64_t next_expected() const noexcept { return next_; }
    [[nodiscard]] const std::array<std::uint8_t, 10>& session_id() const noexcept { return session_; }
    [[nodiscard]] const SessionStats& stats() const noexcept { return st_; }

private:
    struct Held { std::uint64_t seq; std::size_t off, len; };

    void accept(std::uint64_t seq, const std::uint8_t* m, std::size_t len, Timestamp rx) {
        if (seq < next_) { ++st_.duplicates; return; }  // already delivered, e.g. from the other line
        if (recovering_ || seq > next_) {
            if (!recovering_) start_gap(seq, rx);
            if (held_.size() >= kMaxHeldMessages || held_bytes_.size() + len > kMaxHeldBytes) { ++st_.held_dropped; return; }
            held_.push_back(Held{seq, held_bytes_.size(), len});
            held_bytes_.insert(held_bytes_.end(), m, m + len);
            return;
        }
        deliver(m, len, rx);
        ++next_;
    }

    void start_gap(std::uint64_t got, Timestamp rx) {
        ++st_.gaps;
        recovering_ = true;
        gap_end_ = got;
        h_.on_gap(next_, got, rx);
        r_.request(next_, got - next_, rx);
    }

    void deliver(const std::uint8_t* m, std::size_t len, Timestamp rx) {
        ++st_.messages;
        h_.on_message(m, len, rx);
    }

    Handler& h_;
    Rewinder& r_;
    std::array<std::uint8_t, 10> session_{};
    bool have_session_{false};
    std::uint64_t next_{1};
    std::uint64_t gap_end_{0};
    bool recovering_{false};
    bool unrecoverable_{false};
    std::vector<Held> held_;
    std::vector<std::uint8_t> held_bytes_;
    SessionStats st_;
};

// A rewinder backed by a recording of the whole stream (sequence n = n-th message), answering after a
// fixed delay. Live, the same port is a MoldUDP64 request server; here it lets replays test recovery.
class RecordedRewinder {
public:
    RecordedRewinder(const std::vector<std::uint8_t>& binary_file, std::int64_t delay_ns, bool available = true)
        : buf_(binary_file), delay_ns_(delay_ns), available_(available) {
        for (std::size_t off = 0; off + 2 <= buf_.size();) {
            const std::size_t len = itch::be16(buf_.data() + off);
            if (off + 2 + len > buf_.size()) break;
            offs_.push_back(off);
            off += 2 + len;
        }
    }
    void request(std::uint64_t first, std::uint64_t count, Timestamp now) {
        first_ = first;
        count_ = count;
        due_ = now.ns + delay_ns_;
        ++requests_;
    }
    [[nodiscard]] bool ready(Timestamp now) const noexcept { return now.ns >= due_; }
    template <class F>
    bool fetch(F&& deliver) {
        if (!available_) return false;
        for (std::uint64_t s = first_; s < first_ + count_; ++s) {
            if (s == 0 || s > offs_.size()) return false;
            const std::size_t off = offs_[s - 1];
            deliver(s, buf_.data() + off + 2, static_cast<std::size_t>(itch::be16(buf_.data() + off)));
        }
        return true;
    }
    [[nodiscard]] std::uint64_t requests() const noexcept { return requests_; }

private:
    const std::vector<std::uint8_t>& buf_;
    std::vector<std::size_t> offs_;
    std::int64_t delay_ns_;
    bool available_;
    std::uint64_t first_{0}, count_{0};
    std::int64_t due_{0};
    std::uint64_t requests_{0};
};

}  // namespace qa::mold
