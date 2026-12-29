// FIXT.1.1 session layer: sequence numbers, logon and logout, heartbeats, gap detection and recovery.
//
// Transport-agnostic and clock-driven: the owner feeds it bytes and the time, and it writes through SessionIo. It
// opens no sockets, starts no threads and never blocks. One session per connection; single-threaded.
//
// Policies that matter for trading:
//  - every message is in the store before it is sent, and every received one before the application sees it;
//  - on a ResendRequest the application decides per message type what may be sent again. Orders never are: they are
//    gap-filled, and the application is told so it can ask the venue what became of them;
//  - messages that arrive ahead of a gap are dropped and asked for again, so the application sees strict order.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <optional>
#include <string_view>

#include "adapters/fix/codec.hpp"
#include "adapters/fix/message_store.hpp"

namespace qa::fix {

struct SessionIo {
    virtual ~SessionIo() = default;
    virtual bool write(std::string_view bytes) noexcept = 0;  // all of it queued, or false: the connection is finished
    virtual void close() noexcept = 0;
};

struct SessionApp {
    virtual ~SessionApp() = default;
    virtual void on_logon() noexcept = 0;
    virtual void on_logout(std::string_view reason) noexcept = 0;  // the session ended, for whatever reason
    // An application message, in sequence, already recorded. False: this message type is not supported.
    virtual bool on_message(const Message& m) noexcept = 0;
    // May this message of ours be sent again (PossDupFlag=Y) when the other side missed it?
    virtual bool may_resend(std::string_view msg_type) noexcept = 0;
    // The other side asked for `ours` again and was told to skip it, or refused it with a Reject.
    virtual void on_not_delivered(const Message& ours, bool rejected) noexcept = 0;
    // The other side reset the numbering forward: messages may be missing that nobody will send again.
    virtual void on_messages_lost() noexcept = 0;
    virtual bool authenticate(const Message& logon) noexcept { (void)logon; return true; }  // acceptor
    virtual void logon_fields(Encoder& logon) noexcept { (void)logon; }                        // acceptor: extra reply fields
};

enum class ResetPolicy : std::uint8_t {
    Never,    // refuse ResetSeqNumFlag=Y: sequence numbers continue until someone resets them on purpose
    Accept,   // follow the other side's reset
    Request   // ask for a reset at every logon
};

struct SessionConfig {
    std::string sender, target;
    bool initiator{true};
    int heartbeat_s{30};                       // initiator proposes; acceptor takes 1..max_heartbeat_s
    int max_heartbeat_s{300};
    char appl_ver{'9'};                        // DefaultApplVerID: 7 = FIX 5.0, 8 = SP1, 9 = SP2
    std::string username, password, new_password;
    ResetPolicy reset{ResetPolicy::Never};
    bool queue_offline{false};                 // acceptor: record messages while disconnected, to be fetched later
    bool test{false};                          // TestMessageIndicator: both sides must agree when both say
    std::int64_t max_clock_skew_ns{120 * kNsPerSec};
    std::int64_t logon_timeout_ns{10 * kNsPerSec};
    std::int64_t logout_timeout_ns{5 * kNsPerSec};
    std::int64_t resend_timeout_ns{10 * kNsPerSec};
    std::uint64_t max_resend{20'000};          // longest range answered; more needs a person
};

class Session {
public:
    enum class State : std::uint8_t { Disconnected, AwaitLogon, LogonSent, Active, LogoutSent };
    enum class Sent : std::uint8_t { Refused, Recorded, Ok };  // Recorded: in the store, but the connection failed

