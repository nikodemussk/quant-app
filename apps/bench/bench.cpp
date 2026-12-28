// Hot-path latency benchmark.
//
//   bench <itch_binaryfile> <symbol> [--cpu N] [--echo-cpu M] [--lobster-dir DIR] [--signal-model FILE]
//        [--queue-hold 1] [--fee-mode opening]
//
// Path 1 (wire format): ITCH 5.0 message in memory -> decode -> L3 order store -> book
//   -> microprice -> quote decision -> pre-trade risk -> OUCH 4.2 encode into the send buffer.
// Path 2 (execution reports): ack / replace / cancel report -> order state machine -> position.
// Platform (phase 1 gate): clock read, ring push+pop on one core, and a one-way ring hop between two cores.
// Path 3 (optional, LOBSTER): pre-decoded event -> book diff -> decision -> risk -> encode.
//
// Each message is timed with rdtscp; the measurement overhead is measured and subtracted.
// Network I/O is not included: in production that is the NIC and kernel-bypass stack.
#include <algorithm>
#include <array>
#include <filesystem>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "adapters/inbound/config/signal_model_file.hpp"
#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/lobster/lobster.hpp"
#include "adapters/outbound/journal/journal.hpp"
#include "adapters/outbound/ouch/ouch42.hpp"
#include "application/market_maker.hpp"
#include "platform/affinity.hpp"
#include "platform/clock.hpp"
#include "platform/spsc_ring.hpp"

#include <atomic>
#include <thread>

using namespace qa;

namespace {

// Encodes like the live OUCH gateway, and queues the venue's immediate acknowledgement so the
// state machine keeps cycling (otherwise every order would stay "in flight" forever).
class AckingGateway {
public:
    explicit AckingGateway(std::string_view stock) : enc_(stock, "QAPP") {}
    bool send(const NewOrder& o, Timestamp t) noexcept {
        enc_.encode(o, buf_.data());
        push(ExecutionReport{t, o.id, ExecType::Ack, o.side, o.price, o.qty, o.qty, false});
        return true;
    }
    bool cancel(OrderId id, Timestamp t) noexcept {
        push(ExecutionReport{t, id, ExecType::Cancelled, Side::Buy, {}, {}, {}, false});
        return true;
    }
    bool replace(OrderId id, Price px, Qty q, Timestamp t) noexcept {
        enc_.encode(NewOrder{id, {}, Side::Buy, px, q, false}, buf_.data());
        push(ExecutionReport{t, id, ExecType::Replaced, Side::Buy, px, q, q, false});
        return true;
    }
    bool pop(ExecutionReport& r) noexcept {
        if (head_ == tail_) return false;
        r = q_[head_++ & 63];
        return true;
    }
    std::uint64_t encoded{0};

private:
    void push(const ExecutionReport& r) noexcept { q_[tail_++ & 63] = r; ++encoded; }
    ouch::EnterOrderEncoder enc_;
    alignas(64) std::array<std::uint8_t, 64> buf_{};
    std::array<ExecutionReport, 64> q_{};
    std::uint64_t head_{0}, tail_{0};
};

using BenchMM = MarketMaker<AckingGateway, SimClock, NullJournal>;

struct Sink {
    BenchMM* mm;
    void on_event(const MarketEvent& e) noexcept { mm->on_market_event(e); }
    void on_level_delta(Side s, Price p, Qty d) noexcept { mm->on_level_delta(s, p, d); }
    void on_message_end(Timestamp t) noexcept { mm->on_book_changed(t); }
};

QuotePolicy g_quote;  // optional: --queue-hold 1, --fee-mode opening
SignalModel g_signal;  // optional: --signal-model FILE puts the drift model on the hot path

MarketMakerConfig bench_config() {
    MarketMakerConfig c;
    c.signal = g_signal;
    c.quote = g_quote;
    c.initial_var_per_sec = 65.0 * 65.0;
    c.risk.max_msgs_per_second = 1'000'000;  // the benchmark measures the path, not the throttle
    c.risk.collar_ticks = 1'000;
    c.book_includes_own_orders = false;  // a replayed historical feed never contains our orders
    return c;
}

struct Stats { double mean, p50, p90, p99, p999, max; std::size_t n; };

Stats summarise(std::vector<std::uint64_t>& cycles, double ns_per_tick, double overhead_ticks) {
    std::sort(cycles.begin(), cycles.end());
    auto ns = [&](std::uint64_t c) { return std::max(0.0, (static_cast<double>(c) - overhead_ticks) * ns_per_tick); };
    auto pct = [&](double p) { return ns(cycles[std::min(cycles.size() - 1, static_cast<std::size_t>(p * static_cast<double>(cycles.size())))]); };
    double sum = 0;
    for (auto c : cycles) sum += ns(c);
    return Stats{sum / static_cast<double>(cycles.size()), pct(0.50), pct(0.90), pct(0.99), pct(0.999), ns(cycles.back()), cycles.size()};
}

void print(const char* name, const Stats& s) {
    std::printf("%-44s n=%-9zu mean %7.1f ns | p50 %7.1f | p90 %7.1f | p99 %7.1f | p99.9 %8.1f | max %9.1f ns\n", name, s.n,
                s.mean, s.p50, s.p90, s.p99, s.p999, s.max);
}

}  // namespace

