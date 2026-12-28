// The mock exchange's market-data side: publishes an ITCH BinaryFILE as MoldUDP64 over UDP, with faults, and
// answers re-requests from the same recording. Loopback only.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "adapters/inbound/itch/itch50.hpp"
#include "adapters/inbound/moldudp64/moldudp64.hpp"
#include "platform/net_socket.hpp"

namespace qa::mock {

struct FeedOptions {
    std::string itch;
    net::Endpoint to, rewind_at;
    double drop{0}, dup{0}, reorder{0}, garbage{0}, rewind_drop{0};
    double rate{20'000};  // packets per second
    std::uint64_t seed{1};
    std::int64_t stall_at_ns{-1}, stall_ms{0};
    bool serve_rewinds{true};
    double linger_s{2};
};

class FeedPublisher {
public:
    explicit FeedPublisher(const FeedOptions& o) : o_(o), rng_(o.seed) {
        if (!o.to.loopback() || !o.rewind_at.loopback()) throw std::runtime_error("the mock exchange runs on loopback only");
        std::ifstream in(o.itch, std::ios::binary);
        if (!in) throw std::runtime_error("cannot open " + o.itch);
        buf_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        for (std::size_t off = 0; off + 2 <= buf_.size();) {
            const std::size_t len = itch::be16(buf_.data() + off);
            if (len < 11 || off + 2 + len > buf_.size()) break;
            offs_.push_back(off);
            off += 2 + len;
        }
        out_ = net::udp_connect(o.to, {});
        rw_ = net::udp_bind(o.rewind_at, {});
    }

    void run() {
        const auto t0 = clock::now();
        std::uint64_t sent_ticks = 0, i = 0;
        std::vector<std::uint8_t> held;
        bool stalled = false;
        auto last_hb = clock::now();
        while (i < offs_.size()) {
            const std::uint64_t first = i;
            const std::int64_t ts = ts_of(i);
            if (!stalled && o_.stall_at_ns >= 0 && ts >= o_.stall_at_ns) {  // the line goes dead, heartbeats and all
                stalled = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(o_.stall_ms));
            }
            std::vector<std::uint8_t> p = header(first + 1);
            std::uint16_t n = 0;
            while (i < offs_.size() && (n == 0 || (p.size() + msg_len(i) + 2 <= 1400 && ts_of(i) - ts <= 1'000))) {
                const auto* m = buf_.data() + offs_[i];
                p.insert(p.end(), m, m + 2 + msg_len(i));
                ++n;
                ++i;
            }
            p[18] = static_cast<std::uint8_t>(n >> 8);
            p[19] = static_cast<std::uint8_t>(n);
            ++packets;
            if (chance(o_.garbage)) { send(noise()); ++garbage; }
            if (chance(o_.drop)) ++dropped;
            else if (held.empty() && chance(o_.reorder)) { held = std::move(p); ++reordered; }  // goes out after the next one
            else {
                send(p);
                if (chance(o_.dup)) { send(p); ++duplicated; }
                if (!held.empty()) { send(held); held.clear(); }
            }
            serve();
            // Pace in small bursts: sleeping per packet is far coarser than a packet time.
            if (++sent_ticks % 32 == 0) {
                const auto due = t0 + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(static_cast<double>(sent_ticks) / o_.rate)) +
                                 std::chrono::milliseconds(stalled ? o_.stall_ms : 0);
                while (clock::now() < due) { std::this_thread::sleep_for(std::chrono::microseconds(100)); serve(); }
            }
            if (clock::now() - last_hb > std::chrono::milliseconds(500)) { send(header(i + 1)); last_hb = clock::now(); }
        }
        if (!held.empty()) send(held);
        // End of session, repeated, while late re-requests are still served.
        auto end = header(offs_.size() + 1);
        end[18] = end[19] = 0xFF;
        const auto stop = clock::now() + std::chrono::duration<double>(o_.linger_s);
        auto next = clock::now();
        while (clock::now() < stop) {
            if (clock::now() >= next) { send(end); next = clock::now() + std::chrono::milliseconds(100); }
            serve();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        std::printf("feed: %zu messages in %llu packets, dropped %llu, duplicated %llu, reordered %llu, garbage %llu, re-requests served %llu\n",
                    offs_.size(), (unsigned long long)packets, (unsigned long long)dropped, (unsigned long long)duplicated,
                    (unsigned long long)reordered, (unsigned long long)garbage, (unsigned long long)served);
    }

    std::uint64_t packets{0}, dropped{0}, duplicated{0}, reordered{0}, garbage{0}, served{0};

private:
    using clock = std::chrono::steady_clock;
    [[nodiscard]] std::size_t msg_len(std::uint64_t i) const { return itch::be16(buf_.data() + offs_[i]); }
    [[nodiscard]] std::int64_t ts_of(std::uint64_t i) const { return static_cast<std::int64_t>(itch::be48(buf_.data() + offs_[i] + 2 + 5)); }
    bool chance(double p) { return p > 0 && std::uniform_real_distribution<double>(0, 1)(rng_) < p; }
    static std::vector<std::uint8_t> header(std::uint64_t seq) {
        std::vector<std::uint8_t> p{'Q', 'A', 'M', 'O', 'C', 'K', '0', '0', '0', '1'};
        p.resize(mold::kHeader, 0);
        for (int b = 0; b < 8; ++b) p[10 + static_cast<std::size_t>(b)] = static_cast<std::uint8_t>(seq >> (56 - 8 * b));
        return p;
    }
    std::vector<std::uint8_t> noise() {  // truncated packets, false counts, other sessions
        std::vector<std::uint8_t> p = header(1 + rng_() % (offs_.size() + 1));
        const auto kind = rng_() % 3;
        if (kind == 0) p.resize(rng_() % mold::kHeader);
        else if (kind == 1) { p[18] = 0; p[19] = 5; p.push_back(0xFF); p.push_back(0xFF); }
        else { p[0] = 'X'; p[19] = 1; }
        return p;
    }
    void send(const std::vector<std::uint8_t>& p) { (void)!::send(out_.get(), p.data(), p.size(), MSG_NOSIGNAL); }
    void serve() {
        std::uint8_t q[64];
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        while (::recvfrom(rw_.get(), q, sizeof q, 0, reinterpret_cast<sockaddr*>(&from), &fl) == 20) {
            if (!o_.serve_rewinds) continue;
            ++served;
            std::uint64_t s = itch::be64(q + 10);
            const std::uint64_t n = itch::be16(q + 18);
            if (s == 0 || s > offs_.size()) continue;
            const std::uint64_t end = std::min<std::uint64_t>(offs_.size() + 1, s + n);
            while (s < end) {
                std::vector<std::uint8_t> p = header(s);
                std::uint16_t c = 0;
                while (s < end && p.size() + 2 + msg_len(s - 1) <= 1400) {
                    const auto* m = buf_.data() + offs_[s - 1];
                    p.insert(p.end(), m, m + 2 + msg_len(s - 1));
                    ++s;
                    ++c;
                }
                p[18] = static_cast<std::uint8_t>(c >> 8);
                p[19] = static_cast<std::uint8_t>(c);
                if (!chance(o_.rewind_drop))
                    (void)!::sendto(rw_.get(), p.data(), p.size(), MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&from), fl);
            }
        }
    }

    FeedOptions o_;
    std::mt19937_64 rng_;
    std::vector<std::uint8_t> buf_;
    std::vector<std::size_t> offs_;
    net::Fd out_, rw_;
};

}  // namespace qa::mock
