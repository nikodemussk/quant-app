// Durable engine journal: what a restarted engine needs to know about itself. Append-only file, one writer.
//
//   header  64 bytes  magic, version, crc, session identity
//   record  [len u32][crc32 u32][seq u64][type u16][sym u16][pad u32][payload], 8-aligned; the crc covers
//           everything after itself, seq increases by exactly one.
//
// Records are handed to the OS with one write() per batch, before the engine tells anyone (telemetry) and
// before the next message is processed. That survives the death of the process. Surviving a power cut needs
// fsync per batch (sync = true), which costs milliseconds on ordinary disks.
//
// Reading: a bad record with nothing valid after it is a torn tail (the write the crash interrupted) and is
// cut off. A bad record with a valid one after it, a sequence gap, or books that do not add up is corruption:
// CorruptJournal is thrown and nothing is guessed. A complete last record with a flipped bit cannot be told
// apart from a torn one; the caller reports the number of bytes cut.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "application/ports.hpp"
#include "schemas/ipc_messages.hpp"

namespace qa::ejournal {

struct CorruptJournal : std::runtime_error { using std::runtime_error::runtime_error; };
// Locked by another engine, or the disk refuses. An engine must not trade without the journal it was told to keep.
struct JournalUnavailable : std::runtime_error { using std::runtime_error::runtime_error; };

enum class RecType : std::uint16_t { SessionStart = 1, Order = 2, Params = 3, Operator = 4, Overlay = 5, Progress = 6, End = 7, Recovered = 8 };

struct FileHeader {
    char magic[8]{'Q', 'A', 'J', 'R', 'N', 'L', '0', '1'};
    std::uint32_t version{1};
    std::uint32_t crc{0};          // of the whole header with this field zero
    std::uint64_t identity{0};     // hash of day, symbols and venue settings
    char label[40]{};
};
static_assert(sizeof(FileHeader) == 64);

struct RecHeader { std::uint32_t len, crc; std::uint64_t seq; std::uint16_t type, sym; std::uint32_t pad; };
static_assert(sizeof(RecHeader) == 24);

struct OrderRec {  // one JournalEvent; fills also carry the fee charged and the position they led to
    std::int64_t ts, price, qty, fee_e4, position_after;
    std::uint64_t id;
    std::uint8_t kind, side, detail, pad[5];
};
static_assert(sizeof(OrderRec) == 56);
struct ParamsRec { std::int64_t ts; ipc::ParamsBlock p; };
struct OperatorRec { std::int64_t ts; std::uint64_t on; };
struct OverlayRec { std::int64_t ts; double bias; std::uint64_t level; };
struct ProgressRec { std::int64_t ts; std::uint64_t processed; };

inline std::uint32_t crc32(const void* data, std::size_t n) noexcept {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

inline std::uint64_t identity_hash(const std::string& s) noexcept {  // FNV-1a
    std::uint64_t h = 1469598103934665603ULL;
    for (const char c : s) { h ^= static_cast<std::uint8_t>(c); h *= 1099511628211ULL; }
    return h;
}

// ---- recovered state ------------------------------------------------------------------------------
struct FillRec { std::int64_t ts, price, qty, fee_e4; std::uint64_t id; bool buy, taker; };

struct OpenOrder {
    bool buy{true}, ioc{false}, acked{false};
    std::int64_t price{0}, leaves{0};
    std::int64_t pending_price{0}, pending_qty{0};  // of an unanswered replace; qty 0 = none
    bool cancel_sent{false};
};

struct SymbolState {
    std::int64_t position{0}, cash_e4{0}, fees_e4{0};
    std::uint64_t last_id{0};
    std::vector<FillRec> fills;
    std::map<std::uint64_t, OpenOrder> open;  // no terminal report in the journal: cannot be proven dead
    bool has_params{false}, operator_on{true};
    ipc::ParamsBlock params{};
    std::uint64_t overlay{0};
    double bias{0};

    // Throws when the record contradicts the books built so far.
    void apply(const OrderRec& r) {
        const auto kind = static_cast<JournalKind>(r.kind);
        auto it = open.find(r.id);
        switch (kind) {
            case JournalKind::OrderSent: {
                OpenOrder o;
                o.buy = r.side == 0; o.ioc = r.detail == 1; o.price = r.price; o.leaves = r.qty;
                if (r.id <= last_id) throw CorruptJournal("order id " + std::to_string(r.id) + " sent twice");
                last_id = r.id;
                open.emplace(r.id, o);
                break;
            }
            case JournalKind::Ack: if (it != open.end()) it->second.acked = true; break;
            case JournalKind::ReplaceSent: if (it != open.end()) { it->second.pending_price = r.price; it->second.pending_qty = r.qty; } break;
            case JournalKind::Replaced:
                if (it != open.end()) { it->second.price = r.price; it->second.leaves = r.qty; it->second.pending_qty = 0; }
                break;
            case JournalKind::CancelSent: if (it != open.end()) it->second.cancel_sent = true; break;
            case JournalKind::Cancelled:
            case JournalKind::Rejected: if (it != open.end()) open.erase(it); break;
            case JournalKind::Fill: {
                const std::int64_t s = r.side == 0 ? 1 : -1;
                position += s * r.qty;
                cash_e4 -= s * r.price * r.qty;
                fees_e4 += r.fee_e4 * r.qty;
                fills.push_back({r.ts, r.price, r.qty, r.fee_e4, r.id, r.side == 0, r.detail != 0});
                if (position != r.position_after)
                    throw CorruptJournal("fill " + std::to_string(fills.size()) + ": position " + std::to_string(position) +
                                         " but the engine recorded " + std::to_string(r.position_after));
                if (it != open.end() && (it->second.leaves -= r.qty) <= 0) open.erase(it);
                break;
            }
            default: break;
        }
    }
};

struct Recovered {
    bool exists{false};       // a journal with a valid header was there
    bool clean_end{false};    // the session was closed properly: nothing to recover
    std::uint64_t identity{0};
    std::string label;
    std::int64_t last_ts{0};  // exchange time of the last record
    std::uint64_t processed{0}, last_seq{0}, records{0}, starts{0};
    std::size_t valid_bytes{0}, torn_bytes{0};
    std::map<std::uint16_t, SymbolState> symbols;
};

namespace detail {
inline bool valid_record(const std::uint8_t* b, std::size_t avail, RecHeader& h) noexcept {
    if (avail < sizeof h) return false;
    std::memcpy(&h, b, sizeof h);
    if (h.len < sizeof h || h.len > 4096 || (h.len & 7) != 0 || h.len > avail) return false;
    return crc32(b + 8, h.len - 8) == h.crc;
}
template <class T>
T payload(const std::uint8_t* b, const RecHeader& h) {
    if (h.len != sizeof h + sizeof(T)) throw CorruptJournal("record " + std::to_string(h.seq) + " has the wrong size for its type");
    T t;
    std::memcpy(&t, b + sizeof h, sizeof t);
    return t;
}
}  // namespace detail

inline Recovered recover(const std::string& path) {
    Recovered r;
    std::ifstream in(path, std::ios::binary);
    if (!in) return r;
    const std::vector<char> raw{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto* d = reinterpret_cast<const std::uint8_t*>(raw.data());
    // Shorter than its header: the crash hit the creation of the file, before any order could exist.
    if (raw.size() < sizeof(FileHeader)) { r.torn_bytes = raw.size(); return r; }
    FileHeader fh;
    std::memcpy(&fh, d, sizeof fh);
    FileHeader z = fh;
    z.crc = 0;
    if (std::memcmp(fh.magic, FileHeader{}.magic, 8) != 0 || crc32(&z, sizeof z) != fh.crc) throw CorruptJournal(path + ": bad file header");
    if (fh.version != 1) throw CorruptJournal(path + ": unknown version");
    r.exists = true;
    r.identity = fh.identity;
    r.label.assign(fh.label, strnlen(fh.label, sizeof fh.label));
    std::size_t off = sizeof fh;
    while (off < raw.size()) {
        RecHeader h;
        if (!detail::valid_record(d + off, raw.size() - off, h)) {
            for (std::size_t o = off + 8; o + sizeof(RecHeader) <= raw.size(); o += 8) {
                RecHeader later;
                if (detail::valid_record(d + o, raw.size() - o, later) && later.seq > r.last_seq)
                    throw CorruptJournal(path + ": damaged at byte " + std::to_string(off) + ", but record " + std::to_string(later.seq) +
                                         " after it is intact, so this is not a torn tail");
            }
            r.torn_bytes = raw.size() - off;
            break;
        }
        if (h.seq != r.last_seq + 1) throw CorruptJournal(path + ": record " + std::to_string(r.last_seq + 1) + " is missing");
        SymbolState& s = r.symbols[h.sym];
        const std::uint8_t* b = d + off;
        std::int64_t ts = 0;
        r.clean_end = false;
        switch (static_cast<RecType>(h.type)) {
            case RecType::Order: { const auto o = detail::payload<OrderRec>(b, h); s.apply(o); ts = o.ts; break; }
            case RecType::Params: { const auto p = detail::payload<ParamsRec>(b, h); s.params = p.p; s.has_params = true; ts = p.ts; break; }
            case RecType::Operator: { const auto p = detail::payload<OperatorRec>(b, h); s.operator_on = p.on != 0; ts = p.ts; break; }
            case RecType::Overlay: { const auto p = detail::payload<OverlayRec>(b, h); s.overlay = p.level; s.bias = p.bias; ts = p.ts; break; }
            case RecType::Progress: { const auto p = detail::payload<ProgressRec>(b, h); r.processed = p.processed; ts = p.ts; break; }
            case RecType::SessionStart: ++r.starts; break;
            case RecType::Recovered: break;
            case RecType::End: r.clean_end = true; break;
            default: throw CorruptJournal(path + ": unknown record type " + std::to_string(h.type));
        }
        if (ts > r.last_ts) r.last_ts = ts;
        r.last_seq = h.seq;
        ++r.records;
        off += h.len;
    }
    r.valid_bytes = off;
    return r;
}

// Orders may have left after the last flush, so the last id in the journal proves nothing, and after two crashes in a row
// neither does a fixed gap. The clock does: ten ids a millisecond, which no engine sends.
[[nodiscard]] constexpr std::uint64_t id_after_crash(std::uint64_t last_in_journal, std::int64_t unix_ms) noexcept {
    const auto by_clock = static_cast<std::uint64_t>(unix_ms) * 10;
    return last_in_journal > by_clock ? last_in_journal : by_clock;
}

// ---- writer ---------------------------------------------------------------------------------------
class Writer {
public:
    // Takes an exclusive lock first, so two engines can never share a run directory.
    explicit Writer(const std::string& path, bool sync = false) : path_(path), sync_(sync) {
#if defined(_WIN32)
        if (_sopen_s(&fd_, path.c_str(), _O_RDWR | _O_CREAT | _O_BINARY, _SH_DENYWR, _S_IREAD | _S_IWRITE) != 0)
            throw JournalUnavailable("cannot open " + path + " (is another engine running here?)");
#else
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0) throw JournalUnavailable("cannot open " + path);
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd_);
            throw JournalUnavailable(path + " is in use: another engine is running here");
        }
#endif
        buf_.reserve(1 << 16);
    }
    ~Writer() {
        if (fd_ < 0) return;
#if defined(_WIN32)
        _close(fd_);
#else
        ::close(fd_);
#endif
    }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    void start_new(std::uint64_t identity, const std::string& label) {
        cut(0);
        FileHeader h;
        h.identity = identity;
        std::memcpy(h.label, label.data(), std::min(label.size(), sizeof h.label));
        h.crc = crc32(&h, sizeof h);
        append(&h, sizeof h);
        seq_ = 0;
        flush();
    }
    void resume(const Recovered& r) { cut(r.valid_bytes); seq_ = r.last_seq; }