// One-way cross-core hop through the SPSC ring, measured as half a ping-pong round trip.
void bench_platform(const TscClock& tsc, double overhead, int cpu_a, int cpu_b) {
    constexpr int kN = 200'000;
    std::vector<std::uint64_t> clk(kN), local(kN), hop(kN);
    for (auto& c : clk) { const auto t0 = rdtscp(); (void)rdtscp(); const auto t1 = rdtscp(); c = t1 - t0; }
    static SpscRing<std::uint64_t, 1024> solo;
    for (auto& c : local) {
        std::uint64_t v = 0;
        const auto t0 = rdtscp();
        (void)solo.try_push(1);
        (void)solo.try_pop(v);
        const auto t1 = rdtscp();
        c = t1 - t0;
    }
    static SpscRing<std::uint64_t, 1024> ping, pong;
    std::atomic<bool> stop{false};
    std::thread echo([&] {
        if (cpu_b >= 0) pin_current_thread(cpu_b);
        std::uint64_t v;
        while (!stop.load(std::memory_order_relaxed))
            if (ping.try_pop(v)) while (!pong.try_push(v)) {}
    });
    if (cpu_a >= 0) pin_current_thread(cpu_a);
    for (int i = 0; i < kN + 10'000; ++i) {
        std::uint64_t v = 0;
        const auto t0 = rdtscp();
        while (!ping.try_push(static_cast<std::uint64_t>(i))) {}
        while (!pong.try_pop(v)) {}
        const auto t1 = rdtscp();
        if (i >= 10'000) hop[static_cast<std::size_t>(i - 10'000)] = (t1 - t0) / 2;
    }
    stop = true;
    echo.join();
    const Stats c = summarise(clk, tsc.ns_per_tick(), overhead), l = summarise(local, tsc.ns_per_tick(), overhead),
                h = summarise(hop, tsc.ns_per_tick(), overhead / 2);
    print("clock read (rdtscp)", c);
    print("SPSC ring push + pop, same core", l);
    print("SPSC ring one-way hop, across cores", h);
    std::printf("CI clock_p50_ns %.1f\nCI ring_local_p50_ns %.1f\nCI ring_hop_p50_ns %.1f\nCI ring_hop_p99_ns %.1f\n\n", c.p50, l.p50, h.p50, h.p99);
}

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: bench <itch_binaryfile> <symbol> [--cpu N] [--echo-cpu M] [--lobster-dir DIR] [--signal-model FILE]\n"); return 1; }
    std::map<std::string, std::string> a;
    for (int i = 3; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const int cpu = a.count("--cpu") ? std::stoi(a["--cpu"]) : -1;
    if (a.count("--signal-model")) {
        g_signal = config::load_signal_model(a["--signal-model"]);
        std::printf("signal model %s on the hot path\n", a["--signal-model"].c_str());
    }
    if (a.count("--queue-hold")) g_quote.queue.hold = a["--queue-hold"] == "1";
    if (a.count("--fee-mode") && a["--fee-mode"] == "opening") g_quote.fee_mode = FeeMode::Opening;
    if (cpu >= 0) std::printf("pinned to logical CPU %d: %s\n", cpu, pin_current_thread(cpu) ? "yes" : "no");

    TscClock tsc;
    std::printf("TSC calibrated at %.3f GHz\n", tsc.ghz());

    // Measurement overhead: back-to-back rdtscp pairs.
    std::vector<std::uint64_t> empty(200'000);
    for (auto& c : empty) { const auto t0 = rdtscp(); const auto t1 = rdtscp(); c = t1 - t0; }
    std::sort(empty.begin(), empty.end());
    const double overhead = static_cast<double>(empty[empty.size() / 2]);
    std::printf("rdtscp pair overhead: %.0f ticks (%.1f ns), subtracted\n\n", overhead, overhead * tsc.ns_per_tick());
    // The echo thread must not share the timing thread's core, or the ping-pong measures the scheduler.
    const int ncpu = static_cast<int>(std::thread::hardware_concurrency());
    const int echo = a.count("--echo-cpu") ? std::stoi(a["--echo-cpu"]) : (cpu >= 0 && ncpu > 1 ? (cpu + 1) % ncpu : -1);
    bench_platform(tsc, overhead, cpu, echo);

    // ---- Path 1 + 2: ITCH wire format through to OUCH encode --------------------------------------
    std::ifstream f(argv[1], std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    const std::vector<std::uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    // Index message offsets first so the timed loop does no framing work twice.
    std::vector<std::pair<std::uint32_t, std::uint16_t>> msgs;
    for (std::size_t off = 0; off + 2 <= buf.size();) {
        const std::uint16_t len = itch::be16(buf.data() + off);
        if (off + 2 + len > buf.size()) break;
        msgs.emplace_back(static_cast<std::uint32_t>(off + 2), len);
        off += 2 + len;
    }

    for (int run = 0; run < 2; ++run) {  // run 0 warms caches and branch predictors; run 1 is reported
        AckingGateway gw(argv[2]);
        SimClock clock;
        NullJournal journal;
        BenchMM mm(bench_config(), gw, clock, journal);
        mm.enable(true, Timestamp{0});
        Sink sink{&mm};
        itch::EventSource<Sink> builder(sink);
        // The benchmark replays one symbol's subset file, so every message belongs to it.

        std::vector<std::uint64_t> md, ex;
        md.reserve(msgs.size());
        ex.reserve(msgs.size());
        const auto wall0 = rdtscp();
        for (const auto& [off, len] : msgs) {
            const auto t0 = rdtscp();
            builder.on_message(buf.data() + off, len);
            const auto t1 = rdtscp();
            md.push_back(t1 - t0);
            ExecutionReport r;
            while (gw.pop(r)) {
                const auto e0 = rdtscp();
                mm.on(r);
                const auto e1 = rdtscp();
                ex.push_back(e1 - e0);
            }
        }
        const double wall_s = static_cast<double>(rdtscp() - wall0) * tsc.ns_per_tick() * 1e-9;
        if (run == 1) {
            std::printf("ITCH file: %zu messages, %zu live orders at end, %llu order messages encoded\n", msgs.size(),
                        builder.live_orders(), (unsigned long long)gw.encoded);
            const Stats mds = summarise(md, tsc.ns_per_tick(), overhead);
            print("market data -> decision -> risk -> encode", mds);
            std::printf("CI md_p50_ns %.1f\nCI md_p99_ns %.1f\n", mds.p50, mds.p99);
            if (!ex.empty()) print("execution report -> state machine", summarise(ex, tsc.ns_per_tick(), overhead));
            std::printf("throughput: %.2f M messages/s on one core (including timing overhead)\n\n",
                        static_cast<double>(msgs.size()) / wall_s / 1e6);
        }
    }

    // ---- Path 3: LOBSTER pre-decoded events ----------------------------------------------------
    if (a.count("--lobster-dir")) {
        for (const auto& entry : std::filesystem::directory_iterator(a["--lobster-dir"])) {
            const std::string name = entry.path().filename().string();
            const auto m = name.find("_message_");
            if (m == std::string::npos) continue;
            const std::string ob = entry.path().parent_path().string() + "/" + name.substr(0, m) + "_orderbook_" + name.substr(m + 9);
            const int levels = std::atoi(name.substr(m + 9).c_str());
            const lobster::Day day = lobster::load(entry.path().string(), ob, levels, name.substr(0, name.find('_')));
            AckingGateway gw(day.symbol);
            SimClock clock;
            NullJournal journal;
            BenchMM mm(bench_config(), gw, clock, journal);
            mm.enable(true, Timestamp{0});
            struct L { BenchMM* mm; void on_level(Side s, Price p, Qty q) noexcept { mm->on_level(s, p, q); } } sink{&mm};
            std::vector<std::uint64_t> md;
            md.reserve(day.events.size());
            lobster::Snapshot prev = lobster::empty_snapshot();
            for (std::size_t i = 0; i < day.events.size(); ++i) {
                const auto t0 = rdtscp();
                lobster::apply_diff(prev, day.books[i], day.levels, sink);
                mm.on_book_changed(day.events[i].ts);
                const auto t1 = rdtscp();
                md.push_back(t1 - t0);
                prev = day.books[i];
                ExecutionReport r;
                while (gw.pop(r)) mm.on(r);
            }
            const std::string label = day.symbol + " (LOBSTER) book diff -> decision -> encode";
            print(label.c_str(), summarise(md, tsc.ns_per_tick(), overhead));
        }
    }
    return 0;
}
