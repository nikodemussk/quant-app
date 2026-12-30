// mm_engine: the hot-path process for running on this PC. Replays a recorded Nasdaq day for several
// symbols at a chosen speed through the full stack (ITCH decoder -> market maker -> simulated venue),
// publishes telemetry to the warm path and obeys its commands, both over shared-memory rings.
//
//   mm_engine --root data/itch/subsets/20190130 --symbols INTC,CSCO,AMD,QQQ [--run-dir run] [--speed 60]
//             [--start-at 09:25] [--latency-us 50] [--exit-when-done 1]
//             [--warm-timeout-ms 2000 | --no-warm 1] [--journal PATH|off] [--journal-fsync 1] [--new-session 1]
//             [--flatten-when-killed 1]
//
// --speed      exchange seconds per wall second (0 = as fast as possible); messages before --start-at are
//              replayed at full speed, so a session starts warm.
// --run-dir    where telemetry.ring (engine -> warm) and control.ring (warm -> engine) live. The engine
//              creates both; start it before the warm path.
// --no-warm    run without a warm path and without its watchdog. By default the engine waits for the warm path
//              before the first message, and if its liveness stamp stops for --warm-timeout-ms every quote is
//              pulled and the kill switch stays tripped until a person re-arms it.
// --journal    durable journal, default <run-dir>/engine.journal. If the previous engine died without closing
//              it, this one rebuilds position, cash, fees, parameters and order ids, treats orders without a
//              terminal report as cancelled by the disconnect, and starts killed. See docs/RECOVERY.md.
//              A damaged journal stops the start (exit 3); a second engine in the same run-dir too (exit 4).
// --new-session  ignore an unfinished journal (it is kept as engine.journal.N).
// Single-threaded: one loop merges the symbols' messages by timestamp, paces them, and between messages
// drains the control ring and publishes telemetry. Commands therefore apply between messages, never inside one.
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "apps/mm_engine/engine.hpp"

using namespace qa;
using namespace qa::engine;
namespace fs = std::filesystem;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

class Args {
public:
    Args(int argc, char** argv) { for (int i = 1; i + 1 < argc; i += 2) values_[argv[i]] = argv[i + 1]; }
    [[nodiscard]] std::string text(const char* name, const std::string& otherwise) const {
        const auto it = values_.find(name);
        return it == values_.end() ? otherwise : it->second;
    }
    [[nodiscard]] double number(const char* name, const char* otherwise) const { return std::stod(text(name, otherwise)); }
    [[nodiscard]] bool on(const char* name) const { return text(name, "0") == "1"; }

private:
    std::map<std::string, std::string> values_;
};

EngineOptions read_options(const Args& a) {
    EngineOptions o;
    o.trading.venue.order_latency_ns = static_cast<std::int64_t>(a.number("--latency-us", "50") * 1000.0);
    o.trading.venue.report_latency_ns = o.trading.venue.order_latency_ns / 2;
    o.trading.mm.strict_pull = true;  // no order in flight may outlive a disable, a feed gap, an event pause or a kill
    o.trading.mm.count_in_flight = a.text("--count-in-flight", "1") == "1";  // position and self-trade checks also count messages on their way
    // A killed engine sends nothing by itself, not even the 15:59:30 flatten. An operator's flatten still works.
    o.trading.session.flatten_when_killed = a.on("--flatten-when-killed");
    o.speed = a.number("--speed", "60");
    const std::string at = a.text("--start-at", "09:25");
    o.start_ns = (std::stoll(at.substr(0, 2)) * 3600 + std::stoll(at.substr(3, 2)) * 60) * kNsPerSec;
    o.exit_when_done = a.on("--exit-when-done");
    o.need_warm = !a.on("--no-warm");
    o.warm_timeout_ms = a.number("--warm-timeout-ms", "2000");
    if (!(o.warm_timeout_ms >= 10)) throw std::invalid_argument("--warm-timeout-ms must be at least 10");
    return o;
}

std::vector<std::string> read_symbols(const Args& a) {
    std::vector<std::string> names;
    std::stringstream ss(a.text("--symbols", "INTC,CSCO,AMD,QQQ,PFE,T,BAC,CMCSA,SQQQ,GE,XLF,F,SIRI,ORCL,KO,VZ,WFC,C,GM,FCX,SNAP,NOK,HPQ,MDLZ,TWTR,JD,NIO,KR,MS,USB,SCHW,ZNGA,IWM,EEM,XLE,GDX,EFA,FXI,HYG,XLK,XLU,XLI,GLD,EWZ,XLV"));
    for (std::string t; std::getline(ss, t, ',');) if (!t.empty()) names.push_back(t);
    if (names.empty() || names.size() > 64) throw std::invalid_argument("give 1..64 symbols");
    return names;
}

SessionJournal::Options journal_options(const Args& a, const fs::path& root, const fs::path& run, const std::vector<std::string>& names) {
    SessionJournal::Options j;
    j.path = a.text("--journal", (run / "engine.journal").string());
    j.fsync = a.on("--journal-fsync");
    j.new_session = a.on("--new-session");
    j.label = root.filename().string();
    j.identity = j.label + "|" + a.text("--latency-us", "50");
    for (const auto& n : names) j.identity += "," + n;
    return j;
}

// Carries on with the ring a previous engine left, so a running warm path keeps its mapping.
struct Ring {
    std::string path;
    bool existed;
    ShmRing ring;
    Ring(const fs::path& file, std::size_t capacity) : path(file.string()), existed(reuse(path, capacity)), ring(path, capacity, !existed) {}

private:
    static bool reuse(const std::string& p, std::size_t capacity) {
        if (ShmRing::reusable(p, capacity)) return true;
        std::error_code ec;
        fs::remove(p, ec);  // not truncated in place: another process may still map it
        return false;
    }
};

int run(const Args& a) {
    const fs::path root = a.text("--root", "data/itch/subsets/20190130"), run_dir = a.text("--run-dir", "run");
    EngineOptions options = read_options(a);
    options.recovery_report = run_dir / "recovery.json";
    const std::vector<std::string> names = read_symbols(a);
    std::vector<TradedSymbol> syms;
    for (const auto& n : names) syms.emplace_back(n, static_cast<std::uint16_t>(syms.size()), root / (n + "_ITCH50.bin"), options.trading);
    fs::create_directories(run_dir);

    SessionJournal journal(journal_options(a, root, run_dir, names));
    Ring telemetry(run_dir / "telemetry.ring", 1 << 24), control(run_dir / "control.ring", 1 << 20);
    std::printf("mm_engine: %zu symbols from %s, rings in %s, speed %.0fx from %s\n", syms.size(), root.string().c_str(),
                run_dir.string().c_str(), options.speed, a.text("--start-at", "09:25").c_str());
    std::fflush(stdout);

    Engine(options, syms, journal, telemetry.ring, control.ring, g_stop).run(control.existed);
    if (telemetry.ring.dropped() > 0)
        std::printf("telemetry writes refused (warm path not reading): %llu\n", static_cast<unsigned long long>(telemetry.ring.dropped()));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    try {
        return run(Args(argc, argv));
    } catch (const ejournal::CorruptJournal& e) {
        std::fprintf(stderr, "CORRUPT JOURNAL, not starting: %s\nCheck positions against the venue, then start with --new-session 1.\n", e.what());
        return 3;
    } catch (const ejournal::JournalUnavailable& e) {
        std::fprintf(stderr, "mm_engine: %s\n", e.what());
        return 4;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mm_engine: %s\n", e.what());
        return 1;
    }
}
