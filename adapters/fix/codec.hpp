// FIX tag=value codec: FIXT.1.1 framing, a strict parser and an encoder. No allocation, no I/O, bounded everywhere.
//
//   frame()    finds one message in a byte stream and checks BodyLength and CheckSum
//   parse()    splits it into fields and checks structure (order, duplicates, groups, data lengths)
//   Encoder    writes a message front to back; refuses values that could inject a field
#pragma once

#include <array>
#include <bitset>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "domain/shared_kernel/types.hpp"

namespace qa::fix {

inline constexpr char kSoh = '\x01';
inline constexpr std::string_view kBeginString = "FIXT.1.1";
inline constexpr std::size_t kMaxMessage = 8192;  // whole message, both directions
inline constexpr std::size_t kMaxFields = 256;
inline constexpr std::uint32_t kMaxTag = 65535;
inline constexpr std::uint64_t kMaxGroupCount = 64;

namespace tag {
enum : std::uint32_t {
    Account = 1, AvgPx = 6, BeginSeqNo = 7, BeginString = 8, BodyLength = 9, CheckSum = 10, ClOrdID = 11, CumQty = 14,
    EndSeqNo = 16, ExecID = 17, LastPx = 31, LastQty = 32, MsgSeqNum = 34, MsgType = 35, NewSeqNo = 36, OrderID = 37,
    OrderQty = 38, OrdStatus = 39, OrdType = 40, OrigClOrdID = 41, PossDupFlag = 43, Price = 44, RefSeqNum = 45,
    SenderCompID = 49, SendingTime = 52, Side = 54, Symbol = 55, TargetCompID = 56, Text = 58, TimeInForce = 59,
    TransactTime = 60, RawDataLength = 95, RawData = 96, PossResend = 97, EncryptMethod = 98, CxlRejReason = 102,
    OrdRejReason = 103, HeartBtInt = 108, TestReqID = 112, OrigSendingTime = 122, GapFillFlag = 123,
    ResetSeqNumFlag = 141, ExecType = 150, LeavesQty = 151, RefTagID = 371, RefMsgType = 372, SessionRejectReason = 373,
    BusinessRejectRefID = 379, BusinessRejectReason = 380, CxlRejResponseTo = 434, TestMessageIndicator = 464,
    Username = 553, Password = 554, MassStatusReqID = 584, MassStatusReqType = 585, OrdStatusReqID = 790,
    LastLiquidityInd = 851, TotNumReports = 911, LastRptRequested = 912, NewPassword = 925, ApplVerID = 1128,
    DefaultApplVerID = 1137, SessionStatus = 1409
};
}

// SessionRejectReason(373) values this codec and the session produce.
enum : int {
    kOk = -1, kInvalidTag = 0, kRequiredTagMissing = 1, kTagNotDefined = 2, kTagWithoutValue = 4, kValueIncorrect = 5, kBadFormat = 6,
    kCompIdProblem = 9, kSendingTimeAccuracy = 10, kInvalidMsgType = 11, kTagRepeated = 13, kTagOutOfOrder = 14,
    kGroupOutOfOrder = 15, kGroupCount = 16, kFieldTooLarge = 99
};

// ---- numbers and times: strict, overflow-safe ------------------------------------------------------

// Digits only (no sign, no blanks), at most `max`.
[[nodiscard]] inline std::optional<std::uint64_t> parse_uint(std::string_view s, std::uint64_t max = std::numeric_limits<std::int64_t>::max()) noexcept {
    if (s.empty() || s.size() > 19) return std::nullopt;
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + static_cast<std::uint64_t>(c - '0');  // 19 digits always fit in 64 bits
    }
    if (v > max) return std::nullopt;
    return v;
}