    Session(SessionConfig cfg, MessageStore& store, SessionApp& app) : cfg_(std::move(cfg)), store_(store), app_(app) {
        if (!clean(cfg_.sender) || !clean(cfg_.target) || cfg_.sender.size() > 64 || cfg_.target.size() > 64)
            throw StoreError("SenderCompID and TargetCompID must be 1-64 printable characters");
        if (cfg_.heartbeat_s < 1 || cfg_.heartbeat_s > cfg_.max_heartbeat_s) throw StoreError("heartbeat interval out of range");
        if (cfg_.appl_ver < '7' || cfg_.appl_ver > '9') throw StoreError("DefaultApplVerID must be 7, 8 or 9");
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool active() const noexcept { return state_ == State::Active; }
    [[nodiscard]] bool in_gap() const noexcept { return gap_to_ >= store_.next_in(); }
    [[nodiscard]] std::int64_t now() const noexcept { return now_; }
    [[nodiscard]] const std::string& last_reason() const noexcept { return reason_; }
    [[nodiscard]] bool password_changed() const noexcept { return password_changed_; }
    [[nodiscard]] std::uint64_t garbled() const noexcept { return garbled_; }
    [[nodiscard]] std::uint64_t resend_requests() const noexcept { return resend_requests_; }

    // ---- driven by the transport ---------------------------------------------------------------------
    void on_connect(SessionIo& io, std::int64_t now) noexcept {
        if (state_ != State::Disconnected) drop("new connection");
        io_ = &io;
        now_ = now;
        in_n_ = 0;
        malformed_ = 0;
        gap_to_ = 0; gap_tries_ = 0; same_resend_ = 0; test_sent_ = 0;
        last_in_ = last_out_ = since_ = now;
        heartbeat_ns_ = cfg_.heartbeat_s * kNsPerSec;
        we_reset_ = false;
        state_ = cfg_.initiator ? State::LogonSent : State::AwaitLogon;
        if (!cfg_.initiator) return;
        if (cfg_.reset == ResetPolicy::Request) {
            if (!store_.reset()) { drop("message store failed"); return; }
            we_reset_ = true;
        }
        send_logon(we_reset_);
    }

    void on_disconnect(std::int64_t now) noexcept {
        now_ = std::max(now_, now);
        if (state_ != State::Disconnected) drop("connection lost");
    }

    void on_bytes(const char* p, std::size_t n, std::int64_t now) noexcept {
        now_ = std::max(now_, now);
        while (n > 0 && state_ != State::Disconnected) {
            const std::size_t k = std::min(n, in_.size() - in_n_);
            std::memcpy(in_.data() + in_n_, p, k);
            in_n_ += k; p += k; n -= k;
            std::size_t at = 0;
            while (at < in_n_ && state_ != State::Disconnected) {
                const Frame f = frame(in_.data() + at, in_n_ - at);
                if (f.status == Frame::NeedMore) break;
                if (f.status == Frame::Garbled) ++garbled_;
                else if (f.status == Frame::WrongVersion) {
                    if (state_ == State::AwaitLogon) drop("not FIXT.1.1");
                    else logout_now("Incorrect BeginString");
                } else on_frame({in_.data() + at, f.bytes});
                at += f.bytes;
            }
            if (state_ == State::Disconnected) return;
            // A frame never exceeds kMaxMessage, and the buffer holds two, so there is always room for more.
            std::memmove(in_.data(), in_.data() + at, in_n_ - at);
            in_n_ -= at;
        }
    }

    void on_timer(std::int64_t now) noexcept {
        now_ = std::max(now_, now);
        switch (state_) {
            case State::Disconnected: return;
            case State::AwaitLogon:
            case State::LogonSent: if (now_ - since_ > cfg_.logon_timeout_ns) drop("no logon in time"); return;
            case State::LogoutSent: if (now_ - since_ > cfg_.logout_timeout_ns) { drop("no logout reply in time"); return; } break;
            case State::Active: break;
        }
        if (now_ - last_out_ >= heartbeat_ns_) admin("0", [](Encoder&) {});
        const std::int64_t quiet = now_ - last_in_, limit = heartbeat_ns_ + heartbeat_ns_ / 5;
        if (state_ == State::Disconnected) return;
        if (quiet > 2 * limit) { drop("the other side went silent"); return; }
        if (quiet > limit && test_sent_ == 0) {
            test_sent_ = now_;
            admin("1", [&](Encoder& e) { e.num(tag::TestReqID, static_cast<std::uint64_t>(now_ / kNsPerMs)); });
        }
        if (state_ == State::Active && in_gap() && now_ - gap_asked_ > cfg_.resend_timeout_ns) {
            if (++gap_tries_ > 3) { logout_now("missing messages were not resent"); return; }
            ask_resend();
        }
    }

    // ---- driven by the application --------------------------------------------------------------------
    [[nodiscard]] Encoder& start(std::string_view msg_type, std::int64_t now) noexcept {
        now_ = std::max(now_, now);
        header(out_, msg_type, store_.next_out(), false, 0);
        return out_;
    }
    // Records and sends what start() began.
    Sent commit() noexcept {
        const bool offline = state_ != State::Active;
        if (offline && !cfg_.queue_offline) return Sent::Refused;
        const std::string_view m = out_.finish();
        if (m.empty()) return Sent::Refused;
        if (!store_.out(true, m)) { drop("message store failed"); return Sent::Refused; }
        return !offline && put(m) ? Sent::Ok : Sent::Recorded;
    }

    void logout(std::string_view text, std::int64_t now) noexcept {
        now_ = std::max(now_, now);
        if (state_ != State::Active) { if (state_ != State::Disconnected) drop("closed"); return; }
        send_logout(text);
        if (state_ == State::Active) { state_ = State::LogoutSent; since_ = now_; }
    }

    // BusinessMessageReject for a message we cannot process.
    void business_reject(const Message& m, unsigned reason, std::string_view text) noexcept {
        Encoder& e = start("j", now_);
        if (const auto s = parse_uint(m.get(tag::MsgSeqNum))) e.num(tag::RefSeqNum, *s);
        if (clean(m.type())) e.str(tag::RefMsgType, m.type());
        if (const auto id = m.get(tag::ClOrdID); clean(id) && id.size() <= 64) e.str(tag::BusinessRejectRefID, id);
        e.num(tag::BusinessRejectReason, reason);
        e.str(tag::Text, text);
        (void)commit();
    }

private:
    void header(Encoder& e, std::string_view type, std::uint64_t seq, bool dup, std::int64_t orig_ns) noexcept {
        e.begin(type);
        e.str(tag::SenderCompID, cfg_.sender);
        e.str(tag::TargetCompID, cfg_.target);
        e.num(tag::MsgSeqNum, seq);
        if (dup) e.ch(tag::PossDupFlag, 'Y');
        e.time(tag::SendingTime, now_);
        if (dup && orig_ns != 0) e.time(tag::OrigSendingTime, orig_ns);
    }

    bool put(std::string_view m) noexcept {
        last_out_ = now_;
        if (io_ != nullptr && io_->write(m)) return true;
        drop("cannot write to the connection");
        return false;
    }

    template <class F>
    void admin(std::string_view type, F&& fields) noexcept {
        if (state_ == State::Disconnected) return;
        header(adm_, type, store_.next_out(), false, 0);
        fields(adm_);
        const std::string_view m = adm_.finish();
        if (m.empty()) { drop("could not encode a session message"); return; }
        if (!store_.out(false, m)) { drop("message store failed"); return; }
        (void)put(m);
    }

    void send_logon(bool reset) noexcept {
        admin("A", [&](Encoder& e) {
            e.num(tag::EncryptMethod, 0);
            e.num(tag::HeartBtInt, static_cast<std::uint64_t>(heartbeat_ns_ / kNsPerSec));
            if (reset) e.ch(tag::ResetSeqNumFlag, 'Y');
            if (cfg_.test) e.ch(tag::TestMessageIndicator, 'Y');
            if (cfg_.initiator) {
                if (!cfg_.username.empty()) e.str(tag::Username, cfg_.username);
                if (!cfg_.password.empty()) e.str(tag::Password, cfg_.password);
                if (!cfg_.new_password.empty()) e.str(tag::NewPassword, cfg_.new_password);
            }
            e.ch(tag::DefaultApplVerID, cfg_.appl_ver);
            if (!cfg_.initiator) app_.logon_fields(e);
        });
    }
    void send_logout(std::string_view text) noexcept {
        admin("5", [&](Encoder& e) { if (clean(text)) e.str(tag::Text, text.substr(0, 200)); });
    }
    void logout_now(std::string_view text) noexcept {
        send_logout(text);
        if (state_ != State::Disconnected) drop(text);
    }
    void drop(std::string_view why) noexcept {
        if (state_ == State::Disconnected) return;
        state_ = State::Disconnected;
        try { reason_.assign(printable(why.substr(0, 300))); } catch (...) { reason_.clear(); }
        SessionIo* io = io_;
        io_ = nullptr;
        if (io != nullptr) io->close();
        app_.on_logout(reason_);
    }
    void reject(std::uint64_t seq, std::string_view type, int why, std::uint32_t ref_tag, std::string_view text) noexcept {
        if (type == "3") return;  // never answer a reject with a reject
        admin("3", [&](Encoder& e) {
            e.num(tag::RefSeqNum, seq);
            if (ref_tag != 0) e.num(tag::RefTagID, ref_tag);
            if (clean(type) && type.size() <= 8) e.str(tag::RefMsgType, type);
            e.num(tag::SessionRejectReason, static_cast<std::uint64_t>(why));
            e.str(tag::Text, text);
        });
    }
    void ask_resend() noexcept {
        gap_asked_ = now_;
        ++resend_requests_;
        admin("2", [&](Encoder& e) { e.num(tag::BeginSeqNo, store_.next_in()); e.num(tag::EndSeqNo, 0); });
    }
    // False when the session ended because the record could not be made.
    bool consume(bool app, std::string_view raw) noexcept {
        if (store_.in(app, raw)) { gap_asked_ = now_; return true; }
        drop("message store failed");
        return false;
    }

    // ---- one intact message -----------------------------------------------------------------------------
    void on_frame(std::string_view raw) noexcept {
        const ParseResult ok = parse(raw.data(), raw.size(), msg_);
        const Message& m = msg_;
        const std::string_view type = m.type();
        const bool logging_on = state_ == State::AwaitLogon || state_ == State::LogonSent;
        if (logging_on && type != "A") { on_instead_of_logon(raw, m); return; }

        const auto seq = parse_uint(m.get(tag::MsgSeqNum), 1ULL << 53);
        if (!header_acceptable(m, seq)) return;
        last_in_ = now_;
        test_sent_ = 0;
        if (type == "A") { on_logon(raw, m, ok, *seq); return; }
        const bool hard_reset = type == "4" && !m.yes(tag::GapFillFlag);
        if (hard_reset && ok) { on_reset(m, *seq); return; }  // MsgSeqNum does not count here

        const std::uint64_t want = store_.next_in();
        if (*seq < want) {
            if (!m.yes(tag::PossDupFlag)) on_sequence_too_low(want, *seq);  // a marked duplicate is already processed
        } else if (*seq > want) {
            on_sequence_too_high(m, static_cast<bool>(ok), *seq);
        } else if (content_acceptable(raw, m, ok, *seq)) {
            deliver(raw, m, *seq);
        }
    }

    // The counterparty answered our logon, or opened the connection, with something else.
    void on_instead_of_logon(std::string_view raw, const Message& m) noexcept {
        const std::string_view type = m.type();
        if (state_ == State::LogonSent && (type == "5" || type == "3")) {
            char why[160] = "logon refused: ";
            const auto t = m.get(tag::Text).substr(0, 120);
            t.copy(why + 15, t.size());
            // Their logout used up a number too; keep in step when it is the one we expect.
            if (const auto s = parse_uint(m.get(tag::MsgSeqNum)); s && *s == store_.next_in() && !consume(false, raw)) return;
            drop({why, 15 + t.size()});
        } else drop("first message was not a logon");
    }

    // Who sent it, when, and its number. Anything wrong here ends the session.
    bool header_acceptable(const Message& m, const std::optional<std::uint64_t>& seq) noexcept {
        const bool stranger = state_ == State::AwaitLogon;  // tell a stranger nothing
        if (!seq || *seq == 0) {
            if (stranger) drop("logon without a sequence number");
            else logout_now("MsgSeqNum missing or invalid");
            return false;
        }
        if (m.get(tag::SenderCompID) != cfg_.target || m.get(tag::TargetCompID) != cfg_.sender) {
            if (stranger) { drop("unknown CompID"); return false; }
            reject(*seq, m.type(), kCompIdProblem, m.get(tag::SenderCompID) != cfg_.target ? 49 : 56, "CompID problem");
            logout_now("CompID problem");
            return false;
        }
        const auto sent = parse_time(m.get(tag::SendingTime));
        if (!sent || std::abs(now_ - *sent) > cfg_.max_clock_skew_ns) {
            if (stranger) { drop("SendingTime accuracy problem"); return false; }
            reject(*seq, m.type(), sent ? kSendingTimeAccuracy : m.has(tag::SendingTime) ? kBadFormat : kRequiredTagMissing, tag::SendingTime,
                   "SendingTime accuracy problem");
            logout_now("SendingTime accuracy problem");
            return false;
        }
        return true;
    }

    void on_sequence_too_low(std::uint64_t want, std::uint64_t seq) noexcept {
        char t[80];
        const int n = std::snprintf(t, sizeof t, "MsgSeqNum too low, expecting %llu but received %llu",
                                    static_cast<unsigned long long>(want), static_cast<unsigned long long>(seq));
        logout_now({t, static_cast<std::size_t>(n)});
    }

    // Messages are missing: ask for them. What we were just sent comes again in the resend.
    void on_sequence_too_high(const Message& m, bool intact, std::uint64_t seq) noexcept {
        const std::string_view type = m.type();
        const bool asked = in_gap();
        gap_to_ = std::max(gap_to_, seq);
        // These must be answered at once, or both sides could wait for each other.
        if (intact && type == "2") on_resend_request(m, seq);
        else if (intact && type == "1" && clean(m.get(tag::TestReqID)))
            admin("0", [&](Encoder& e) { e.str(tag::TestReqID, m.get(tag::TestReqID).substr(0, 100)); });
        else if (type == "5") { logout_reply(); return; }
        if (!asked && state_ == State::Active) { gap_tries_ = 0; ask_resend(); }
    }

    // In sequence: is the message itself usable? Records and rejects it when not.
    bool content_acceptable(std::string_view raw, const Message& m, const ParseResult& ok, std::uint64_t seq) noexcept {
        const std::string_view type = m.type();
        if (m.yes(tag::PossDupFlag)) {
            const auto orig = parse_time(m.get(tag::OrigSendingTime)), sent = parse_time(m.get(tag::SendingTime));
            if (!orig && type != "4") {
                if (consume(false, raw)) reject(seq, type, kRequiredTagMissing, tag::OrigSendingTime, "OrigSendingTime missing");
                return false;
            }
            if (orig && *orig > *sent) {
                if (!consume(false, raw)) return false;
                reject(seq, type, kSendingTimeAccuracy, tag::OrigSendingTime, "OrigSendingTime is after SendingTime");
                logout_now("SendingTime accuracy problem");
                return false;
            }
        }
        if (!ok) {
            if (!consume(false, raw)) return false;
            reject(seq, type, ok.reason, ok.ref_tag, "malformed message");
            if (++malformed_ > 20) { logout_now("too many malformed messages"); return false; }
            if (type.size() != 1 || type[0] < '0' || type[0] > '5') app_.on_messages_lost();  // it may have been a fill
            return false;
        }
        if (const auto v = m.get(tag::ApplVerID); v.data() != nullptr && (v.size() != 1 || v[0] < '7' || v[0] > '9')) {
            if (consume(false, raw)) reject(seq, type, kValueIncorrect, tag::ApplVerID, "unsupported ApplVerID");
            return false;
        }
        return true;
    }

    // An intact message in sequence.
    void deliver(std::string_view raw, const Message& m, std::uint64_t seq) noexcept {
        const std::string_view type = m.type();
        const char c = type.size() == 1 ? type[0] : '\0';
        switch (c) {
            case '0': (void)consume(false, raw); return;
            case '1':
                if (!consume(false, raw)) return;
                if (const auto id = m.get(tag::TestReqID); clean(id)) admin("0", [&](Encoder& e) { e.str(tag::TestReqID, id.substr(0, 100)); });
                else reject(seq, type, kRequiredTagMissing, tag::TestReqID, "TestReqID missing or invalid");
                return;
            case '2': if (consume(false, raw)) on_resend_request(m, seq); return;
            case '3':
                if (!consume(false, raw)) return;
                if (const auto ref = parse_uint(m.get(tag::RefSeqNum))) not_delivered(*ref, true);
                return;
            case '4': on_gap_fill(raw, m, seq); return;
            case '5': if (consume(false, raw)) logout_reply(); return;
            default: break;
        }
        // Application message: recorded first, then acted on.
        if (!consume(true, raw)) return;
        if (!app_.on_message(m)) business_reject(m, 3, "unsupported message type");
    }

    void on_logon(std::string_view raw, const Message& m, const ParseResult& ok, std::uint64_t seq) noexcept {
        if (state_ != State::AwaitLogon && state_ != State::LogonSent) { logout_now("unexpected logon"); return; }
        const auto refuse = [&](std::string_view why) { logout_now(why); };
        if (!ok) { if (cfg_.initiator) refuse("malformed logon"); else drop("malformed logon"); return; }
        const auto hb = parse_uint(m.get(tag::HeartBtInt), static_cast<std::uint64_t>(cfg_.max_heartbeat_s));
        if (cfg_.initiator == false && !app_.authenticate(m)) { drop("authentication failed"); return; }  // no hint to the caller
        if (m.get(tag::EncryptMethod) != "0") { refuse("EncryptMethod must be 0"); return; }
        if (!hb || *hb == 0) { refuse("HeartBtInt out of range"); return; }
        if (cfg_.initiator && static_cast<int>(*hb) != cfg_.heartbeat_s) { refuse("HeartBtInt differs from ours"); return; }
        const auto ver = m.get(tag::DefaultApplVerID);
        if (ver.size() != 1 || ver[0] != cfg_.appl_ver) { refuse("DefaultApplVerID not supported here"); return; }
        if (m.has(tag::TestMessageIndicator) && m.yes(tag::TestMessageIndicator) != cfg_.test) { refuse("test and production sessions do not mix"); return; }
        if (m.yes(tag::ResetSeqNumFlag)) {
            if (cfg_.initiator ? !we_reset_ : cfg_.reset == ResetPolicy::Never) { refuse("sequence reset not allowed on this session"); return; }
            if (seq != 1) { refuse("ResetSeqNumFlag needs MsgSeqNum 1"); return; }
            if (!cfg_.initiator) {
                if (!store_.reset()) { drop("message store failed"); return; }
                we_reset_ = true;
            }
        } else if (we_reset_) { refuse("sequence reset was not confirmed"); return; }
        if (cfg_.initiator && !cfg_.new_password.empty()) {  // SessionStatus 1: password changed
            password_changed_ = m.get(tag::SessionStatus) == "1";
            if (password_changed_) cfg_.password = cfg_.new_password;
            cfg_.new_password.clear();  // one attempt; the operator decides about another
        }
        const std::uint64_t want = store_.next_in();
        if (seq < want) {
            char t[80];
            const int n = std::snprintf(t, sizeof t, "MsgSeqNum too low, expecting %llu but received %llu",
                                        static_cast<unsigned long long>(want), static_cast<unsigned long long>(seq));
            refuse({t, static_cast<std::size_t>(n)});
            return;
        }
        if (seq == want && !consume(false, raw)) return;
        if (!cfg_.initiator) {
            heartbeat_ns_ = static_cast<std::int64_t>(*hb) * kNsPerSec;
            send_logon(we_reset_);
            if (state_ == State::Disconnected) return;
        }
        state_ = State::Active;
        if (seq > want) { gap_to_ = seq; ask_resend(); }
        if (state_ == State::Active) app_.on_logon();
    }

    void logout_reply() noexcept {
        if (state_ == State::LogoutSent) { drop("logged out"); return; }
        char why[160] = "logged out by the other side: ";
        const auto t = msg_.get(tag::Text).substr(0, 120);
        t.copy(why + 30, t.size());
        const std::size_t n = 30 + t.size();
        send_logout("");
        if (state_ != State::Disconnected) drop({why, n});
    }

    void on_reset(const Message& m, std::uint64_t seq) noexcept {
        const auto next = parse_uint(m.get(tag::NewSeqNo), 1ULL << 53);
        const std::uint64_t want = store_.next_in();
        if (!next || *next == 0) { reject(seq, "4", next ? kValueIncorrect : kRequiredTagMissing, tag::NewSeqNo, "NewSeqNo missing or invalid"); return; }
        if (*next < want) { reject(seq, "4", kValueIncorrect, tag::NewSeqNo, "NewSeqNo would lower the sequence number"); return; }
        if (*next == want) return;
        if (!store_.set_next_in(*next)) { drop("message store failed"); return; }
        app_.on_messages_lost();
    }
    void on_gap_fill(std::string_view raw, const Message& m, std::uint64_t seq) noexcept {
        const auto next = parse_uint(m.get(tag::NewSeqNo), 1ULL << 53);
        if (!next || *next <= seq) {
            if (consume(false, raw)) reject(seq, "4", next ? kValueIncorrect : kRequiredTagMissing, tag::NewSeqNo, "NewSeqNo must be above MsgSeqNum");
            return;
        }
        if (!store_.set_next_in(*next)) { drop("message store failed"); return; }
        gap_asked_ = now_;
    }

    void not_delivered(std::uint64_t seq, bool rejected) noexcept {
        const std::string_view ours = store_.sent(seq, old_);
        if (!ours.empty() && parse(ours.data(), ours.size(), old_msg_)) app_.on_not_delivered(old_msg_, rejected);
    }

    void on_resend_request(const Message& m, std::uint64_t seq) noexcept {
        const auto b = parse_uint(m.get(tag::BeginSeqNo)), e = parse_uint(m.get(tag::EndSeqNo));
        const std::uint64_t last = store_.next_out() - 1;
        if (!b || !e || *b == 0 || *b > last || (*e != 0 && *e < *b)) {
            reject(seq, "2", kValueIncorrect, b && *b != 0 && *b <= last ? tag::EndSeqNo : tag::BeginSeqNo, "resend range is not valid");
            return;
        }
        same_resend_ = *b == last_resend_ ? same_resend_ + 1 : 0;
        last_resend_ = *b;
        if (same_resend_ > 10) { logout_now("the same messages were requested too often"); return; }
        const std::uint64_t end = *e == 0 || *e > last ? last : *e;
        if (end - *b >= cfg_.max_resend) { logout_now("resend range too large, reset the session by hand"); return; }
        std::uint64_t hole = 0;  // first number of a run that is not sent again
        for (std::uint64_t s = *b; s <= end && state_ != State::Disconnected; ++s) {
            const std::string_view ours = store_.sent(s, old_);
            const bool app = !ours.empty() && parse(ours.data(), ours.size(), old_msg_);
            if (app && app_.may_resend(old_msg_.type())) {
                if (hole != 0) { gap_fill(hole, s); hole = 0; }
                if (state_ == State::Disconnected) return;
                header(adm_, old_msg_.type(), s, true, parse_time(old_msg_.get(tag::SendingTime)).value_or(now_));
                const Field& from = old_msg_.field[old_msg_.body];
                const Field& cs = old_msg_.field[old_msg_.count - 1];
                std::size_t start = from.off;  // back to the start of its tag
                while (start > 0 && ours[start - 1] != kSoh) --start;
                adm_.copy(ours.substr(start, static_cast<std::size_t>(cs.off) - 3 - start));
                const std::string_view again = adm_.finish();
                if (again.empty()) { drop("could not encode a resend"); return; }
                (void)put(again);
            } else {
                if (hole == 0) hole = s;
                if (app) app_.on_not_delivered(old_msg_, false);
            }
        }
        if (hole != 0 && state_ != State::Disconnected) gap_fill(hole, end + 1);
    }
    void gap_fill(std::uint64_t from, std::uint64_t next) noexcept {  // takes the number of the first message it replaces
        header(adm_, "4", from, true, now_);
        adm_.ch(tag::GapFillFlag, 'Y');
        adm_.num(tag::NewSeqNo, next);
        if (const auto g = adm_.finish(); !g.empty()) (void)put(g);
        else drop("could not encode a gap fill");
    }

    SessionConfig cfg_;
    MessageStore& store_;
    SessionApp& app_;
    SessionIo* io_{nullptr};
    State state_{State::Disconnected};
    std::int64_t now_{0}, last_in_{0}, last_out_{0}, since_{0}, heartbeat_ns_{0}, test_sent_{0}, gap_asked_{0};
    std::uint64_t gap_to_{0}, last_resend_{0}, garbled_{0}, resend_requests_{0};
    int gap_tries_{0}, same_resend_{0}, malformed_{0};
    bool we_reset_{false}, password_changed_{false};
    std::string reason_;
    std::array<char, 2 * kMaxMessage> in_{};
    std::size_t in_n_{0};
    Message msg_, old_msg_;
    std::array<char, kMaxMessage> old_{};
    Encoder out_, adm_;
};

}  // namespace qa::fix
