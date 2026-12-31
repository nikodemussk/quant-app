// Which contract and which trade date a DBN file holds, and its replay into a sink.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/inbound/cme/dbn.hpp"
#include "adapters/inbound/cme/exchange_day.hpp"
#include "adapters/inbound/cme/mbo_events.hpp"
#include "domain/instruments/contract_spec.hpp"

namespace qa::futures {

struct Wanted {
    std::string symbol;                                  // ZN, ZNH6 or ZN.c.0
    const ContractSpec* contract{nullptr};
    std::optional<std::uint32_t> instrument;             // --instrument
    std::optional<std::chrono::year_month_day> date;     // --date
};

// The product in a symbol: ZN, ZNH6, or Databento's ZN.c.0 and ZN.FUT.
inline const ContractSpec& contract_of(const std::string& symbol) {
    const ContractSpec* c = find_contract(symbol.substr(0, symbol.find('.')));
    if (c == nullptr) throw std::runtime_error("unknown futures contract " + symbol + " (known: ZT ZF ZN TN ZB UB and TBA coupons 20U to 70U)");
    return *c;
}

inline std::uint32_t parse_instrument(const std::string& s) {
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (s.empty() || s[0] < '0' || s[0] > '9' || *end != '\0' || v > 0xFFFFFFFFull) throw std::runtime_error("not an instrument id: '" + s + "'");
    return static_cast<std::uint32_t>(v);
}

inline std::uint32_t yyyymmdd(std::chrono::year_month_day d) {
    return static_cast<std::uint32_t>(static_cast<int>(d.year())) * 10'000 + static_cast<unsigned>(d.month()) * 100 + static_cast<unsigned>(d.day());
}

// The instrument ids the file's symbol table gives for the wanted symbol on that date.
inline std::set<std::uint32_t> mapped_instruments(const cme::Metadata& m, const Wanted& w, std::uint32_t date) {
    std::set<std::uint32_t> ids;
    for (const auto& s : m.mappings) {
        const bool ours = s.raw == w.symbol || (w.symbol == w.contract->root && (w.contract->is_outright(s.raw) || s.raw.starts_with(w.symbol + ".")));
        if (!ours) continue;
        for (const auto& i : s.intervals)
            if (i.from <= date && date < i.to && !i.symbol.empty()) ids.insert(parse_instrument(i.symbol));
    }
    return ids;
}

// An instrument id given by hand may belong to another product. ZF read as ZT would fit the tick grid and be wrong by a
// factor of two, so the symbol table is asked, when it knows the id.
inline void check_product(const cme::Metadata& m, const Wanted& w, std::uint32_t instrument) {
    for (const auto& s : m.mappings)
        for (const auto& i : s.intervals)
            if (const ContractSpec* c = find_contract(s.raw); c != nullptr && c->root != w.contract->root && i.symbol == std::to_string(instrument))
                throw std::runtime_error("instrument " + i.symbol + " is " + s.raw + ", not " + w.symbol);
}

struct DayReport {
    std::uint32_t instrument{0};
    std::chrono::year_month_day date{};
    cme::FeedCounts counts;
    Timestamp last{};
    std::uint64_t other_records{0};      // not market-by-order
    std::size_t cut_short{0};            // bytes of a last, incomplete record
    bool damaged{false}, reached_end_of_day{false};
};

// Decides contract and date from the metadata, asks `start(instrument, date)` for the sink, and replays the trade date
// into it. Records after the trade date ends (17:00 New York) belong to the next one and are not read.
template <class Sink, class Start>
DayReport replay_dbn(const std::string& path, const Wanted& want, Start&& start) {
    cme::Stream stream;
    DayReport report;
    std::optional<cme::MboEventSource<Sink>> source;

    const auto begin = [&](const cme::MboRecord& first) {
        const cme::Metadata& m = stream.metadata();
        const std::uint64_t from = m.start != 0 && m.start < (std::uint64_t{1} << 62) ? m.start : first.ts_recv;
        if (!want.date && from >= (std::uint64_t{1} << 62)) throw std::runtime_error("the file does not say when it starts: give --date YYYYMMDD");
        report.date = want.date ? *want.date : cme::trade_date(static_cast<std::int64_t>(from));
        if (want.instrument) {
            report.instrument = *want.instrument;
            check_product(m, want, report.instrument);
        } else {
            const auto ids = mapped_instruments(m, want, yyyymmdd(report.date));
            if (ids.size() != 1) {
                std::string list;
                for (const auto id : ids) list += " " + std::to_string(id);
                throw std::runtime_error(ids.empty() ? "the file's symbol table has no single " + want.symbol + " on that date: give --instrument ID"
                                                     : "several contracts match " + want.symbol + " (" + list + " ): name the month, or give --instrument ID");
            }
            report.instrument = *ids.begin();
        }
        source.emplace(start(report.instrument, report.date), *want.contract, report.instrument, cme::new_york_midnight(report.date), std::size_t{1} << 16);
    };

    cme::read_dbn_file(path, stream, [&](const std::uint8_t* bytes, std::size_t len) {
        if (!cme::is_mbo(bytes, len)) { ++report.other_records; return true; }
        const cme::MboRecord r = cme::read_mbo(bytes);
        if (!source) begin(r);
        if (r.instrument == report.instrument)
            if (const auto t = source->time_of(r); t && *t > cme::kTradeDateEnds) { report.reached_end_of_day = true; return false; }
        (void)source->on_record(r);
        return true;
    });
    if (!source) throw std::runtime_error(path + " holds no market-by-order records");
    source->finish();
    report.counts = source->counts();
    report.last = source->now();
    report.cut_short = stream.cut_short();
    report.damaged = stream.damaged();
    return report;
}

}  // namespace qa::futures
