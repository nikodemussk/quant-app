// Writes a synthetic day of one Treasury or TBA future as a DBN file (docs/FUTURES.md).
//
//   synth_futures OUT.dbn [--futures ZNH6] [--date 20260106] [--seed 1] [--price 112] [--rate 1] [--hours 23]
//
// The market in it is invented. It exists to exercise the programs; a PnL made on it is not evidence of anything.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>

#include "apps/synth/futures_day.hpp"

using namespace qa;

namespace {

int run(int argc, char** argv) {
    if (argc < 2 || argv[1][0] == '-') throw std::runtime_error("usage: synth_futures OUT.dbn [--futures ZNH6] [--date YYYYMMDD] [--seed 1] [--price 112] [--rate 1] [--hours 23]");
    std::map<std::string, std::string> a;
    for (int i = 2; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const auto text = [&](const char* name, const char* otherwise) { return a.contains(name) ? a[name] : std::string(otherwise); };

    synth::FuturesDayConfig cfg;
    cfg.symbol = text("--futures", "ZNH6");
    cfg.contract = find_contract(cfg.symbol);
    if (cfg.contract == nullptr || !cfg.contract->is_outright(cfg.symbol)) throw std::runtime_error("--futures needs a contract month, such as ZNH6");
    const auto date = cme::parse_date(text("--date", "20260106"));
    if (!date) throw std::runtime_error("--date is YYYYMMDD");
    cfg.date = *date;
    cfg.seed = std::stoull(text("--seed", "1"));
    cfg.start_points = std::stod(text("--price", "112"));
    cfg.rate = std::stod(text("--rate", "1"));
    cfg.to_ns = cfg.from_ns + static_cast<std::int64_t>(std::stod(text("--hours", "23")) * static_cast<double>(cme::kNsPerHour));
    if (!(cfg.rate > 0) || !(cfg.start_points > 1 && cfg.start_points < 500)) throw std::runtime_error("--rate must be positive and --price a bond price in points");

    const auto bytes = synth::FuturesDay(cfg).make();
    std::FILE* f = std::fopen(argv[1], "wb");
    if (f == nullptr) throw std::runtime_error(std::string("cannot write ") + argv[1]);
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    if (std::fclose(f) != 0 || !written) throw std::runtime_error(std::string("cannot write ") + argv[1]);
    std::printf("%s: %zu bytes, about %zu records of %s. Synthetic: a PnL on it is not evidence.\n", argv[1], bytes.size(), bytes.size() / cme::kMboRecord, cfg.symbol.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "synth_futures: %s\n", e.what());
        return 1;
    }
}