    template <class T>
    void add(RecType type, std::uint16_t sym, const T& payload) {
        static_assert(sizeof(T) % 8 == 0 && std::is_trivially_copyable_v<T>);
        std::uint8_t b[sizeof(RecHeader) + sizeof(T)];
        RecHeader h{static_cast<std::uint32_t>(sizeof b), 0, ++seq_, static_cast<std::uint16_t>(type), sym, 0};
        std::memcpy(b, &h, sizeof h);
        std::memcpy(b + sizeof h, &payload, sizeof payload);
        h.crc = crc32(b + 8, sizeof b - 8);
        std::memcpy(b + 4, &h.crc, 4);
        append(b, sizeof b);
    }
    // Hands everything added since the last call to the OS. Throws if the disk refuses: an engine that cannot
    // journal must not trade.
    void flush() {
        std::size_t done = 0;
        while (done < buf_.size()) {
#if defined(_WIN32)
            const int n = _write(fd_, buf_.data() + done, static_cast<unsigned>(buf_.size() - done));
#else
            const auto n = ::write(fd_, buf_.data() + done, buf_.size() - done);
            if (n < 0 && errno == EINTR) continue;
#endif
            if (n <= 0) throw JournalUnavailable("cannot write " + path_);
            done += static_cast<std::size_t>(n);
        }
        if (done > 0 && sync_) {
#if defined(_WIN32)
            const int rc = _commit(fd_);
#elif defined(__APPLE__)
            const int rc = ::fsync(fd_);
#else
            const int rc = ::fdatasync(fd_);
#endif
            if (rc != 0) throw JournalUnavailable("cannot sync " + path_);
        }
        buf_.clear();
    }

private:
    void append(const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);
        buf_.insert(buf_.end(), b, b + n);
    }
    void cut(std::size_t size) {
#if defined(_WIN32)
        const bool ok = _chsize_s(fd_, static_cast<long long>(size)) == 0 && _lseeki64(fd_, 0, SEEK_END) >= 0;
#else
        const bool ok = ::ftruncate(fd_, static_cast<off_t>(size)) == 0 && ::lseek(fd_, 0, SEEK_END) >= 0;
#endif
        if (!ok) throw JournalUnavailable("cannot truncate " + path_);
    }
    std::string path_;
    bool sync_;
    int fd_{-1};
    std::uint64_t seq_{0};
    std::vector<std::uint8_t> buf_;
};

}  // namespace qa::ejournal
