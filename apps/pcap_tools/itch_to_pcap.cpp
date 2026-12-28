// Packs an ITCH BinaryFILE into MoldUDP64 packets inside a pcap capture, optionally with faults,
// so the pcap replay feed and gap recovery can be tested on real data.
//
//   itch_to_pcap IN.bin OUT.pcap [--drop P] [--dup P] [--seed S] [--mtu 1400] [--heartbeat-ms 1000]
//
// --drop P  lose each packet with probability P (forces gap detection and recovery)
// --dup  P  send each packet twice with probability P (what a second, redundant line looks like)
// Message n of the file gets sequence number n, so a recorded rewinder over the same file can fill gaps.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch50.hpp"
#include "adapters/inbound/moldudp64/moldudp64.hpp"
#include "adapters/inbound/pcap/pcap.hpp"

using namespace qa;

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: itch_to_pcap IN.bin OUT.pcap [--drop P] [--dup P] [--seed S] [--mtu N]\n"); return 1; }
    std::map<std::string, std::string> a;
    for (int i = 3; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const double drop = a.count("--drop") ? std::stod(a["--drop"]) : 0.0;
    const double dup = a.count("--dup") ? std::stod(a["--dup"]) : 0.0;
    const std::size_t mtu = a.count("--mtu") ? std::stoul(a["--mtu"]) : 1400;
    const std::int64_t hb_ns = (a.count("--heartbeat-ms") ? std::stoll(a["--heartbeat-ms"]) : 1000) * 1'000'000LL;
    std::mt19937_64 rng(a.count("--seed") ? std::stoull(a["--seed"]) : 1);
    std::bernoulli_distribution lose(drop), twice(dup);

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    const std::vector<std::uint8_t> buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    pcap::Writer out(argv[2]);
    constexpr std::int64_t kDay = 1'564'444'800LL * 1'000'000'000LL;  // 2019-07-30 00:00 UTC; ITCH times are since midnight ET
    const std::uint8_t session[10] = {'Q', 'A', 'R', 'E', 'P', 'L', 'A', 'Y', '0', '1'};

    std::vector<std::uint8_t> pkt;
    std::uint64_t seq = 1, first = 1, packets = 0, dropped = 0, duplicated = 0;
    std::uint16_t count = 0;
    std::int64_t pkt_ts = 0, last_sent = 0;
    auto put64 = [](std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i)); };
    auto start = [&] {
        pkt.assign(mold::kHeader, 0);
        std::copy(session, session + 10, pkt.begin());
        first = seq;
        count = 0;
    };
    auto send = [&](bool force) {
        put64(pkt.data() + 10, first);
        pkt[18] = static_cast<std::uint8_t>(count >> 8);
        pkt[19] = static_cast<std::uint8_t>(count);
        const std::int64_t ts = kDay + pkt_ts + 20'000;  // stamped 20 µs after the exchange timestamp
        ++packets;
        if (!force && lose(rng)) { ++dropped; return; }
        out.udp(pkt.data(), pkt.size(), ts);
        if (twice(rng)) { out.udp(pkt.data(), pkt.size(), ts + 3'000); ++duplicated; }
        last_sent = ts;
    };
    start();
    for (std::size_t off = 0; off + 2 <= buf.size();) {
        const std::size_t len = itch::be16(buf.data() + off);
        if (off + 2 + len > buf.size()) break;
        const std::uint8_t* m = buf.data() + off + 2;
        const std::int64_t ts = static_cast<std::int64_t>(itch::header(m).ts_ns);
        // Close the packet when it is full or this message is from a later moment (exchanges flush on time too).
        if (count > 0 && (pkt.size() + 2 + len > mtu || ts - pkt_ts > 1'000)) { send(false); start(); }
        // A heartbeat during quiet periods carries the next sequence number, so a lost last packet is noticed.
        if (count == 0 && ts - (last_sent - kDay) > hb_ns && last_sent != 0) {
            std::vector<std::uint8_t> hb(mold::kHeader, 0);
            std::copy(session, session + 10, hb.begin());
            put64(hb.data() + 10, seq);
            out.udp(hb.data(), hb.size(), kDay + ts - 1'000);
        }
        if (count == 0) pkt_ts = ts;
        pkt.push_back(static_cast<std::uint8_t>(len >> 8));
        pkt.push_back(static_cast<std::uint8_t>(len));
        pkt.insert(pkt.end(), m, m + len);
        ++count;
        ++seq;
        off += 2 + len;
    }
    if (count > 0) send(true);  // the last packet always arrives, so the replay ends with a complete book
    std::printf("%llu messages in %llu MoldUDP64 packets, %llu dropped, %llu duplicated\n", static_cast<unsigned long long>(seq - 1),
                static_cast<unsigned long long>(packets), static_cast<unsigned long long>(dropped), static_cast<unsigned long long>(duplicated));
    return 0;
}
