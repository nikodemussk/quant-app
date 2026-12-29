// Inbound adapter: Databento's binary format (DBN), versions 1 to 3, uncompressed.
//
// A file is a metadata block (what was asked for, and which instrument id means which symbol) followed by records.
// Everything is little-endian. A record starts with a 16-byte header whose first byte is its length in 4-byte words:
//   length(1) rtype(1) publisher(2) instrument(4) ts_event(8)
// and a market-by-order record (rtype 0xA0) goes on with
//   order_id(8) price(8) size(4) flags(1) channel(1) action(1) side(1) ts_recv(8) ts_in_delta(4) sequence(4)     = 56 bytes
// plus an 8-byte send time when the metadata says so. The three versions differ only in the metadata block.
//
// Stream takes the bytes in pieces of any size and never reads past what it was given. A record that cannot be right
// ends the stream: without a trusted length there is no way to find the next one.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace qa::cme {

[[nodiscard]] inline std::uint16_t le16(const std::uint8_t* p) noexcept { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
[[nodiscard]] inline std::uint32_t le32(const std::uint8_t* p) noexcept {
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
}
[[nodiscard]] inline std::uint64_t le64(const std::uint8_t* p) noexcept { return std::uint64_t{le32(p)} | (std::uint64_t{le32(p + 4)} << 32); }

inline constexpr std::int64_t kUndefPrice = std::numeric_limits<std::int64_t>::max();
inline constexpr std::uint32_t kUndefSize = std::numeric_limits<std::uint32_t>::max();
inline constexpr std::uint64_t kUndefTime = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::uint8_t kRtypeMbo = 0xA0;
inline constexpr std::uint16_t kSchemaMbo = 0, kSchemaMixed = 0xFFFF;
inline constexpr std::size_t kRecordHeader = 16, kMboRecord = 56;

enum RecordFlag : std::uint8_t {
    kFlagLast = 128,        // last record of one exchange event for this instrument: the book is consistent again
    kFlagTopOfBook = 64,    // not a single order but the best level
    kFlagSnapshot = 32,     // replayed state, not something that happens now
    kFlagLevel = 16,        // not a single order but a whole price level
    kFlagBadRecvTime = 8,
    kFlagMaybeBadBook = 4,  // packets were lost for good: the book may be wrong
};

struct MboRecord {
    std::uint32_t instrument{0};
    std::uint64_t ts_event{0};
    std::uint64_t order_id{0};
    std::int64_t price{kUndefPrice};  // billionths of a point
    std::uint32_t size{0};
    std::uint8_t flags{0};
    char action{'N'};
    char side{'N'};
    std::uint64_t ts_recv{0};
    std::uint32_t sequence{0};
};

[[nodiscard]] inline MboRecord read_mbo(const std::uint8_t* r) noexcept {
    return MboRecord{le32(r + 4), le64(r + 8), le64(r + 16), static_cast<std::int64_t>(le64(r + 24)), le32(r + 32), r[36],
                     static_cast<char>(r[38]), static_cast<char>(r[39]), le64(r + 40), le32(r + 52)};
}

struct SymbolInterval {
    std::uint32_t from{0}, to{0};  // YYYYMMDD, `to` excluded
    std::string symbol;            // the instrument id in digits, when the file maps symbols to ids
};
struct SymbolMapping {
    std::string raw;
    std::vector<SymbolInterval> intervals;
};
struct Metadata {
    int version{0};
    std::string dataset;
    std::uint16_t schema{kSchemaMixed};
    std::uint64_t start{0}, end{kUndefTime};
    bool has_send_time{false};
    std::vector<SymbolMapping> mappings;
};

namespace detail {

// Reads forward through a block and refuses to leave it.
class Cursor {
public:
    Cursor(const std::uint8_t* p, std::size_t n) : p_(p), left_(n) {}
    const std::uint8_t* take(std::size_t n) {
        if (n > left_) throw std::runtime_error("DBN metadata is cut short");
        const std::uint8_t* at = p_;
        p_ += n;
        left_ -= n;
        return at;
    }
    std::uint32_t u32() { return le32(take(4)); }
    std::uint64_t u64() { return le64(take(8)); }
    std::string text(std::size_t width) {
        const auto* s = reinterpret_cast<const char*>(take(width));
        const void* end = std::memchr(s, 0, width);
        return std::string(s, end == nullptr ? width : static_cast<std::size_t>(static_cast<const char*>(end) - s));
    }
    // How many entries follow. Each needs at least `width` bytes, so a wild count is caught before anything is reserved.
    std::uint32_t count(std::size_t width) {
        const std::uint32_t n = u32();
        if (n > left_ / width) throw std::runtime_error("DBN metadata is cut short");
        return n;
    }

private:
    const std::uint8_t* p_;
    std::size_t left_;
};

}  // namespace detail

// `block` is everything after the 8-byte prefix ("DBN", version, block length).
[[nodiscard]] inline Metadata parse_metadata(int version, const std::uint8_t* block, std::size_t size) {
    detail::Cursor c(block, size);
    Metadata m;
    m.version = version;
    m.dataset = c.text(16);
    m.schema = le16(c.take(2));
    m.start = c.u64();
    m.end = c.u64();
    (void)c.u64();                    // record limit
    if (version == 1) (void)c.u64();  // record count, dropped in version 2
    (void)c.take(2);                  // symbol types asked for and delivered
    m.has_send_time = *c.take(1) != 0;
    const std::size_t width = version == 1 ? 22 : le16(c.take(2));  // of one symbol
    if (width == 0) throw std::runtime_error("DBN metadata gives symbols no width");
    (void)c.take(version == 1 ? 47 : 53);  // reserved
    (void)c.take(c.u32());                 // schema definition, unused so far
    for (int list = 0; list < 3; ++list) (void)c.take(c.count(width) * width);  // asked for, partly found, not found
    m.mappings.resize(c.count(width + 4));
    for (auto& mapping : m.mappings) {
        mapping.raw = c.text(width);
        mapping.intervals.resize(c.count(width + 8));
        for (auto& i : mapping.intervals) {
            i.from = c.u32();
            i.to = c.u32();
            i.symbol = c.text(width);
        }
    }
    return m;
}

class Stream {
public:
    // Hands each complete record to `on_record(const std::uint8_t*, std::size_t) -> bool`; false stops the stream.
    // Throws std::runtime_error when the metadata is not something this reader understands.
    // Returns false once nothing more is wanted: the handler stopped, or a record was damaged.
    template <class OnRecord>
    bool push(const std::uint8_t* data, std::size_t size, OnRecord&& on_record) {
        if (stopped_) return false;
        buffer_.insert(buffer_.end(), data, data + size);
        std::size_t at = 0;
        if (!have_metadata_) {
            at = try_metadata();
            if (!have_metadata_) return true;
        }
        while (!stopped_ && at < buffer_.size()) {
            const std::size_t len = std::size_t{buffer_[at]} * 4;
            if (len < kRecordHeader) { damaged_ = stopped_ = true; break; }
            if (at + len > buffer_.size()) break;
            ++records_;
            if (!on_record(buffer_.data() + at, len)) stopped_ = true;
            at += len;
        }
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(at));
        return !stopped_;
    }

    [[nodiscard]] bool has_metadata() const noexcept { return have_metadata_; }
    [[nodiscard]] const Metadata& metadata() const noexcept { return metadata_; }
    [[nodiscard]] std::uint64_t records() const noexcept { return records_; }
    [[nodiscard]] bool damaged() const noexcept { return damaged_; }  // a record with an impossible length
    // At the end of the input: bytes of a record that never completed.
    [[nodiscard]] std::size_t cut_short() const noexcept { return stopped_ ? 0 : buffer_.size(); }

private:
    static constexpr std::size_t kPrefix = 8, kMaxMetadata = 256u << 20;

    // Returns the bytes consumed; 0 while the block is incomplete.
    std::size_t try_metadata() {
        const std::uint8_t* p = buffer_.data();
        if (buffer_.size() >= 4 && p[0] == 0x28 && p[1] == 0xB5 && p[2] == 0x2F && p[3] == 0xFD)
            throw std::runtime_error("the file is still compressed: run  zstd -d FILE  first, or  zstd -dc FILE | ... --dbn -");
        if (buffer_.size() < kPrefix) return 0;
        if (std::memcmp(p, "DBN", 3) != 0) throw std::runtime_error("not a DBN file");
        const int version = p[3];
        if (version < 1 || version > 3) throw std::runtime_error("DBN version " + std::to_string(version) + " is not supported (1 to 3 are)");
        const std::size_t length = le32(p + 4);
        if (length > kMaxMetadata) throw std::runtime_error("DBN metadata is impossibly long");
        if (buffer_.size() < kPrefix + length) return 0;
        metadata_ = parse_metadata(version, p + kPrefix, length);
        if (metadata_.schema != kSchemaMbo && metadata_.schema != kSchemaMixed)
            throw std::runtime_error("the DBN file does not hold the mbo schema");
        have_metadata_ = true;
        return kPrefix + length;
    }

    std::vector<std::uint8_t> buffer_;
    Metadata metadata_;
    bool have_metadata_{false}, stopped_{false}, damaged_{false};
    std::uint64_t records_{0};
};

[[nodiscard]] inline bool is_mbo(const std::uint8_t* record, std::size_t len) noexcept { return len >= kMboRecord && record[1] == kRtypeMbo; }

// Reads a whole file ("-" = standard input) through `stream`. Throws when it cannot be opened, read or understood.
template <class OnRecord>
void read_dbn_file(const std::string& path, Stream& stream, OnRecord&& on_record) {
    struct Closer { void operator()(std::FILE* f) const noexcept { if (f != stdin) std::fclose(f); } };
    std::FILE* f = path == "-" ? stdin : std::fopen(path.c_str(), "rb");
    if (f == nullptr) throw std::runtime_error("cannot open " + path);
    const std::unique_ptr<std::FILE, Closer> owner(f);
    std::vector<std::uint8_t> chunk(4u << 20);
    for (;;) {
        const std::size_t got = std::fread(chunk.data(), 1, chunk.size(), f);
        if (got > 0 && !stream.push(chunk.data(), got, on_record)) return;
        if (got < chunk.size()) break;
    }
    if (std::ferror(f) != 0) throw std::runtime_error("read error in " + path);
    if (!stream.has_metadata()) throw std::runtime_error(path + " is empty or ends inside its metadata");
}

}  // namespace qa::cme
