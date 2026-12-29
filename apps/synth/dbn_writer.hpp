// Writes DBN version 3 files of the mbo schema, for synthetic days and tests. The reader is
// adapters/inbound/cme/dbn.hpp; tests/fixtures/ holds files made by Databento's own encoder, so that reader and writer
// are not merely tested against each other.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "adapters/inbound/cme/dbn.hpp"

namespace qa::synth {

class DbnWriter {
public:
    // `symbols`: outright symbol and instrument id, valid on `date` (YYYYMMDD) only.
    DbnWriter(std::uint64_t start_utc_ns, std::uint64_t end_utc_ns, std::uint32_t date, std::uint32_t next_date,
              const std::vector<std::pair<std::string, std::uint32_t>>& symbols) {
        const std::uint8_t prefix[8] = {'D', 'B', 'N', 3, 0, 0, 0, 0};
        bytes_.assign(prefix, prefix + 8);
        text("GLBX.MDP3", 16);
        put(cme::kSchemaMbo, 2);
        put(start_utc_ns, 8);
        put(end_utc_ns, 8);
        put(0, 8);   // no record limit
        put(1, 1);   // asked for by raw symbol
        put(0, 1);   // delivered as instrument id
        put(0, 1);   // no send times
        put(kSymbolWidth, 2);
        bytes_.resize(bytes_.size() + 53);
        put(0, 4);   // no schema definition
        put(symbols.size(), 4);
        for (const auto& s : symbols) text(s.first, kSymbolWidth);
        put(0, 4);   // partly found
        put(0, 4);   // not found
        put(symbols.size(), 4);
        for (const auto& [symbol, id] : symbols) {
            text(symbol, kSymbolWidth);
            put(1, 4);
            put(date, 4);
            put(next_date, 4);
            text(std::to_string(id), kSymbolWidth);
        }
        while (bytes_.size() % 8 != 0) bytes_.push_back(0);
        const auto length = static_cast<std::uint32_t>(bytes_.size() - 8);
        for (int i = 0; i < 4; ++i) bytes_[static_cast<std::size_t>(4 + i)] = static_cast<std::uint8_t>(length >> (8 * i));
    }

    void record(const cme::MboRecord& r) {
        put(cme::kMboRecord / 4, 1);
        put(cme::kRtypeMbo, 1);
        put(1, 2);  // publisher: CME Globex
        put(r.instrument, 4);
        put(r.ts_event, 8);
        put(r.order_id, 8);
        put(static_cast<std::uint64_t>(r.price), 8);
        put(r.size, 4);
        put(r.flags, 1);
        put(0, 1);  // channel
        put(static_cast<std::uint8_t>(r.action), 1);
        put(static_cast<std::uint8_t>(r.side), 1);
        put(r.ts_recv, 8);
        put(0, 4);  // time from sending to receiving
        put(r.sequence, 4);
    }

    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }
    [[nodiscard]] std::vector<std::uint8_t> take() noexcept { return std::exchange(bytes_, {}); }

private:
    static constexpr std::size_t kSymbolWidth = 71;
    void put(std::uint64_t v, int width) { for (int i = 0; i < width; ++i) bytes_.push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
    void text(const std::string& s, std::size_t width) {
        for (std::size_t i = 0; i < width; ++i) bytes_.push_back(i < s.size() && i + 1 < width ? static_cast<std::uint8_t>(s[i]) : std::uint8_t{0});
    }
    std::vector<std::uint8_t> bytes_;
};

}  // namespace qa::synth
