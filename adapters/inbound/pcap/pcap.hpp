// Inbound adapter: classic libpcap capture files (not pcapng), read and written without libpcap.
//
// Reader: Ethernet (with or without one 802.1Q tag), Linux cooked (SLL) or raw-IP link types, IPv4, UDP.
// Each UDP payload goes to the handler with its capture timestamp in nanoseconds since the epoch.
// Fragmented IP, IPv6 and TCP are skipped: market data multicast is unfragmented UDP over IPv4.
// Writer: Ethernet/IPv4/UDP frames with nanosecond timestamps, enough to produce replay captures.
#pragma once

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace qa::pcap {

inline constexpr std::uint32_t kMagicMicro = 0xa1b2c3d4, kMagicNano = 0xa1b23c4d;
inline constexpr std::uint32_t kLinkEthernet = 1, kLinkRaw = 101, kLinkSll = 113;

struct ReadStats {
    std::uint64_t records{0}, udp{0}, skipped{0};
};

// handler(const std::uint8_t* payload, std::size_t len, std::int64_t capture_ns, std::uint16_t dst_port)
template <class Handler>
ReadStats read_udp(const std::string& path, Handler&& handler) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) throw std::runtime_error("cannot open " + path);
    std::uint8_t gh[24];
    if (std::fread(gh, 1, 24, f) != 24) { std::fclose(f); throw std::runtime_error("short pcap header in " + path); }
    std::uint32_t magic;
    std::memcpy(&magic, gh, 4);
    const bool swap = magic == 0xd4c3b2a1 || magic == 0x4d3cb2a1;
    auto u32 = [&](const std::uint8_t* p) {
        std::uint32_t v;
        std::memcpy(&v, p, 4);
        return swap ? std::byteswap(v) : v;
    };
    magic = u32(gh);
    if (magic != kMagicMicro && magic != kMagicNano) { std::fclose(f); throw std::runtime_error(path + " is not a classic pcap file"); }
    const std::int64_t frac_ns = magic == kMagicNano ? 1 : 1000;
    const std::uint32_t link = u32(gh + 20);
    ReadStats st;
    std::vector<std::uint8_t> rec(1 << 16);
    std::uint8_t rh[16];
    while (std::fread(rh, 1, 16, f) == 16) {
        const std::uint32_t incl = u32(rh + 8);
        if (incl > rec.size()) rec.resize(incl);
        if (std::fread(rec.data(), 1, incl, f) != incl) break;
        ++st.records;
        const std::int64_t ts = static_cast<std::int64_t>(u32(rh)) * 1'000'000'000LL + static_cast<std::int64_t>(u32(rh + 4)) * frac_ns;
        const std::uint8_t* p = rec.data();
        std::size_t n = incl;
        // Link layer -> IPv4
        if (link == kLinkEthernet) {
            if (n < 14) { ++st.skipped; continue; }
            std::uint16_t et = static_cast<std::uint16_t>((p[12] << 8) | p[13]);
            std::size_t off = 14;
            if (et == 0x8100 && n >= 18) { et = static_cast<std::uint16_t>((p[16] << 8) | p[17]); off = 18; }
            if (et != 0x0800) { ++st.skipped; continue; }
            p += off; n -= off;
        } else if (link == kLinkSll) {
            if (n < 16 || ((p[14] << 8) | p[15]) != 0x0800) { ++st.skipped; continue; }
            p += 16; n -= 16;
        } else if (link != kLinkRaw) {
            ++st.skipped; continue;
        }
        // IPv4 -> UDP
        if (n < 20 || (p[0] >> 4) != 4) { ++st.skipped; continue; }
        const std::size_t ihl = static_cast<std::size_t>(p[0] & 0x0F) * 4;
        const std::uint16_t frag = static_cast<std::uint16_t>(((p[6] << 8) | p[7]) & 0x3FFF);
        if (p[9] != 17 || frag != 0 || ihl < 20 || n < ihl + 8) { ++st.skipped; continue; }
        const std::uint16_t total = static_cast<std::uint16_t>((p[2] << 8) | p[3]);
        const std::uint8_t* u = p + ihl;
        const std::uint16_t port = static_cast<std::uint16_t>((u[2] << 8) | u[3]);
        const std::uint16_t ulen = static_cast<std::uint16_t>((u[4] << 8) | u[5]);
        if (ulen < 8 || ihl + ulen > n || ihl + ulen > total) { ++st.skipped; continue; }
        ++st.udp;
        handler(u + 8, static_cast<std::size_t>(ulen - 8), ts, port);
    }
    std::fclose(f);
    return st;
}

class Writer {
public:
    explicit Writer(const std::string& path, std::uint16_t dst_port = 26477) : port_(dst_port) {
        f_ = std::fopen(path.c_str(), "wb");
        if (f_ == nullptr) throw std::runtime_error("cannot write " + path);
        std::uint8_t gh[24]{};
        put_le32(gh, kMagicNano);
        gh[4] = 2; gh[6] = 4;           // version 2.4
        put_le32(gh + 16, 65535);       // snaplen
        put_le32(gh + 20, kLinkEthernet);
        std::fwrite(gh, 1, 24, f_);
    }
    ~Writer() { if (f_ != nullptr) std::fclose(f_); }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    void udp(const std::uint8_t* payload, std::size_t len, std::int64_t ts_ns) {
        const std::size_t frame = 14 + 20 + 8 + len;
        std::vector<std::uint8_t> b(frame, 0);
        // Ethernet: multicast destination 01:00:5e:..., IPv4
        const std::uint8_t dst[6] = {0x01, 0x00, 0x5e, 0x00, 0x00, 0x01}, src[6] = {0x02, 0, 0, 0, 0, 0x01};
        std::memcpy(b.data(), dst, 6);
        std::memcpy(b.data() + 6, src, 6);
        b[12] = 0x08; b[13] = 0x00;
        std::uint8_t* ip = b.data() + 14;
        ip[0] = 0x45; ip[8] = 64; ip[9] = 17;
        const std::uint16_t total = static_cast<std::uint16_t>(20 + 8 + len);
        ip[2] = static_cast<std::uint8_t>(total >> 8); ip[3] = static_cast<std::uint8_t>(total);
        ip[12] = 10; ip[15] = 1;               // 10.0.0.1
        ip[16] = 233; ip[17] = 54; ip[18] = 12; ip[19] = 111;  // a multicast group
        std::uint8_t* u = ip + 20;
        u[0] = 0x6e; u[1] = 0x6e;
        u[2] = static_cast<std::uint8_t>(port_ >> 8); u[3] = static_cast<std::uint8_t>(port_);
        const std::uint16_t ulen = static_cast<std::uint16_t>(8 + len);
        u[4] = static_cast<std::uint8_t>(ulen >> 8); u[5] = static_cast<std::uint8_t>(ulen);
        std::memcpy(u + 8, payload, len);
        std::uint8_t rh[16];
        put_le32(rh, static_cast<std::uint32_t>(ts_ns / 1'000'000'000LL));
        put_le32(rh + 4, static_cast<std::uint32_t>(ts_ns % 1'000'000'000LL));
        put_le32(rh + 8, static_cast<std::uint32_t>(frame));
        put_le32(rh + 12, static_cast<std::uint32_t>(frame));
        std::fwrite(rh, 1, 16, f_);
        std::fwrite(b.data(), 1, frame, f_);
    }

private:
    static void put_le32(std::uint8_t* p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i)); }
    std::FILE* f_{nullptr};
    std::uint16_t port_;
};

}  // namespace qa::pcap
