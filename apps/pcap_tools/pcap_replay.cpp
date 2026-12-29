// Replays a pcap of MoldUDP64/ITCH through the full stack (MoldUDP64 session -> ITCH decoder -> market
// maker + simulated venue) and checks the result against a clean replay of the original BinaryFILE.
//
//   pcap_replay CAPTURE.pcap ORIGINAL.bin SYMBOL [--rewind-ms 5] [--no-rewinder 1]
//
// Prints the session statistics (packets, duplicates dropped, gaps, recoveries), how long quotes were
// pulled, and whether the final order book is identical to the one built from the clean file.
// With every gap recovered the books must match level for level; with --no-rewinder 1 they diverge,
// which is what the gap detection protects against.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/moldudp64/moldudp64.hpp"
#include "adapters/inbound/pcap/pcap.hpp"
#include "apps/simulation/replay.hpp"

using namespace qa;

namespace {

constexpr std::uint64_t kCheckEvery = 5'000;  // compare the full book every 5,000 messages

// FNV-1a over every displayed level, best first, both sides.
std::uint64_t book_fingerprint(const OrderBook& b, std::size_t& levels) {
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::int64_t v) { for (int i = 0; i < 8; ++i) { h ^= static_cast<std::uint8_t>(v >> (8 * i)); h *= 1099511628211ULL; } };
    levels = 0;
    const BookTop t = b.top();
    for (Side s : {Side::Buy, Side::Sell}) {
        Price px = s == Side::Buy ? t.bid : t.ask;
        Qty q = s == Side::Buy ? t.bid_qty : t.ask_qty;
        while (!px.is_none()) {
            mix(px.v); mix(q.v); ++levels;
            std::tie(px, q) = b.next_level(s, px);
        }
        mix(-1);
    }
    return h;
}

struct Feed {
    ReplaySession& replay;
    itch::EventSource<ReplaySession>& src;
    std::uint16_t locate{0};
    std::string symbol;
    std::int64_t pulled_since{-1}, pulled_ns{0};
    std::uint64_t delivered{0};
    std::vector<std::uint64_t>* checkpoints{nullptr};