// FIX float to an integer number of 10^-Decimals. `exact` is false when further non-zero digits were dropped.
template <std::size_t Decimals>
[[nodiscard]] inline std::optional<std::int64_t> parse_fixed(std::string_view s, bool* exact = nullptr) noexcept {
    if (exact) *exact = true;
    const bool neg = !s.empty() && s.front() == '-';
    if (neg) s.remove_prefix(1);
    const std::size_t dot = s.find('.');
    const std::string_view whole = s.substr(0, dot), frac = dot == std::string_view::npos ? std::string_view{} : s.substr(dot + 1);
    if (whole.empty() && frac.empty()) return std::nullopt;
    if (whole.size() > 17 - Decimals || frac.size() > 18) return std::nullopt;  // below 10^17
    std::int64_t v = 0;
    for (char c : whole) { if (c < '0' || c > '9') return std::nullopt; v = v * 10 + (c - '0'); }
    for (std::size_t i = 0; i < Decimals; ++i) {
        const char c = i < frac.size() ? frac[i] : '0';
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + (c - '0');
    }
    for (std::size_t i = Decimals; i < frac.size(); ++i) {
        if (frac[i] < '0' || frac[i] > '9') return std::nullopt;
        if (frac[i] != '0' && exact) *exact = false;
    }
    return neg ? -v : v;
}
[[nodiscard]] inline std::optional<std::int64_t> parse_e4(std::string_view s, bool* exact = nullptr) noexcept { return parse_fixed<4>(s, exact); }

