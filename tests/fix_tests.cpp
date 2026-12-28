// FIX 5.0 SP2 order entry: codec, session scenarios, message store, order gateway and security rules.
#include <gtest/gtest.h>

#include <filesystem>
#include <functional>
#include <map>
#include <sys/stat.h>

#include "adapters/fix/tcp.hpp"
#include "tests/fix_harness.hpp"

using namespace qa;
using namespace qa::fix;

namespace {

std::string soh(std::string s) { std::replace(s.begin(), s.end(), '|', kSoh); return s; }
std::string bar(std::string s) { std::replace(s.begin(), s.end(), kSoh, '|'); return s; }

// Framing written again here, so a mistake in the encoder cannot hide in the tests.
std::string framed(const std::string& body, const std::string& begin = "FIXT.1.1") {
    std::string m = "8=" + begin + "|9=" + std::to_string(body.size()) + "|" + body;
    m = soh(m);
    unsigned sum = 0;
    for (char c : m) sum += static_cast<unsigned char>(c);
    char t[16];
    std::snprintf(t, sizeof t, "10=%03u", sum % 256);
    return m + t + kSoh;
}
const std::string kNow = "20260101-00:00:00.000";

struct Recorder final : SessionApp {
    std::vector<std::string> events;
    void on_logon() noexcept override { events.push_back("logon"); }
    void on_logout(std::string_view w) noexcept override { events.push_back("logout: " + std::string(w)); }
    bool on_message(const Message& m) noexcept override { events.push_back("app " + std::string(m.type())); return m.type() != "ZZ"; }
    bool may_resend(std::string_view t) noexcept override { return t == "H"; }
    void on_not_delivered(const Message& m, bool rejected) noexcept override { events.push_back((rejected ? "rejected " : "skipped ") + std::string(m.get(tag::ClOrdID))); }
    void on_messages_lost() noexcept override { events.push_back("lost"); }
};

struct Peer {  // the test plays the other side
    explicit Peer(SessionConfig c = client()) : session(c, store, app) { session.on_connect(pipe, kT0); }
    static SessionConfig client() { SessionConfig c; c.sender = "CLIENT"; c.target = "VENUE"; c.username = "user"; c.password = "pw"; return c; }
    static SessionConfig venue() { SessionConfig c = client(); c.initiator = false; return c; }
    void raw(const std::string& bytes, std::int64_t at = kT0) { session.on_bytes(bytes.data(), bytes.size(), at); }
    void say(const std::string& type, std::uint64_t seq, const std::string& rest = "", const std::string& mid = "") {
        raw(framed("35=" + type + "|49=VENUE|56=CLIENT|34=" + std::to_string(seq) + "|" + mid + "52=" + kNow + "|" + rest));
    }
    void logon(std::uint64_t seq = 1) { say("A", seq, "98=0|108=30|1137=9|"); }
    // What was sent since the last call, as "type(tags of interest)".
    std::string sent() {
        std::string out;
        for (std::size_t at = 0; at < pipe.bytes.size();) {
            const Frame f = frame(pipe.bytes.data() + at, pipe.bytes.size() - at);
            EXPECT_EQ(f.status, Frame::Ready);
            if (f.status != Frame::Ready) break;
            Message m;
            EXPECT_TRUE(parse(pipe.bytes.data() + at, f.bytes, m));
            out += (out.empty() ? "" : " ") + std::string(m.type()) + "#" + std::string(m.get(34));
            for (std::uint32_t t : {7U, 16U, 36U, 43U, 45U, 112U, 123U, 371U, 373U, 380U}) if (m.has(t)) out += "," + std::to_string(t) + "=" + std::string(m.get(t));
            at += f.bytes;
        }
        pipe.bytes.clear();
        return out;
    }
    MessageStore store;
    Recorder app;
    Pipe pipe;
    Session session;
};

ParseResult parse_body(const std::string& body, Message& m, std::string& keep) { keep = framed(body); return parse(keep.data(), keep.size(), m); }
const std::string kHead = "35=8|49=VENUE|56=CLIENT|34=2|52=" + kNow + "|";

std::string scratch(const std::string& name) {
    const auto p = std::filesystem::path(::testing::TempDir()) / ("qa_fix_" + std::to_string(::getpid()) + "_" + name);
    std::filesystem::remove(p);
    return p.string();
}

}  // namespace

