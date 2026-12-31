// Golden replay: recorded sessions in, the expected journal out.
//
//   golden_replay [--root data/itch/subsets] [--golden tests/golden/journal_hashes.txt] [--update 1]
//
// For each case (a day and a symbol), the ITCH subset is replayed through the decoder, the market maker
// and the simulated venue at the default configuration, and again with count_in_flight as the trading programs run, and three things are checked:
//   determinism  two runs in the same process produce byte-identical journals
//   golden       the journal's hash and the net PnL match the recorded values (any behaviour change shows)
//   book         at every message, the events and level deltas agree and every touched level equals the
//                sum of the live orders the events describe (phase 2's gate, as far as a feed without
//                venue snapshots allows)
// --update 1 rewrites the golden file after an intended change; review the diff before committing it.
// Cases whose data file is missing are skipped, so the suite runs on machines without the market data.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "apps/simulation/replay.hpp"

using namespace qa;
namespace fs = std::filesystem;

namespace {

struct Checked {
    ReplaySession& r;
    std::map<std::pair<int, std::int64_t>, std::int64_t> pending, shadow;
    std::uint64_t messages{0}, violations{0};

    static std::pair<int, std::int64_t> key(Side s, Price p) { return {s == Side::Buy ? 0 : 1, p.v}; }
    void on_event(const MarketEvent& e) {
        std::int64_t d = 0;
        if (e.type == MarketEventType::Submit) d = e.qty.v;
        else if (e.type == MarketEventType::Execute || e.type == MarketEventType::PartialCancel || e.type == MarketEventType::Delete) d = -e.qty.v;
        if (d != 0) { pending[key(e.side, e.price)] += d; shadow[key(e.side, e.price)] += d; }
        r.on_event(e);
    }
    void on_level_delta(Side s, Price p, Qty d) {
        pending[key(s, p)] -= d.v;
        r.on_level_delta(s, p, d);
    }
    void on_message_end(Timestamp t) {
        ++messages;
        for (auto& [k, v] : pending) {
            const std::int64_t sh = shadow[k];
            if (v != 0 || sh < 0 || r.book().level(k.first == 0 ? Side::Buy : Side::Sell, Price{k.second}).v != sh) ++violations;
            if (sh == 0) shadow.erase(k);
        }
        pending.clear();
        r.on_message_end(t);
    }
};

std::uint64_t journal_hash(const MemoryJournal& j) {
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::uint64_t v) { for (int i = 0; i < 8; ++i) { h ^= static_cast<std::uint8_t>(v >> (8 * i)); h *= 1099511628211ULL; } };
    for (const auto& e : j.events()) {
        mix(static_cast<std::uint64_t>(e.ts.ns));
        mix(static_cast<std::uint64_t>(e.kind) | (static_cast<std::uint64_t>(e.side == Side::Buy ? 0 : 1) << 8) | (std::uint64_t{e.detail} << 16));
        mix(e.id.v);
        mix(static_cast<std::uint64_t>(e.price.v));
        mix(static_cast<std::uint64_t>(e.qty.v));
    }
    return h;
}

struct Outcome { std::uint64_t hash{0}, events{0}, messages{0}, violations{0}; double net{0}; };

Outcome run(const fs::path& file, bool check_book, bool count_in_flight) {
    BacktestConfig cfg;
    cfg.mm.book_includes_own_orders = false;
    cfg.mm.count_in_flight = count_in_flight;
    ReplaySession r(cfg);
    Checked chk{r, {}, {}, 0, 0};
    Outcome o;
    if (check_book) {
        itch::EventSource<Checked> src(chk, 1 << 17);
        itch::read_binary_file(file.string(), [&](const std::uint8_t* m, std::size_t n) { src.on_message(m, n); });
    } else {
        itch::EventSource<ReplaySession> src(r, 1 << 17);
        itch::read_binary_file(file.string(), [&](const std::uint8_t* m, std::size_t n) { src.on_message(m, n); });
    }
    o.net = r.finish(Timestamp{16 * 3600 * kNsPerSec}).net_pnl_usd;
    o.hash = journal_hash(r.journal());
    o.events = r.journal().events().size();
    o.messages = chk.messages;
    o.violations = chk.violations;
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const fs::path root = a.count("--root") ? a["--root"] : "data/itch/subsets";
    const fs::path golden = a.count("--golden") ? a["--golden"] : "tests/golden/journal_hashes.txt";
    const bool update = a.count("--update") && a["--update"] == "1";

    // case -> (hash, net cents)
    std::map<std::string, std::pair<std::uint64_t, long long>> expected;
    if (std::ifstream g(golden); g) {
        std::string line;
        while (std::getline(g, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ss(line);
            std::string name, hash;
            long long cents = 0;
            ss >> name >> hash >> cents;
            expected[name] = {std::stoull(hash, nullptr, 16), cents};
        }
    }
    const std::vector<std::string> days = {"20190730", "20190130", "20191230"}, syms = {"AMD", "QQQ", "INTC", "CSCO"};
    std::map<std::string, std::pair<std::uint64_t, long long>> got;
    int failures = 0, ran = 0, skipped = 0;
    for (const auto& d : days)
        for (const auto& s : syms) for (const bool in_flight : {false, true}) {
            const std::string name = d + "/" + s + (in_flight ? "+in-flight" : "");
            const fs::path file = root / d / (s + "_ITCH50.bin");
            if (!fs::exists(file)) { ++skipped; continue; }
            ++ran;
            const Outcome x = run(file, true, in_flight), y = run(file, false, in_flight);
            const long long cents = static_cast<long long>(x.net * 100.0 + (x.net >= 0 ? 0.5 : -0.5));
            got[name] = {x.hash, cents};
            std::vector<std::string> bad;
            if (x.hash != y.hash || x.events != y.events) bad.push_back("not deterministic");
            if (x.violations != 0) bad.push_back(std::to_string(x.violations) + " book violations");
            const auto it = expected.find(name);
            if (!update) {
                if (it == expected.end()) bad.push_back("no golden value (run with --update 1)");
                else if (it->second.first != x.hash || it->second.second != cents) bad.push_back("journal differs from golden");
            }
            std::printf("%-25s %9llu messages %7llu journal events  hash %016llx  net $%9.2f  %s\n", name.c_str(),
                        static_cast<unsigned long long>(x.messages), static_cast<unsigned long long>(x.events),
                        static_cast<unsigned long long>(x.hash), x.net, bad.empty() ? "OK" : "FAIL");
            for (const auto& b : bad) std::printf("    %s\n", b.c_str());
            failures += bad.empty() ? 0 : 1;
        }
    if (update) {
        std::ofstream g(golden);
        g << "# golden_replay: <day>/<symbol> <journal FNV-1a hash> <net PnL in cents>, default configuration; +in-flight: with count_in_flight, as the engine trades\n";
        for (const auto& [k, v] : got) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v.first));
            g << k << ' ' << buf << ' ' << v.second << '\n';
        }
        std::printf("golden file %s rewritten with %zu cases\n", golden.string().c_str(), got.size());
    }
    std::printf("golden_replay: %d ran, %d skipped (no data), %d failed\n", ran, skipped, failures);
    return failures == 0 ? 0 : 1;
}