// Whole shares; "100.00" is accepted, "100.5" is not.
[[nodiscard]] inline std::optional<std::int64_t> parse_qty(std::string_view s) noexcept {
    bool exact = false;
    const auto v = parse_e4(s, &exact);
    if (!v || !exact || *v < 0 || *v % 10'000 != 0) return std::nullopt;
    return *v / 10'000;
}

[[nodiscard]] constexpr std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) noexcept {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

// UTCTimestamp: YYYYMMDD-HH:MM:SS with an optional fraction of 1 to 12 digits. Nanoseconds since the epoch.
[[nodiscard]] inline std::optional<std::int64_t> parse_time(std::string_view s) noexcept {
    if (s.size() < 17 || s[8] != '-' || s[11] != ':' || s[14] != ':') return std::nullopt;
    auto num = [&](std::size_t at, std::size_t n) { return parse_uint(s.substr(at, n)); };
    const auto y = num(0, 4), mo = num(4, 2), d = num(6, 2), h = num(9, 2), mi = num(12, 2), se = num(15, 2);
    if (!y || !mo || !d || !h || !mi || !se) return std::nullopt;
    if (*y < 1970 || *y > 2200 || *mo < 1 || *mo > 12 || *d < 1 || *h > 23 || *mi > 59 || *se > 60) return std::nullopt;
    static constexpr unsigned kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (*y % 4 == 0 && *y % 100 != 0) || *y % 400 == 0;
    if (*d > kDays[*mo - 1] + (*mo == 2 && leap ? 1U : 0U)) return std::nullopt;
    std::int64_t frac = 0;
    if (s.size() > 17) {
        if (s[17] != '.' || s.size() < 19 || s.size() > 30) return std::nullopt;
        std::int64_t scale = 100'000'000;
        for (char c : s.substr(18)) {
            if (c < '0' || c > '9') return std::nullopt;
            frac += (c - '0') * scale;
            scale /= 10;
        }
    }
    const std::int64_t days = days_from_civil(static_cast<std::int64_t>(*y), static_cast<unsigned>(*mo), static_cast<unsigned>(*d));
    return (days * 86'400 + static_cast<std::int64_t>(*h * 3600 + *mi * 60 + *se)) * kNsPerSec + frac;
}

// ---- framing -------------------------------------------------------------------------------------------

[[nodiscard]] inline unsigned checksum(const char* p, std::size_t n) noexcept {
    std::uint32_t s = 0;
    for (std::size_t i = 0; i < n; ++i) s += static_cast<unsigned char>(p[i]);
    return s & 0xFF;
}

struct Frame {
    enum Status : std::uint8_t {
        NeedMore,      // nothing to do until more bytes arrive
        Ready,         // p[0, bytes) is a message with a correct BodyLength and CheckSum
        Garbled,       // drop `bytes` and look again; the FIX rule is to ignore such a message
        WrongVersion   // a complete, intact message in another BeginString
    } status;
    std::size_t bytes;
};

[[nodiscard]] inline Frame frame(const char* p, std::size_t n) noexcept {
    static constexpr std::string_view kStart = "8=FIX";
    const std::string_view s(p, n);
    if (n < kStart.size() ? kStart.substr(0, n) != s : !s.starts_with(kStart)) {
        const std::size_t at = s.find(kStart, 1);
        if (at != std::string_view::npos) return {Frame::Garbled, at};
        for (std::size_t keep = std::min(n - 1, kStart.size() - 1); keep > 0; --keep)  // the start may be cut off
            if (kStart.starts_with(s.substr(n - keep))) return {Frame::Garbled, n - keep};
        return {Frame::Garbled, n};
    }
    const Frame bad{Frame::Garbled, kStart.size()};
    const std::size_t e = s.substr(0, 16).find(kSoh);
    if (e == std::string_view::npos) return n >= 16 ? bad : Frame{Frame::NeedMore, 0};
    const std::size_t digits = e + 3;
    if (n < digits) return s.substr(e + 1) == std::string_view("9=").substr(0, n - e - 1) ? Frame{Frame::NeedMore, 0} : bad;
    if (s[e + 1] != '9' || s[e + 2] != '=') return bad;
    std::size_t body = 0, i = digits;
    for (; i < n && i < digits + 6 && s[i] >= '0' && s[i] <= '9'; ++i) body = body * 10 + static_cast<std::size_t>(s[i] - '0');
    if (i == n && i < digits + 6) return {Frame::NeedMore, 0};
    if (i == digits || i >= n || s[i] != kSoh) return bad;
    const std::size_t head = i + 1, total = head + body + 7;
    if (body < 5 || total > kMaxMessage) return bad;
    if (n < total) return {Frame::NeedMore, 0};
    const char* t = p + total - 7;
    if (t[-1] != kSoh || t[0] != '1' || t[1] != '0' || t[2] != '=' || t[6] != kSoh) return bad;
    const auto sum = parse_uint({t + 3, 3});
    // The length adds up but the sum does not: drop all of it, so nothing inside its fields is read as a message.
    if (!sum || *sum != checksum(p, total - 7)) return {Frame::Garbled, total};
    return {s.substr(2, e - 2) == kBeginString ? Frame::Ready : Frame::WrongVersion, total};
}

// ---- parsing ----------------------------------------------------------------------------------------------

struct Field { std::uint32_t tag; std::uint16_t off, len; };

[[nodiscard]] constexpr bool is_header_tag(std::uint32_t t) noexcept {
    switch (t) {
        case 8: case 9: case 34: case 35: case 43: case 49: case 50: case 52: case 56: case 57: case 90: case 91: case 97:
        case 115: case 116: case 122: case 128: case 129: case 142: case 143: case 144: case 145: case 212: case 213:
        case 347: case 369: case 627: case 628: case 629: case 630: case 1128: case 1129: case 1156: return true;
        default: return false;
    }
}

// Length field -> the data field that must follow it (0: not a length field).
[[nodiscard]] constexpr std::uint32_t data_field(std::uint32_t len_tag) noexcept {
    switch (len_tag) {
        case 90: return 91; case 93: return 89; case 95: return 96; case 212: return 213; case 348: return 349;
        case 350: return 351; case 352: return 353; case 354: return 355; case 356: return 357; case 358: return 359;
        case 360: return 361; case 362: return 363; case 364: return 365; case 445: return 446; case 618: return 619;
        case 621: return 622; case 1401: return 1402; case 1403: return 1404;
        default: return 0;
    }
}

// The repeating groups that can appear in the messages we read. The first member starts each entry; members from
// `nested` on belong to a group inside the group and may repeat within an entry.
struct GroupDef { std::uint32_t count; std::array<std::uint32_t, 10> member; std::uint8_t members, nested; };
inline constexpr GroupDef kGroups[] = {
    {453, {448, 447, 452, 802, 523, 803}, 6, 3},          // NoPartyIDs (NoPartySubIDs inside)
    {384, {372, 385, 1130, 1406, 1131, 1410}, 6, 6},      // NoMsgTypes (Logon)
    {627, {628, 629, 630}, 3, 3},                         // NoHops
    {382, {375, 337, 437, 438, 655}, 5, 5},               // NoContraBrokers
    {136, {137, 138, 139, 891}, 4, 4},                    // NoMiscFees
    {454, {455, 456}, 2, 2},                              // NoSecurityAltID
    {1362, {1363, 1364, 1365, 1443}, 4, 4},               // NoFills
    {768, {769, 770, 771}, 3, 3},                         // NoTrdRegTimestamps
};

struct Message {
    const char* data{nullptr};
    std::size_t size{0};
    std::size_t count{0};
    std::size_t body{0};  // index of the first field after the header
    std::array<Field, kMaxFields> field;

    [[nodiscard]] std::string_view value(const Field& f) const noexcept { return {data + f.off, f.len}; }
    // First occurrence; empty when absent (an empty value never parses).
    [[nodiscard]] std::string_view get(std::uint32_t t) const noexcept {
        for (std::size_t i = 0; i < count; ++i) if (field[i].tag == t) return value(field[i]);
        return {};
    }
    [[nodiscard]] bool has(std::uint32_t t) const noexcept { return get(t).data() != nullptr; }
    [[nodiscard]] std::string_view type() const noexcept { return count > 2 ? value(field[2]) : std::string_view{}; }
    [[nodiscard]] char ch(std::uint32_t t) const noexcept { const auto v = get(t); return v.size() == 1 ? v[0] : '\0'; }
    [[nodiscard]] bool yes(std::uint32_t t) const noexcept { return ch(t) == 'Y'; }
};

struct ParseResult {
    int reason{kOk};  // SessionRejectReason, or kOk
    std::uint32_t ref_tag{0};
    [[nodiscard]] explicit operator bool() const noexcept { return reason == kOk; }
};

// Splits a framed message. On a structural error the fields read so far stay available, so the caller can still
// find MsgSeqNum and reject by number.
[[nodiscard]] inline ParseResult parse(const char* p, std::size_t n, Message& m) noexcept {
    m.data = p; m.size = n; m.count = 0; m.body = 0;
    ParseResult first_error;
    auto error = [&](int why, std::uint32_t t) { if (first_error) first_error = {why, t}; };
    std::bitset<2048> seen;
    const GroupDef* group = nullptr;
    std::uint64_t want = 0, entries = 0;
    std::uint32_t in_entry = 0;
    auto end_group = [&] { if (group && entries != want) error(kGroupCount, group->count); group = nullptr; };
    std::uint32_t data_tag = 0;
    std::size_t data_len = 0, i = 0;
    if (n > kMaxMessage) return {kFieldTooLarge, 0};
    while (i < n) {
        std::uint32_t t = 0;
        const std::size_t t0 = i;
        while (i < n && p[i] >= '0' && p[i] <= '9' && t <= kMaxTag) t = t * 10 + static_cast<std::uint32_t>(p[i++] - '0');
        if (i == t0 || i >= n || p[i] != '=' || t == 0 || t > kMaxTag || p[t0] == '0') { error(kInvalidTag, t > kMaxTag ? 0 : t); return first_error; }
        const std::size_t v = ++i;
        std::size_t len;
        if (data_tag != 0) {
            if (t != data_tag) { error(kValueIncorrect, data_tag); return first_error; }
            if (data_len >= n - v || p[v + data_len] != kSoh) { error(kValueIncorrect, data_tag); return first_error; }
            len = data_len;
            data_tag = 0;
        } else {
            const void* e = std::memchr(p + v, kSoh, n - v);
            if (e == nullptr) { error(kBadFormat, t); return first_error; }
            len = static_cast<std::size_t>(static_cast<const char*>(e) - (p + v));
        }
        i = v + len + 1;
        if (m.count == kMaxFields) { error(kFieldTooLarge, t); return first_error; }
        m.field[m.count] = Field{t, static_cast<std::uint16_t>(v), static_cast<std::uint16_t>(len)};
        const std::size_t idx = m.count++;
        if (len == 0) error(kTagWithoutValue, t);
        if (const std::uint32_t d = data_field(t); d != 0) {
            const auto l = parse_uint({p + v, len}, kMaxMessage);
            if (!l) { error(kBadFormat, t); return first_error; }
            data_tag = d;
            data_len = static_cast<std::size_t>(*l);
        }
        // Order: 8, 9, 35 first; the header before the body; 10 last.
        if (idx < 3 && t != (idx == 0 ? tag::BeginString : idx == 1 ? tag::BodyLength : tag::MsgType)) error(kTagOutOfOrder, t);
        if (is_header_tag(t)) { if (m.body != 0) error(kTagOutOfOrder, t); }
        else if (m.body == 0) m.body = idx;
        if (t == tag::CheckSum && i != n) error(kTagOutOfOrder, t);
        // Groups and duplicates.
        if (group) {
            std::uint8_t k = 0;
            while (k < group->members && group->member[k] != t) ++k;
            if (k == group->members) end_group();
            else {
                if (k == 0) { ++entries; in_entry = 1; if (entries > want) error(kGroupCount, group->count); }
                else if (entries == 0) error(kGroupOutOfOrder, t);
                else if (k < group->nested) { if (in_entry & (1U << k)) error(kTagRepeated, t); in_entry |= 1U << k; }
                continue;
            }
        }
        bool dup = false;
        if (t < seen.size()) { dup = seen[t]; seen[t] = true; }
        else for (std::size_t j = 0; j < idx; ++j) dup |= m.field[j].tag == t;
        if (dup) error(kTagRepeated, t);
        for (const GroupDef& g : kGroups) {
            if (g.count != t) continue;
            const auto c = parse_uint({p + v, len}, kMaxGroupCount);
            if (!c) { error(kBadFormat, t); break; }
            group = &g; want = *c; entries = 0; in_entry = 0;
        }
    }
    end_group();
    if (data_tag != 0) error(kValueIncorrect, data_tag);
    if (m.count < 4 || m.field[m.count - 1].tag != tag::CheckSum) error(kTagOutOfOrder, tag::CheckSum);
    if (m.body == 0) m.body = m.count;
    return first_error;
}

// ---- encoding ----------------------------------------------------------------------------------------------

// Values we send are printable ASCII only: no SOH, so nothing a caller passes in can start a new field.
[[nodiscard]] inline bool clean(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (char c : s) if (c < 0x20 || c > 0x7e) return false;
    return true;
}

class Encoder {
public:
    void begin(std::string_view msg_type) noexcept { n_ = kBody; ok_ = true; str(tag::MsgType, msg_type); }

    void str(std::uint32_t t, std::string_view v) noexcept {
        if (!clean(v)) { ok_ = false; return; }
        raw(t, v);
    }
    void ch(std::uint32_t t, char c) noexcept { str(t, {&c, 1}); }
    void num(std::uint32_t t, std::uint64_t v) noexcept {
        if (!room(32)) return;
        put_tag(t);
        put_uint(v);
        buf_[n_++] = kSoh;
    }
    void price(std::uint32_t t, Price px) noexcept {  // always four decimals, from the integer
        if (!room(40)) return;
        put_tag(t);
        std::uint64_t v = px.v < 0 ? 0 - static_cast<std::uint64_t>(px.v) : static_cast<std::uint64_t>(px.v);
        if (px.v < 0) buf_[n_++] = '-';
        put_uint(v / 10'000);
        v %= 10'000;
        buf_[n_++] = '.';
        for (std::uint64_t d = 1000; d != 0; d /= 10) buf_[n_++] = static_cast<char>('0' + v / d % 10);
        buf_[n_++] = kSoh;
    }
    void time(std::uint32_t t, std::int64_t utc_ns) noexcept {  // milliseconds
        if (!room(40)) return;
        const std::int64_t sec = utc_ns / kNsPerSec;
        if (utc_ns < 0 || sec >= 7'258'118'400) { ok_ = false; return; }  // year 2200
        if (sec != cached_sec_) format_second(sec);
        put_tag(t);
        std::memcpy(&buf_[n_], cached_.data(), 17);
        n_ += 17;
        const auto ms = static_cast<unsigned>(utc_ns / kNsPerMs % 1000);
        buf_[n_++] = '.';
        buf_[n_++] = static_cast<char>('0' + ms / 100);
        buf_[n_++] = static_cast<char>('0' + ms / 10 % 10);
        buf_[n_++] = static_cast<char>('0' + ms % 10);
        buf_[n_++] = kSoh;
    }
    void bytes(std::uint32_t len_tag, std::string_view v) noexcept {  // a length field and its data field
        num(len_tag, v.size());
        raw(data_field(len_tag), v);
    }
    // Already encoded fields, taken from a message we built earlier (resends).
    void copy(std::string_view fields) noexcept {
        if (!room(fields.size())) return;
        std::memcpy(&buf_[n_], fields.data(), fields.size());
        n_ += fields.size();
    }

    // Completes BeginString, BodyLength and CheckSum. Empty when anything was refused.
    [[nodiscard]] std::string_view finish() noexcept {
        if (!ok_ || !room(8)) return {};
        std::size_t s = kBody;  // written backwards, so BodyLength needs no padding
        buf_[--s] = kSoh;
        for (std::size_t v = n_ - kBody; v != 0; v /= 10) buf_[--s] = static_cast<char>('0' + v % 10);
        s -= 13;
        std::memcpy(&buf_[s], "8=FIXT.1.1\x01" "9=", 13);
        const unsigned sum = checksum(&buf_[s], n_ - s);
        std::memcpy(&buf_[n_], "10=", 3);
        buf_[n_ + 3] = static_cast<char>('0' + sum / 100);
        buf_[n_ + 4] = static_cast<char>('0' + sum / 10 % 10);
        buf_[n_ + 5] = static_cast<char>('0' + sum % 10);
        buf_[n_ + 6] = kSoh;
        return {&buf_[s], n_ + 7 - s};
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
    static constexpr std::size_t kBody = 32;  // room in front for "8=FIXT.1.1|9=NNNN|"

    [[nodiscard]] bool room(std::size_t k) noexcept {
        if (n_ + k + 8 <= kMaxMessage) return ok_;
        return ok_ = false;
    }
    void raw(std::uint32_t t, std::string_view v) noexcept {
        if (!room(v.size() + 12)) return;
        put_tag(t);
        std::memcpy(&buf_[n_], v.data(), v.size());
        n_ += v.size();
        buf_[n_++] = kSoh;
    }
    void put_tag(std::uint32_t t) noexcept { put_uint(t); buf_[n_++] = '='; }
    void put_uint(std::uint64_t v) noexcept { n_ = static_cast<std::size_t>(std::to_chars(&buf_[n_], &buf_[n_] + 20, v).ptr - buf_.data()); }
    void format_second(std::int64_t sec) noexcept {
        std::int64_t days = sec / 86'400 + 719'468;
        const std::int64_t rem = sec % 86'400, era = days / 146'097;
        const auto doe = static_cast<unsigned>(days - era * 146'097);
        const unsigned yoe = (doe - doe / 1460 + doe / 36'524 - doe / 146'096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const unsigned mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
        const auto y = static_cast<unsigned>(static_cast<std::int64_t>(yoe) + era * 400 + (m <= 2 ? 1 : 0));
        auto two = [&](std::size_t at, unsigned v) { cached_[at] = static_cast<char>('0' + v / 10); cached_[at + 1] = static_cast<char>('0' + v % 10); };
        two(0, y / 100); two(2, y % 100); two(4, m); two(6, d);
        cached_[8] = '-';
        two(9, static_cast<unsigned>(rem / 3600)); cached_[11] = ':';
        two(12, static_cast<unsigned>(rem / 60 % 60)); cached_[14] = ':';
        two(15, static_cast<unsigned>(rem % 60));
        cached_sec_ = sec;
    }

    std::array<char, kMaxMessage> buf_{};
    std::size_t n_{kBody};
    bool ok_{true};
    std::int64_t cached_sec_{-1};
    std::array<char, 17> cached_{};
};

// ---- logging -------------------------------------------------------------------------------------------------

[[nodiscard]] constexpr bool is_secret_tag(std::uint32_t t) noexcept {
    return t == tag::Password || t == tag::NewPassword || t == tag::RawData || t == 1402 || t == 1404 || t == 89 || t == 91;
}

// One printable line: '|' for SOH, secrets replaced, other control bytes as '?'. Works on garbled input too: anything
// after a secret tag is hidden up to the next SOH, or to the end if the message does not parse.
[[nodiscard]] inline std::string printable(std::string_view s) {
    std::string out;
    std::size_t i = 0;
    bool hide_rest = false;
    while (i < s.size()) {
        const std::size_t eq = s.find('=', i), end = s.find(kSoh, i);
        const bool named = eq != std::string_view::npos && (end == std::string_view::npos || eq < end);
        const std::uint64_t t = named ? parse_uint(s.substr(i, eq - i), kMaxTag).value_or(0) : 0;
        if (hide_rest) { out += "***"; break; }
        const std::string_view text = s.substr(i, (end == std::string_view::npos ? s.size() : end) - i);
        const bool buried = t == 0 && (text.find("554=") != std::string_view::npos || text.find("925=") != std::string_view::npos ||
                                   text.find("96=") != std::string_view::npos);  // a damaged tag in front of a secret
        if (buried) { out += "***"; break; }
        if (is_secret_tag(static_cast<std::uint32_t>(t))) {
            out += std::to_string(t) + "=***|";
            if (t == tag::RawData || t == 89 || t == 91 || t == 1402 || t == 1404) { hide_rest = true; }  // may contain SOH
        } else {
            for (char c : text) out += c < 0x20 || c > 0x7e ? '?' : c;
            if (end != std::string_view::npos) out += '|';
        }
        if (end == std::string_view::npos) break;
        i = end + 1;
    }
    return out;
}

}  // namespace qa::fix