// ---------------------------------------------------------------- codec
TEST(FixCodec, NumbersAreStrictAndCannotOverflow) {
    EXPECT_EQ(parse_uint("0012"), 12U);
    for (const char* s : {"", "-1", "+1", " 1", "1 ", "1.0", "99999999999999999999", "18446744073709551616"}) EXPECT_FALSE(parse_uint(s)) << s;
    bool exact = false;
    EXPECT_EQ(parse_e4("100.01", &exact), 1'000'100); EXPECT_TRUE(exact);
    EXPECT_EQ(parse_e4("-0.5"), -5'000);
    EXPECT_EQ(parse_e4("23."), 230'000);
    EXPECT_EQ(parse_e4("1.00005", &exact), 10'000); EXPECT_FALSE(exact);
    EXPECT_EQ(parse_fixed<8>("999999999.99999999"), 99'999'999'999'999'999LL);
    for (const char* s : {"", ".", "-", "1e5", "0x10", "nan", "1.2.3", "1,5", "--1", "99999999999999"}) EXPECT_FALSE(parse_e4(s)) << s;
    EXPECT_EQ(parse_qty("100.00"), 100);
    EXPECT_FALSE(parse_qty("100.5"));
    EXPECT_FALSE(parse_qty("-100"));
}

TEST(FixCodec, TimesRoundTripAndRejectNonsense) {
    EXPECT_EQ(parse_time("20260101-00:00:00"), kT0);
    EXPECT_EQ(parse_time("20260101-00:00:00.123456789"), kT0 + 123'456'789);
    EXPECT_EQ(parse_time("20240229-23:59:59.5"), 1'709'251'199LL * kNsPerSec + 500'000'000);  // `date -u -d` gives the same second
    for (const char* s : {"20250229-00:00:00", "20261301-00:00:00", "20260101 00:00:00", "20260101-24:00:00", "20260101-00:00:00.", "20260101-00:00:0x", "", "20260101-00:00:00Z"})
        EXPECT_FALSE(parse_time(s)) << s;
    std::mt19937_64 r(1);
    for (int i = 0; i < 20'000; ++i) {
        const std::int64_t ms = static_cast<std::int64_t>(r() % 7'258'118'400'000ULL);
        Encoder e;
        e.begin("0"); e.time(tag::SendingTime, ms * kNsPerMs);
        const std::string m(e.finish());
        ASSERT_EQ(parse_time(m.substr(m.find("52=") + 3, 21)), ms * kNsPerMs) << bar(m);
    }
}

TEST(FixCodec, FramesOnlyIntactMessages) {
    const std::string good = framed("35=0|49=A|56=B|34=1|52=" + kNow + "|");
    for (std::size_t n = 1; n < good.size(); ++n) EXPECT_EQ(frame(good.data(), n).status, Frame::NeedMore) << n;
    EXPECT_EQ(frame(good.data(), good.size()).status, Frame::Ready);
    for (std::size_t i = 0; i < good.size(); ++i) {  // any changed byte is noticed
        std::string bad = good;
        bad[i] ^= 1;
        EXPECT_NE(frame(bad.data(), bad.size()).status, Frame::Ready) << i;
    }
    const std::string old = framed("35=0|34=1|", "FIX.4.4");
    EXPECT_EQ(frame(old.data(), old.size()).status, Frame::WrongVersion);
    const std::string huge = soh("8=FIXT.1.1|9=999999|");
    EXPECT_EQ(frame(huge.data(), huge.size()).status, Frame::Garbled);
    const std::string junk = "xx8=" + good;  // junk in front costs only the junk
    const Frame f = frame(junk.data(), junk.size());
    EXPECT_EQ(f.status, Frame::Garbled);
    EXPECT_EQ(f.bytes, 4U);
}

TEST(FixCodec, StructureErrorsAreNamed) {
    struct Case { const char* body; int reason; std::uint32_t tag; };
    const Case cases[] = {
        {"58=ok|", kOk, 0},
        {"58=|", kTagWithoutValue, 58},
        {"58=a|58=b|", kTagRepeated, 58},
        {"58=a|43=Y|", kTagOutOfOrder, 43},                                  // header field in the body
        {"95=3|96=a|b|", kOk, 0},                                           // SOH inside a data field
        {"95=8|96=ab|", kValueIncorrect, 96},
        {"95=2|58=ab|", kValueIncorrect, 96},                               // data field must follow its length
        {"95=99999999|96=ab|", kBadFormat, 95},
        {"453=2|448=a|447=D|452=1|448=b|447=D|452=2|", kOk, 0},
        {"453=2|448=a|447=D|452=1|", kGroupCount, 453},
        {"453=1|448=a|448=b|", kGroupCount, 453},
        {"453=1|447=D|448=a|", kGroupOutOfOrder, 447},
        {"453=1|448=a|447=D|447=E|", kTagRepeated, 447},
        {"453=9999999|448=a|", kBadFormat, 453},
        {"0=x|", kInvalidTag, 0},
        {"70000=x|", kInvalidTag, 0},
        {"-5=x|", kInvalidTag, 0},
        {"058=x|", kInvalidTag, 58},
        {"58x=1|", kInvalidTag, 58},
    };
    for (const Case& c : cases) {
        Message m;
        std::string keep;
        const ParseResult r = parse_body(kHead + c.body, m, keep);
        EXPECT_EQ(r.reason, c.reason) << c.body;
        if (c.reason != kOk) { EXPECT_EQ(r.ref_tag, c.tag) << c.body; }
        EXPECT_EQ(m.get(tag::MsgSeqNum), "2") << c.body;  // still known, so it can be rejected by number
    }
    Message m;
    std::string keep, many = kHead;
    for (int i = 0; i < 300; ++i) many += std::to_string(5000 + i) + "=x|";
    EXPECT_EQ(parse_body(many, m, keep).reason, kFieldTooLarge);
    EXPECT_FALSE(parse_body("49=VENUE|35=8|56=CLIENT|34=2|", m, keep));  // MsgType must be third
}

TEST(FixCodec, NothingACallerPassesCanStartAField) {
    Encoder e;
    for (const std::string& v : {std::string("A\x01") + "38=999999", std::string("A\n"), std::string("A\0B", 3), std::string("\xC3\xA9"), std::string()}) {
        e.begin("D");
        e.str(tag::Symbol, v);
        EXPECT_FALSE(e.ok());
        EXPECT_TRUE(e.finish().empty());
    }
    e.begin("D");
    for (int i = 0; i < 100; ++i) e.str(tag::Text, std::string(100, 'x'));
    EXPECT_TRUE(e.finish().empty());  // too long: refused, not cut
}

TEST(FixCodec, SecretsNeverReachALogLine) {
    const std::string line = printable(framed("35=A|49=A|56=B|34=1|52=" + kNow + "|98=0|108=30|553=user|554=hunter2|925=hunter3|1137=9|"));
    EXPECT_EQ(line.find("hunter"), std::string::npos) << line;
    EXPECT_NE(line.find("553=user"), std::string::npos);
    EXPECT_NE(line.find("1137=9"), std::string::npos);
    EXPECT_EQ(printable(framed("35=A|34=1|95=9|96=hun|ter22|58=x|")).find("ter22"), std::string::npos);  // SOH inside the secret
    EXPECT_EQ(printable("55x4=1\x01zz554=hunter2\x01").find("hunter"), std::string::npos);               // damaged tag
    EXPECT_EQ(printable("554=hunter2").find("hunter"), std::string::npos);                               // cut off
    EXPECT_EQ(printable("58=\x1b[2J\x01"), "58=?[2J|");
}

// ---------------------------------------------------------------- golden messages (tests/golden/fix_golden.py)
TEST(FixGolden, ClientMessagesMatchThePythonFraming) {
    std::map<std::string, std::string> want;
    std::ifstream f(QA_GOLDEN_DIR "/fix_messages.txt");
    for (std::string k, v; f >> k >> v;) want[k] = v;
    ASSERT_EQ(want.size(), 8U);
    MessageStore store;
    FixOrderGateway gw({.prefix = "QA", .symbol = "TEST", .account = {}, .fees = {}}, store);
    SessionConfig c = Peer::client();
    Session s(c, store, gw);
    gw.attach(s);
    Pipe pipe;
    auto took = [&] { std::string x = bar(pipe.bytes); pipe.bytes.clear(); return x; };
    std::uint64_t seq = 0;
    auto venue = [&](const std::string& type, const std::string& rest) {
        const std::string m = framed("35=" + type + "|49=VENUE|56=CLIENT|34=" + std::to_string(++seq) + "|52=" + kNow + "|" + rest);
        s.on_bytes(m.data(), m.size(), kT0);
    };
    const std::string er = "37=V1|17=1|55=TEST|54=1|";
    s.on_connect(pipe, kT0);
    EXPECT_EQ(took(), want["logon"]);
    venue("A", "98=0|108=30|1137=9|");
    gw.poll(kT0);
    EXPECT_EQ(took(), want["mass"]);
    venue("8", "37=NONE|11=NONE|17=1|150=I|39=8|54=1|151=0|14=0|6=0|584=1|911=0|912=Y|");
    gw.poll(kT0);
    ASSERT_TRUE(gw.ready());
    EXPECT_TRUE(gw.send({OrderId{1}, {}, Side::Buy, Price{1'000'100}, Qty{200}, false}, Timestamp{kT0}));
    EXPECT_EQ(took(), want["order"]);
    EXPECT_TRUE(gw.send({OrderId{2}, {}, Side::Sell, Price{9'900}, Qty{100}, true}, Timestamp{kT0}));
    EXPECT_EQ(took(), want["ioc"]);
    venue("8", er + "11=QA0000001-1|150=0|39=0|151=200|14=0|6=0|");
    venue("8", er + "11=QA0000001-1|150=F|39=1|151=150|14=50|32=50|31=100.01|6=100.01|");
    EXPECT_TRUE(gw.replace(OrderId{1}, Price{1'000'200}, Qty{200}, Timestamp{kT0}));  // 200 open on top of 50 traded
    EXPECT_EQ(took(), want["replace"]);
    venue("8", er + "11=QA0000001-2|41=QA0000001-1|150=5|39=1|38=250|44=100.02|151=200|14=50|6=100.01|");
    EXPECT_TRUE(gw.cancel(OrderId{1}, Timestamp{kT0}));
    EXPECT_EQ(took(), want["cancel"]);
    venue("1", "112=ping|");
    EXPECT_EQ(took(), want["heartbeat"]);
    ASSERT_EQ(seq, 6U);
    seq = 9;
    venue("0", "");  // number 10 while 7 is expected
    EXPECT_EQ(took(), want["resend"]);
}

// ---------------------------------------------------------------- session scenarios
TEST(FixSession, Scenarios) {
    using S = Session::State;
    struct Case { const char* name; std::function<void(Peer&)> act; const char* reply; S after; const char* last_event; };
    const Case cases[] = {
        {"heartbeat", [](Peer& p) { p.say("0", 2); }, "", S::Active, "logon"},
        {"test request is answered", [](Peer& p) { p.say("1", 2, "112=X|"); }, "0#2,112=X", S::Active, "logon"},
        {"test request without an id", [](Peer& p) { p.say("1", 2); }, "3#2,45=2,371=112,373=1", S::Active, "logon"},
        {"message ahead of a gap", [](Peer& p) { p.say("8", 5); }, "2#2,7=2,16=0", S::Active, "logon"},
        {"gap is asked for once", [](Peer& p) { p.say("8", 5); p.say("8", 6); }, "2#2,7=2,16=0", S::Active, "logon"},
        {"gap filled, then in order", [](Peer& p) { p.say("8", 4); p.say("4", 2, "123=Y|36=4|", "43=Y|"); p.say("8", 4, "", "43=Y|122=" + kNow + "|") ; }, "2#2,7=2,16=0", S::Active, "logon"},
        {"test request inside a gap is answered", [](Peer& p) { p.say("1", 5, "112=X|"); }, "0#2,112=X 2#3,7=2,16=0", S::Active, "logon"},
        {"too low", [](Peer& p) { p.say("8", 1); }, "5#2", S::Disconnected, "logout: MsgSeqNum too low, expecting 2 but received 1"},
        {"too low but a possible duplicate", [](Peer& p) { p.say("8", 1, "", "43=Y|"); }, "", S::Active, "logon"},
        {"duplicate without its original time", [](Peer& p) { p.say("8", 2, "", "43=Y|"); }, "3#2,45=2,371=122,373=1", S::Active, "logon"},
        {"original time after sending time", [](Peer& p) { p.raw(framed("35=8|49=VENUE|56=CLIENT|34=2|43=Y|52=" + kNow + "|122=20260101-00:00:01|")); }, "3#2,45=2,371=122,373=10 5#3", S::Disconnected, "logout: SendingTime accuracy problem"},
        {"clock too far off", [](Peer& p) { p.raw(framed("35=0|49=VENUE|56=CLIENT|34=2|52=20260101-00:03:00|")); }, "3#2,45=2,371=52,373=10 5#3", S::Disconnected, "logout: SendingTime accuracy problem"},
        {"no sending time", [](Peer& p) { p.raw(framed("35=0|49=VENUE|56=CLIENT|34=2|")); }, "3#2,45=2,371=52,373=1 5#3", S::Disconnected, "logout: SendingTime accuracy problem"},
        {"wrong sender", [](Peer& p) { p.raw(framed("35=0|49=OTHER|56=CLIENT|34=2|52=" + kNow + "|")); }, "3#2,45=2,371=49,373=9 5#3", S::Disconnected, "logout: CompID problem"},
        {"wrong target", [](Peer& p) { p.raw(framed("35=0|49=VENUE|56=OTHER|34=2|52=" + kNow + "|")); }, "3#2,45=2,371=56,373=9 5#3", S::Disconnected, "logout: CompID problem"},
        {"no sequence number", [](Peer& p) { p.raw(framed("35=0|49=VENUE|56=CLIENT|52=" + kNow + "|")); }, "5#2", S::Disconnected, "logout: MsgSeqNum missing or invalid"},
        {"other protocol version", [](Peer& p) { p.raw(framed("35=0|34=2|", "FIX.4.4")); }, "5#2", S::Disconnected, "logout: Incorrect BeginString"},
        {"second logon", [](Peer& p) { p.logon(2); }, "5#2", S::Disconnected, "logout: unexpected logon"},
        {"bad checksum is ignored", [](Peer& p) { std::string m = framed("35=0|49=VENUE|56=CLIENT|34=2|52=" + kNow + "|"); m[m.size() - 2] ^= 1; p.raw(m); }, "", S::Active, "logon"},
        {"repeated tag", [](Peer& p) { p.say("0", 2, "58=a|58=b|"); }, "3#2,45=2,371=58,373=13", S::Active, "logon"},
        {"malformed report asks for recovery", [](Peer& p) { p.say("8", 2, "58=|"); }, "3#2,45=2,371=58,373=4", S::Active, "lost"},
        {"a reject is never rejected", [](Peer& p) { p.say("3", 2, "58=|"); }, "", S::Active, "logon"},
        {"unsupported message type", [](Peer& p) { p.say("ZZ", 2); }, "j#2,45=2,380=3", S::Active, "app ZZ"},
        {"unsupported ApplVerID", [](Peer& p) { p.raw(framed("35=8|1128=6|49=VENUE|56=CLIENT|34=2|52=" + kNow + "|")); }, "3#2,45=2,371=1128,373=5", S::Active, "logon"},
        {"reset forward", [](Peer& p) { p.say("4", 99, "36=10|"); p.say("0", 10); }, "", S::Active, "lost"},
        {"reset backward", [](Peer& p) { p.say("4", 2, "36=1|"); }, "3#2,45=2,371=36,373=5", S::Active, "logon"},
        {"gap fill that does not advance", [](Peer& p) { p.say("4", 2, "123=Y|36=2|"); }, "3#2,45=2,371=36,373=5", S::Active, "logon"},
        {"resend of administrative messages", [](Peer& p) { p.say("2", 2, "7=1|16=0|"); }, "4#1,36=2,43=Y,123=Y", S::Active, "logon"},
        {"resend beyond the end", [](Peer& p) { p.say("2", 2, "7=7|16=0|"); }, "3#2,45=2,371=7,373=5", S::Active, "logon"},
        {"logout is confirmed", [](Peer& p) { p.say("5", 2, "58=bye|"); }, "5#2", S::Disconnected, "logout: logged out by the other side: bye"},
        {"logout ahead of a gap", [](Peer& p) { p.say("5", 9); }, "5#2", S::Disconnected, "logout: logged out by the other side: "},
        {"our logout", [](Peer& p) { p.session.logout("done", kT0); p.say("5", 2); }, "5#2", S::Disconnected, "logout: logged out"},
        {"silence", [](Peer& p) { p.session.on_timer(kT0 + 37 * kNsPerSec); }, "0#2 1#3,112=1767225637000", S::Active, "logon"},
        {"long silence", [](Peer& p) { p.session.on_timer(kT0 + 73 * kNsPerSec); }, "0#2", S::Disconnected, "logout: the other side went silent"},
        {"gap never filled", [](Peer& p) { p.say("0", 5); for (int i = 1; i <= 4; ++i) { p.session.on_timer(kT0 + 11 * i * kNsPerSec); p.raw(framed("35=0|49=VENUE|56=CLIENT|34=" + std::to_string(5 + i) + "|52=" + kNow + "|"), kT0 + 11 * i * kNsPerSec); } (void)p.sent(); }, "", S::Disconnected, "logout: missing messages were not resent"},
    };
    for (const Case& c : cases) {
        Peer p;
        p.logon();
        EXPECT_EQ(p.sent(), "A#1");
        c.act(p);
        EXPECT_EQ(p.sent(), c.reply) << c.name;
        EXPECT_EQ(p.session.state(), c.after) << c.name;
        if (std::string(c.name) != "gap filled, then in order") { EXPECT_EQ(p.app.events.back(), c.last_event) << c.name; }
        EXPECT_EQ(p.pipe.closed, c.after == S::Disconnected) << c.name;
    }
}

TEST(FixSession, OrdersAreGapFilledAndOnlyQuestionsResent) {
    Peer p;
    p.logon();
    for (const char* t : {"D", "H", "D"}) { p.session.start(t, kT0).str(tag::ClOrdID, std::string("id") + t); EXPECT_EQ(p.session.commit(), Session::Sent::Ok); }
    (void)p.sent();
    p.say("2", 2, "7=1|16=0|");
    const std::string raw = p.pipe.bytes;
    EXPECT_EQ(p.sent(), "4#1,36=3,43=Y,123=Y H#3,43=Y 4#4,36=5,43=Y,123=Y");
    EXPECT_NE(raw.find(soh("|122=" + kNow + "|")), std::string::npos);
    EXPECT_EQ(p.app.events[1], "skipped idD");
    p.say("3", 3, "45=2|373=5|");
    EXPECT_EQ(p.app.events.back(), "rejected idD");
}

TEST(FixSession, ResendRangeAndRepetitionAreBounded) {
    SessionConfig c = Peer::client();
    c.max_resend = 5;
    Peer p(c);
    p.logon();
    std::uint64_t seq = 2;
    for (int i = 0; i < 8; ++i) p.say("1", seq++, "112=x|");
    (void)p.sent();
    p.say("2", seq++, "7=1|16=3|");
    EXPECT_EQ(p.sent(), "4#1,36=4,43=Y,123=Y");
    p.say("2", seq++, "7=1|16=0|");
    EXPECT_EQ(p.session.state(), Session::State::Disconnected);
    Peer q;
    q.logon();
    for (std::uint64_t s = 2; s < 20 && q.session.active(); ++s) q.say("2", s, "7=1|16=0|");
    EXPECT_EQ(q.app.events.back(), "logout: the same messages were requested too often");
}

TEST(FixSession, InitiatorChecksTheLogonReply) {
    const std::pair<const char*, const char*> cases[] = {
        {"98=1|108=30|1137=9|", "logout: EncryptMethod must be 0"},
        {"98=0|108=60|1137=9|", "logout: HeartBtInt differs from ours"},
        {"98=0|108=0|1137=9|", "logout: HeartBtInt out of range"},
        {"98=0|108=30|1137=8|", "logout: DefaultApplVerID not supported here"},
        {"98=0|108=30|", "logout: DefaultApplVerID not supported here"},
        {"98=0|108=30|141=Y|1137=9|", "logout: sequence reset not allowed on this session"},
        {"98=0|108=30|464=Y|1137=9|", "logout: test and production sessions do not mix"},
    };
    for (const auto& [rest, why] : cases) {
        Peer p;
        p.say("A", 1, rest);
        EXPECT_EQ(p.app.events.back(), why);
        EXPECT_TRUE(p.pipe.closed);
    }
    Peer p;
    p.say("0", 1);
    EXPECT_EQ(p.app.events.back(), "logout: first message was not a logon");
    Peer q;
    q.session.on_timer(kT0 + 11 * kNsPerSec);
    EXPECT_EQ(q.app.events.back(), "logout: no logon in time");
    Peer r;
    r.say("5", 1, "58=bad password|");
    EXPECT_EQ(r.app.events.back(), "logout: logon refused: bad password");
    Peer g;
    g.logon(4);  // we missed three messages
    EXPECT_EQ(g.sent(), "A#1 2#2,7=1,16=0");
    EXPECT_TRUE(g.session.active());
}

TEST(FixSession, AcceptorTellsStrangersNothing) {
    const auto logon = [](const std::string& who, const std::string& rest) { return framed("35=A|49=" + who + "|56=VENUE|34=1|52=" + kNow + "|98=0|108=20|" + rest + "1137=9|"); };
    SessionConfig c = Peer::client();
    c.initiator = false; c.sender = "VENUE"; c.target = "CLIENT";
    for (const auto& [who, rest] : {std::pair{"NOBODY", "553=user|554=pw|"}, std::pair{"CLIENT", "553=user|554=pW|"}, std::pair{"CLIENT", ""}, std::pair{"CLIENT", "553=user|554=pw|x=|"}}) {
        MessageStore store; MockVenue v(1); Pipe pipe;
        v.rules.username = "user"; v.rules.password = "pw";
        Session s(c, store, v);
        v.attach(s);
        s.on_connect(pipe, kT0);
        const std::string m = logon(who, rest);
        s.on_bytes(m.data(), m.size(), kT0);
        EXPECT_TRUE(pipe.closed);
        EXPECT_TRUE(pipe.bytes.empty()) << bar(pipe.bytes);
        EXPECT_EQ(store.next_in(), 1U);  // and nobody can move the sequence numbers
    }
    MessageStore store; MockVenue v(1); Pipe pipe;
    v.rules.username = "user"; v.rules.password = "pw";
    Session s(c, store, v);
    v.attach(s);
    s.on_connect(pipe, kT0);
    const std::string m = logon("CLIENT", "553=user|554=pw|925=new|");
    s.on_bytes(m.data(), m.size(), kT0);
    EXPECT_TRUE(s.active());
    EXPECT_NE(pipe.bytes.find(soh("|108=20|")), std::string::npos);  // their interval
    EXPECT_NE(pipe.bytes.find(soh("|1409=1|")), std::string::npos);  // password changed
    EXPECT_EQ(v.rules.password, "new");
}

TEST(FixSession, ResetPolicies) {
    SessionConfig c = Peer::client();
    c.reset = ResetPolicy::Request;
    Peer p(c);
    EXPECT_NE(p.pipe.bytes.find(soh("|141=Y|")), std::string::npos);
    p.say("A", 1, "98=0|108=30|1137=9|");  // not confirmed
    EXPECT_EQ(p.app.events.back(), "logout: sequence reset was not confirmed");
    Peer q(c);
    q.say("A", 1, "98=0|108=30|141=Y|1137=9|");
    EXPECT_TRUE(q.session.active());
    EXPECT_EQ(q.store.next_in(), 2U);
}

TEST(FixSession, NewPasswordIsUsedOnceThenBecomesThePassword) {
    SessionConfig c = Peer::client();
    c.new_password = "better";
    Peer p(c);
    EXPECT_NE(p.pipe.bytes.find(soh("|554=pw|925=better|")), std::string::npos);
    p.say("A", 1, "98=0|108=30|1409=1|1137=9|");
    EXPECT_TRUE(p.session.password_changed());
    p.session.on_disconnect(kT0);
    p.pipe = Pipe{};
    p.session.on_connect(p.pipe, kT0);
    EXPECT_NE(p.pipe.bytes.find(soh("|554=better|")), std::string::npos);
    EXPECT_EQ(p.pipe.bytes.find(soh("|925=")), std::string::npos);
}

// ---------------------------------------------------------------- store
TEST(FixStore, ResumesAfterARestartAndHoldsNoPassword) {
    const std::string path = scratch("resume");
    ::umask(0);
    {
        MessageStore store(path, "CLIENT>VENUE");
        Recorder app; Pipe pipe;
        Session s(Peer::client(), store, app);
        s.on_connect(pipe, kT0);
        const std::string a = framed("35=A|49=VENUE|56=CLIENT|34=1|52=" + kNow + "|98=0|108=30|1137=9|");
        s.on_bytes(a.data(), a.size(), kT0);
        s.start("D", kT0).str(tag::ClOrdID, "one");
        EXPECT_EQ(s.commit(), Session::Sent::Ok);
        EXPECT_THROW(MessageStore(path, "CLIENT>VENUE"), StoreError);  // one process at a time
    }
    struct stat st {};
    ASSERT_EQ(::stat(path.c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600U);
    std::ifstream f(path, std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(f)), {});
    EXPECT_EQ(all.find("554="), std::string::npos);
    EXPECT_NE(all.find("one"), std::string::npos);
    {
        MessageStore again(path, "CLIENT>VENUE");
        EXPECT_EQ(again.next_out(), 3U);
        EXPECT_EQ(again.next_in(), 2U);
        std::array<char, kMaxMessage> b;
        EXPECT_NE(again.sent(2, b).find("11=one"), std::string_view::npos);
        EXPECT_TRUE(again.sent(1, b).empty());
    }
    EXPECT_THROW(MessageStore(path, "OTHER>VENUE"), StoreError);
    std::filesystem::create_symlink(path, path + ".link");
    EXPECT_THROW(MessageStore(path + ".link", "CLIENT>VENUE"), StoreError);
    std::filesystem::remove(path + ".link");
    const auto size = std::filesystem::file_size(path);
    for (std::uintmax_t cut = 1; cut < 30; ++cut) {  // a torn last record loses only itself
        std::filesystem::copy_file(path, path + ".cut", std::filesystem::copy_options::overwrite_existing);
        std::filesystem::resize_file(path + ".cut", size - cut);
        MessageStore torn(path + ".cut", "CLIENT>VENUE");
        EXPECT_EQ(torn.next_out(), 2U);
        EXPECT_GT(torn.cut_bytes(), 0U);
    }
    std::filesystem::remove(path + ".cut");
    std::fstream d(path, std::ios::binary | std::ios::in | std::ios::out);
    d.seekp(70); d.put('\x7f'); d.close();  // damage before the end is not repaired silently
    EXPECT_THROW(MessageStore(path, "CLIENT>VENUE"), StoreError);
    std::filesystem::remove(path);
}

// ---------------------------------------------------------------- order gateway
namespace {
struct Desk {
    explicit Desk(MessageStore* shared = nullptr) : store(shared ? *shared : own), gw({.prefix = "QA", .symbol = "TEST", .account = {}, .fees = {}}, store), session(Peer::client(), store, gw) {
        gw.attach(session);
        connect();
    }
    void connect() {
        pipe = Pipe{};
        session.on_connect(pipe, now);
        venue("A", "98=0|108=30|1137=9|");
    }
    void venue(const std::string& type, const std::string& rest) {
        Encoder t; t.begin("0"); t.time(52, now);
        const std::string m(t.finish()), at = m.substr(m.find("52=") + 3, 21);
        const std::string b = framed("35=" + type + "|49=VENUE|56=CLIENT|34=" + std::to_string(store.next_in()) + "|52=" + at + "|" + rest);
        session.on_bytes(b.data(), b.size(), now);
    }
    void er(const std::string& rest) { venue("8", "37=V1|17=1|55=TEST|54=1|" + rest); }
    void no_orders() { gw.poll(now); venue("8", "37=NONE|11=NONE|17=1|150=I|39=8|54=1|151=0|14=0|6=0|584=" + std::to_string(++mass) + "|911=0|912=Y|"); gw.poll(now); }
    std::string reports() {
        std::string s;
        ExecutionReport r;
        static const char* const names[] = {"Ack", "Fill", "Replaced", "Cancelled", "Rejected"};
        while (gw.pop(r)) s += std::string(s.empty() ? "" : " ") + names[static_cast<int>(r.type)] + "(" + std::to_string(r.price.v) + "," + std::to_string(r.qty.v) + "," + std::to_string(r.leaves.v) + ")";
        return s;
    }
    std::string sent_types() {
        std::string s;
        for (std::size_t at = 0; at < pipe.bytes.size();) { const Frame f = frame(pipe.bytes.data() + at, pipe.bytes.size() - at); Message m; (void)parse(pipe.bytes.data() + at, f.bytes, m); s += m.type(); at += f.bytes; }
        pipe.bytes.clear();
        return s;
    }
    bool buy(std::uint64_t id = 1, std::int64_t q = 200) { return gw.send({OrderId{id}, {}, Side::Buy, Price{1'000'000}, Qty{q}, false}, Timestamp{now}); }
    std::int64_t now{kT0};
    std::uint64_t mass{0};
    MessageStore own;
    MessageStore& store;
    FixOrderGateway gw;
    Session session;
    Pipe pipe;
};
const std::string kAck = "11=QA0000001-1|150=0|39=0|151=200|14=0|6=0|";
}  // namespace

TEST(FixGateway, NothingIsSentBeforeTheVenueHasBeenAsked) {
    Desk d;
    EXPECT_FALSE(d.gw.ready());
    EXPECT_FALSE(d.buy());
    EXPECT_EQ(d.reports(), "Rejected(1000000,200,0)");
    d.no_orders();
    EXPECT_TRUE(d.gw.settled());
    EXPECT_FALSE(d.buy(1, 0));
    EXPECT_TRUE(d.buy(5));
    EXPECT_FALSE(d.buy(5));  // an id is never used twice
    EXPECT_FALSE(d.buy(4));
}

TEST(FixGateway, LifeOfAnOrder) {
    Desk d;
    d.no_orders();
    ASSERT_TRUE(d.buy());
    d.er(kAck);
    EXPECT_EQ(d.reports(), "Ack(1000000,200,200)");
    const std::string fill = "11=QA0000001-1|150=F|39=1|151=120|14=80|32=80|31=99.99|6=99.99|851=1|";
    d.er(fill);
    d.er(fill);  // said twice, booked once
    EXPECT_EQ(d.reports(), "Fill(999900,80,120)");
    EXPECT_EQ(d.gw.repeated_reports(), 1U);
    ASSERT_TRUE(d.gw.replace(OrderId{1}, Price{1'000'100}, Qty{200}, Timestamp{d.now}));
    d.er("11=QA0000001-1|150=F|39=1|151=100|14=100|32=20|31=100|6=99.992|");       // races with the replace
    d.er("11=QA0000001-2|41=QA0000001-1|150=5|39=1|38=280|44=100.01|151=180|14=100|6=99.992|");
    EXPECT_EQ(d.reports(), "Fill(1000000,20,100) Replaced(1000100,180,180)");
    ASSERT_TRUE(d.gw.cancel(OrderId{1}, Timestamp{d.now}));
    d.er("11=QA0000001-3|41=QA0000001-2|150=4|39=4|151=0|14=100|6=99.992|");
    EXPECT_EQ(d.reports(), "Cancelled(1000100,0,0)");
    EXPECT_EQ(d.gw.open_orders(), 0U);
    EXPECT_EQ(d.gw.position().shares().v, 100);
    EXPECT_EQ(d.gw.cash_e4(), -(80 * 999'900 + 20 * 1'000'000));
    EXPECT_EQ(d.gw.trouble(), nullptr);
}

TEST(FixGateway, AFillNobodyReportedIsRecoveredFromTheTotals) {
    Desk d;
    d.no_orders();
    ASSERT_TRUE(d.buy());
    d.er(kAck);
    d.er("11=QA0000001-1|150=F|39=1|151=190|14=10|32=10|31=100|6=100|");
    (void)d.reports();
    d.venue("4", "36=9|");  // a hard reset: whatever was in between is gone
    EXPECT_FALSE(d.gw.ready());
    d.gw.poll(d.now);
    EXPECT_EQ(d.sent_types(), "AAFDHAF");
    d.er("11=QA0000001-1|150=I|39=1|38=200|44=100|151=130|14=70|6=99.99571429|");  // 60 more, bought for 599.97 x 10
    EXPECT_EQ(d.reports(), "Fill(999950,60,130)");
    EXPECT_EQ(d.gw.cash_e4(), -(10 * 1'000'000 + 60 * 999'950));
    EXPECT_EQ(d.gw.recovered_fills(), 1U);
}

TEST(FixGateway, RefusedReplaceRestoresTheOldTerms) {
    Desk d;
    d.no_orders();
    ASSERT_TRUE(d.buy());
    d.er(kAck);
    (void)d.reports();
    ASSERT_TRUE(d.gw.replace(OrderId{1}, Price{1'000'100}, Qty{100}, Timestamp{d.now}));
    d.venue("9", "37=V1|11=QA0000001-2|41=QA0000001-1|39=0|434=2|102=2|");
    EXPECT_EQ(d.reports(), "Replaced(1000000,200,200)");
    ASSERT_TRUE(d.gw.replace(OrderId{1}, Price{1'000'100}, Qty{100}, Timestamp{d.now}));
    d.er("11=QA0000001-1|150=4|39=4|151=0|14=0|6=0|");  // cancelled by the venue meanwhile
    EXPECT_EQ(d.reports(), "Rejected(1000000,0,0)");  // the domain's word for "gone" while a replace is pending
}

TEST(FixGateway, RefusedCancelIsTriedAgainAndThenNeedsAPerson) {
    Desk d;
    d.no_orders();
    ASSERT_TRUE(d.buy());
    d.er(kAck);
    (void)d.reports();
    ASSERT_TRUE(d.gw.cancel(OrderId{1}, Timestamp{d.now}));
    int cancels = 1;
    (void)d.sent_types();
    for (int i = 0; i < 2000 && !d.gw.trouble(); ++i) {
        if (i == 0 || d.sent_types().find('F') != std::string::npos) { ++cancels; d.venue("9", "37=V1|11=QA0000001-" + std::to_string(cancels) + "|41=QA0000001-1|39=0|434=1|102=2|"); }
        d.now += 20 * kNsPerMs;
        d.gw.poll(d.now);
    }
    EXPECT_STREQ(d.gw.trouble(), "the venue keeps refusing to cancel an order");
    EXPECT_EQ(cancels, 8);
    EXPECT_EQ(d.reports(), "");             // never told that it is gone
    EXPECT_EQ(d.gw.open_orders(), 1U);
    EXPECT_FALSE(d.buy(2));                 // and nothing new until someone has looked
}

TEST(FixGateway, ARestartRebuildsPositionAndCancelsWhatWasOpen) {
    MessageStore store;
    std::uint64_t mass = 0;
    {
        Desk d(&store);
        d.no_orders();
        ASSERT_TRUE(d.buy());
        d.er(kAck);
        d.er("11=QA0000001-1|150=F|39=1|151=150|14=50|32=50|31=100|6=100|");
        ASSERT_TRUE(d.buy(2));  // no answer before the crash
        mass = d.mass;
    }
    Desk d(&store);
    d.mass = mass;
    EXPECT_EQ(d.gw.position().shares().v, 50);
    EXPECT_EQ(d.gw.last_order_id(), 2U);
    EXPECT_EQ(d.gw.orphans_at_start(), 2U);
    (void)d.sent_types();
    d.gw.poll(d.now);
    EXPECT_EQ(d.sent_types(), "HHAF");
    d.er("11=QA0000001-1|150=I|39=1|38=200|44=100|151=100|14=100|6=100|");      // traded 50 more while we were away
    d.er("11=QA0000002-1|37=NONE|150=I|39=8|151=0|14=0|6=0|");                  // repeated tag 37: refused as malformed
    d.venue("8", "37=NONE|17=1|54=1|11=QA0000002-1|150=I|39=8|151=0|14=0|6=0|");  // never arrived
    d.gw.poll(d.now);
    d.er("11=QA0000001-1|150=I|39=1|38=200|44=100|151=100|14=100|6=100|584=" + std::to_string(mass + 1) + "|912=Y|");
    for (int i = 0; i < 3; ++i) d.gw.poll(d.now);
    EXPECT_EQ(d.gw.position().shares().v, 100);
    EXPECT_FALSE(d.gw.settled());
}

TEST(FixGateway, WhatOnlyAPersonCanSettleTripsTheKillSwitch) {
    const std::pair<const char*, const char*> cases[] = {
        {"8", "37=V9|17=1|55=TEST|54=1|11=SOMEONE|150=F|39=1|151=1|14=1|32=1|31=1|6=1|"},   // not our order
        {"8", "37=V1|17=1|55=TEST|54=1|11=QA0000001-1|150=H|39=0|151=200|14=0|6=0|"},        // trade cancelled
        {"8", "37=V1|17=1|55=TEST|54=2|11=QA0000001-1|150=0|39=0|151=200|14=0|6=0|"},        // other side
        {"8", "37=V1|17=1|55=TEST|54=1|11=QA0000001-1|150=0|39=0|14=0|6=0|"},                // no LeavesQty
        {"8", "37=V1|17=1|55=TEST|54=1|11=QA0000099-1|150=I|39=0|38=5|44=1|151=5|14=0|6=0|"},  // ours, but not in the store
        {"j", "45=3|372=H|379=QA0000001-1|380=3|"},
    };
    for (const auto& [type, rest] : cases) {
        Desk d;
        d.no_orders();
        SimClock clock{Timestamp{d.now}};
        NullJournal j;
        MarketMakerConfig mc;
        mc.initial_var_per_sec = 1e4;
        World::Maker mm(mc, d.gw, clock, j);
        TradingLoop<World::Maker> loop(mm, d.gw);
        ASSERT_TRUE(d.buy());
        d.venue(type, rest);
        loop.run(Timestamp{d.now});
        EXPECT_NE(d.gw.trouble(), nullptr) << rest;
        EXPECT_TRUE(mm.killed()) << rest;
    }
}

TEST(FixGateway, MarketMakerTradesAndTheKillSwitchEmptiesTheVenue) {
    World w(3, scratch("mm"));
    for (int i = 0; i < 4000; ++i) w.step(true, true);
    EXPECT_GT(w.venue.trades, 50U);
    EXPECT_GT(w.venue.open_count(), 0U);
    w.mm->trip_kill_switch(w.clock.t);
    for (int i = 0; i < 100; ++i) w.step(true, false);
    EXPECT_EQ(w.venue.open_count(), 0U);
    const auto orders = w.venue.new_orders;
    for (int i = 0; i < 1000; ++i) w.step(true, false);
    EXPECT_EQ(w.venue.new_orders, orders);
    EXPECT_EQ(w.disagreement(), "");
}

// The engine cancels orders whose new or replace is still unanswered. Both sides must end up agreeing, and the engine
// must never see a report that its order states forbid (it would trip its own kill switch).
TEST(FixGateway, StoppingWithOrdersInFlightLeavesNothingBehind) {
    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        World w(seed, scratch("inflight"));
        w.venue.rules.reject_cancel = w.venue.rules.reject_replace = seed % 2 ? 0.0 : 0.1;
        for (int i = 0; i < 1500; ++i) w.step(true, true);
        int stops = 0;
        for (int i = 0; i < 400; ++i) {
            for (int k = 0; k < 8 && w.mm; ++k) {  // move until something is in flight, then stop at once
                w.move_book();
                if (!w.to_venue->bytes.empty()) break;
            }
            if (!w.mm) { w.step(false, false); continue; }
            ++stops;
            w.mm->on_feed_state(false, w.clock.t);
            const int wait = static_cast<int>(w.rng() % 4);
            for (int k = 0; k < wait; ++k) w.step(false, true);  // sometimes quoting resumes before the answers are in
            w.mm->on_feed_state(true, w.clock.t);
            for (int k = 0; k < 3; ++k) w.step(true, true);
        }
        EXPECT_GT(stops, 300) << seed;
        ASSERT_EQ(w.gw->trouble(), nullptr) << seed;
        ASSERT_FALSE(w.mm->killed()) << seed;
        w.mm->on_feed_state(false, w.clock.t);
        for (int i = 0; i < 4000; ++i) w.step(false, false);
        EXPECT_EQ(w.venue.open_count(), 0U) << seed;
        EXPECT_EQ(w.disagreement(), "") << seed;
        EXPECT_FALSE(w.mm->killed()) << seed;
    }
}

TEST(FixGateway, FaultTrials) {  // fix_trials runs thousands
    for (std::uint64_t seed = 1; seed <= 25; ++seed) {
        World w(seed, scratch("trial"));
        w.faults = {0.01, 0.02, 0.01, 0.02, 0.01, 0.002};
        w.venue.rules.reject_cancel = w.venue.rules.reject_replace = 0.05;
        for (int i = 0; i < 3000; ++i) w.step(true, true);
        w.faults = {};
        for (int i = 0; i < 12'000; ++i) w.step(false, false);
        EXPECT_EQ(w.disagreement(), "") << seed;
        EXPECT_EQ(w.venue.duplicate_ids + w.venue.poss_dup_orders, 0U) << seed;
        EXPECT_TRUE(w.gw->ready()) << seed;
    }
}

// ---------------------------------------------------------------- transport and credentials
TEST(FixSecurity, OnlyLoopback) {
    EXPECT_NO_THROW((void)loopback_address("127.0.0.1", 18270));
    for (const char* h : {"0.0.0.0", "10.0.0.1", "192.0.2.1", "localhost", "::1", "127.0.0.1.example.com", "", "2130706433"}) EXPECT_THROW((void)loopback_address(h, 18270), NetError) << h;
    EXPECT_THROW((void)loopback_address("127.0.0.1", 0), NetError);
    EXPECT_THROW((void)loopback_address("127.0.0.1", 70000), NetError);
}

TEST(FixSecurity, CredentialsFileMustBePrivate) {
    const std::string p = scratch("cred");
    { std::ofstream f(p); f << "# demo\nusername=u\npassword=a=b\n"; }
    ::chmod(p.c_str(), 0644);
    EXPECT_THROW((void)credentials_from_file(p), StoreError);
    ::chmod(p.c_str(), 0600);
    EXPECT_EQ(credentials_from_file(p).password, "a=b");
    { std::ofstream f(p); f << "pasword=hunter2\n"; }
    try { (void)credentials_from_file(p); FAIL(); } catch (const StoreError& e) { EXPECT_EQ(std::string(e.what()).find("hunter2"), std::string::npos); }
    std::filesystem::remove(p);
    ::setenv("FIX_PASSWORD", "x\x01y", 1);
    EXPECT_THROW((void)credentials_from_env(), StoreError);
    EXPECT_EQ(::getenv("FIX_PASSWORD"), nullptr);
}