    void on_message(const std::uint8_t* m, std::size_t len, Timestamp) {
        // The capture is one symbol's subset, but keep the locate filter so a full feed works too.
        if (len >= 19 && m[0] == 'R') {
            std::string s(reinterpret_cast<const char*>(m + 11), 8);
            s.erase(s.find_last_not_of(' ') + 1);
            if (s == symbol) locate = itch::be16(m + 1);
        }
        if (!(len >= 11 && locate != 0 && itch::be16(m + 1) != locate && m[0] != 'S')) src.on_message(m, len);
        if (++delivered % kCheckEvery == 0) { std::size_t lv; checkpoints->push_back(book_fingerprint(replay.book(), lv)); }
    }
    void on_gap(std::uint64_t expected, std::uint64_t got, Timestamp rx) {
        (void)expected; (void)got;
        replay.on_feed_state(false, exchange_time(rx));
        pulled_since = rx.ns;
    }
    void on_recovered(Timestamp rx) {
        replay.on_feed_state(true, exchange_time(rx));
        if (pulled_since >= 0) pulled_ns += rx.ns - pulled_since;
        pulled_since = -1;
    }
    void on_unrecoverable(Timestamp) {}
    // pcap time is UTC epoch; the engine runs on exchange time (ns since midnight), as stamped by itch_to_pcap.
    static Timestamp exchange_time(Timestamp rx) { return Timestamp{rx.ns - 1'564'444'800LL * 1'000'000'000LL - 20'000}; }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) { std::fprintf(stderr, "usage: pcap_replay CAPTURE.pcap ORIGINAL.bin SYMBOL [--rewind-ms 5] [--no-rewinder 1]\n"); return 1; }
    std::map<std::string, std::string> a;
    for (int i = 4; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const std::int64_t rewind_ns = static_cast<std::int64_t>((a.count("--rewind-ms") ? std::stod(a["--rewind-ms"]) : 5.0) * 1e6);
    const bool rewinder_on = !(a.count("--no-rewinder") && a["--no-rewinder"] == "1");

    std::ifstream in(argv[2], std::ios::binary);
    if (!in) { std::fprintf(stderr, "cannot open %s\n", argv[2]); return 1; }
    const std::vector<std::uint8_t> original((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    BacktestConfig cfg;
    cfg.mm.book_includes_own_orders = false;

    // 1. Clean reference: the BinaryFILE straight into the decoder.
    ReplaySession clean(cfg);
    itch::EventSource<ReplaySession> clean_src(clean, 1 << 17);
    std::uint64_t n_clean = 0;
    std::vector<std::uint64_t> cp_clean, cp_live;
    for (std::size_t off = 0; off + 2 <= original.size();) {
        const std::size_t len = itch::be16(original.data() + off);
        if (off + 2 + len > original.size()) break;
        clean_src.on_message(original.data() + off + 2, len);
        off += 2 + len;
        if (++n_clean % kCheckEvery == 0) { std::size_t lv; cp_clean.push_back(book_fingerprint(clean.book(), lv)); }
    }

    // 2. The capture, through MoldUDP64 with gap recovery.
    ReplaySession live(cfg);
    itch::EventSource<ReplaySession> live_src(live, 1 << 17);
    Feed feed{live, live_src, 0, argv[3]};
    feed.checkpoints = &cp_live;
    mold::RecordedRewinder rewinder(original, rewind_ns, rewinder_on);
    mold::Session<Feed, mold::RecordedRewinder> session(feed, rewinder);
    const auto ps = pcap::read_udp(argv[1], [&](const std::uint8_t* p, std::size_t n, std::int64_t ts, std::uint16_t) {
        session.on_packet(p, n, Timestamp{ts});
    });
    session.poll(Timestamp{INT64_MAX});

    const auto r_clean = clean.finish(Timestamp{16 * 3600 * kNsPerSec});
    const auto r_live = live.finish(Timestamp{16 * 3600 * kNsPerSec});
    std::size_t lc = 0, ll = 0;  // level counts (unused beyond the fingerprint)
    const std::uint64_t fc = book_fingerprint(clean.book(), lc), fl = book_fingerprint(live.book(), ll);
    const auto& st = session.stats();
    std::printf("pcap: %llu records, %llu UDP payloads\n", (unsigned long long)ps.records, (unsigned long long)ps.udp);
    std::printf("moldudp64: %llu packets (%llu heartbeats), %llu messages delivered of %llu, %llu duplicates dropped, "
                "%llu gaps, %llu recovered, %llu rewinder requests\n",
                (unsigned long long)st.packets, (unsigned long long)st.heartbeats, (unsigned long long)st.messages, (unsigned long long)n_clean,
                (unsigned long long)st.duplicates, (unsigned long long)st.gaps, (unsigned long long)st.recovered,
                (unsigned long long)rewinder.requests());
    std::printf("quotes pulled for gaps: %.3f s in total; feed %s at the end\n", static_cast<double>(feed.pulled_ns) * 1e-9,
                session.healthy() ? "healthy" : "STILL IN A GAP");
    std::size_t agree = 0;
    for (std::size_t i = 0; i < std::min(cp_clean.size(), cp_live.size()); ++i) agree += cp_clean[i] == cp_live[i];
    const bool same = fc == fl && cp_live.size() == cp_clean.size() && agree == cp_clean.size();
    std::printf("full-depth book compared every %llu messages: %zu of %zu checkpoints identical; final book %s -> %s\n",
                (unsigned long long)kCheckEvery, agree, cp_clean.size(), fc == fl ? "identical" : "different", same ? "MATCH" : "MISMATCH");
    std::printf("net PnL: clean $%.2f, capture $%.2f (differs only through quotes pulled during gaps)\n", r_clean.net_pnl_usd,
                r_live.net_pnl_usd);
    return same ? 0 : 3;
}
