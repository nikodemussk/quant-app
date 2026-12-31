// Unit tests of the network adapters: policy, credentials, framing, session rules and OUCH decoding.
#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <sys/stat.h>

#include "adapters/inbound/udp_feed/udp_rewinder.hpp"
#include "adapters/outbound/ouch/order_transport.hpp"
#include "apps/mock_exchange/feed_publisher.hpp"
#include "apps/mock_exchange/mock_exchange.hpp"

using namespace qa;

TEST(NetPolicy, OnlyLoopbackUnlessListedExactly) {
    const net::Policy closed;
    EXPECT_NO_THROW(closed.require(net::parse_endpoint("127.0.0.1:1")));
    EXPECT_THROW(closed.require(net::parse_endpoint("10.0.0.1:1")), std::runtime_error);
    EXPECT_THROW(closed.require(net::parse_endpoint("0.0.0.0:1")), std::runtime_error);
    const auto one = net::Policy::from_list("10.0.0.1");
    EXPECT_NO_THROW(one.require(net::parse_endpoint("10.0.0.1:1")));
    EXPECT_THROW(one.require(net::parse_endpoint("10.0.0.2:1")), std::runtime_error);
    for (const char* bad : {"localhost:80", "127.0.0.1", "127.0.0.1:", "127.0.0.1:70000", "127.0.0.1:-1", "1.2.3:4"})
        EXPECT_THROW((void)net::parse_endpoint(bad), std::runtime_error) << bad;
}

TEST(OrderTransport, NonLoopbackOrderEntryNeedsTheOptInEvenWhenAllowlisted) {
    const Credentials c("u", "p");
    ouch::OrderClient client("SYNTH", "QAPP", c, {}, 0);
    const auto far = net::parse_endpoint("192.0.2.1:9");  // TEST-NET: never routed, and nothing connects here anyway
    EXPECT_THROW(ouch::OrderTransport(client, far), std::runtime_error);
    EXPECT_THROW(ouch::OrderTransport(client, far, net::Policy::from_list("192.0.2.1")), std::runtime_error);
    EXPECT_THROW(ouch::OrderTransport(client, far, {}, ouch::RealOrderEntry::kIUnderstandThisSendsRealOrders), std::runtime_error);
}

TEST(CredentialsFile, MustBePrivateRegularAndWellFormed) {
    const std::string f = ::testing::TempDir() + "qa_creds_" + std::to_string(::getpid());
    { std::ofstream(f) << "user1\nsecret\n"; }
    ::chmod(f.c_str(), 0644);
    EXPECT_THROW((void)Credentials::from_file(f), std::runtime_error);
    ::chmod(f.c_str(), 0600);
    const auto c = Credentials::from_file(f);
    EXPECT_EQ(c.user(), "user1");
    EXPECT_EQ(c.password(), "secret");
    const std::string link = f + "_link";
    ASSERT_EQ(::symlink(f.c_str(), link.c_str()), 0);
    EXPECT_THROW((void)Credentials::from_file(link), std::runtime_error);
    ::unlink(link.c_str());
    ::unlink(f.c_str());
    EXPECT_THROW(Credentials("toolong", "x"), std::runtime_error);
    EXPECT_THROW(Credentials("u", "has space"), std::runtime_error);
}

TEST(CredentialsEnv, AreRemovedFromTheEnvironmentOnceRead) {
    ::unsetenv("QA_SOUP_FILE");
    ::setenv("QA_SOUP_USER", "abc", 1);
    ::setenv("QA_SOUP_PASSWORD", "def", 1);
    const auto c = Credentials::load();
    EXPECT_EQ(c.password(), "def");
    EXPECT_EQ(std::getenv("QA_SOUP_PASSWORD"), nullptr);
    EXPECT_THROW((void)Credentials::load(), std::runtime_error);
}

TEST(SoupFramer, RejectsBadLengthsBeforeBufferingTheBody) {
    soup::Framer f;
    auto ok = [](char, const std::uint8_t*, std::size_t) { return true; };
    const std::uint8_t zero[] = {0, 0}, huge[] = {0xFF, 0xFF};
    EXPECT_FALSE(f.feed(zero, 2, ok));
    f.reset();
    EXPECT_FALSE(f.feed(huge, 2, ok));
}

namespace {
struct Null {
    int logins{0}, messages{0}, idles{0}, disconnects{0};
    bool accept{true};
    bool on_sequenced(const std::uint8_t*, std::size_t) { messages += accept ? 1 : 0; return accept; }
    void on_login(std::int64_t) { ++logins; }
    void on_server_idle(std::int64_t) { ++idles; }
    void on_disconnect(std::int64_t) { ++disconnects; }
};
std::vector<std::uint8_t> accepted(std::uint64_t seq, const char* session = "SESSION001") {
    std::array<std::uint8_t, 30> a;
    std::memcpy(a.data(), session, 10);
    soup::put_seq(a.data() + 10, seq);
    std::vector<std::uint8_t> v;
    soup::append_packet(v, 'A', a.data(), a.size());
    return v;
}
std::vector<std::uint8_t> sequenced(int n) {
    std::vector<std::uint8_t> v;
    const std::uint8_t b = 1;
    for (int i = 0; i < n; ++i) soup::append_packet(v, 'S', &b, 1);
    return v;
}
bool give(auto& s, const std::vector<std::uint8_t>& v, std::int64_t now) { return s.on_bytes(v.data(), v.size(), now); }
}  // namespace

TEST(SoupSession, ResumesAtTheNextSequenceAndSkipsRepeats) {
    Null h;
    const Credentials c("user", "pass");
    soup::ClientSession<Null> s(h, c, {});
    s.connecting(0);
    s.on_connected(0);
    ASSERT_EQ(s.tx().size(), 49u);
    EXPECT_EQ(std::string(s.tx().begin() + 3, s.tx().begin() + 19), "user  pass      ");
    EXPECT_TRUE(give(s, accepted(1), 1));
    EXPECT_TRUE(give(s, sequenced(5), 2));
    EXPECT_EQ(s.next_seq(), 6u);
    s.on_closed(3);
    EXPECT_EQ(h.disconnects, 1);
    EXPECT_FALSE(s.wants_connection(4));  // backs off first
    ASSERT_TRUE(s.wants_connection(1'000'000'000));
    s.connecting(1'000'000'000);
    s.on_connected(1'000'000'000);
    EXPECT_EQ(std::string(s.tx().begin() + 19, s.tx().begin() + 49), "SESSION001                   6");
    EXPECT_TRUE(give(s, accepted(3), 1'000'000'001));  // three repeats, then two new
    EXPECT_TRUE(give(s, sequenced(5), 1'000'000'002));
    EXPECT_EQ(h.messages, 7);
    EXPECT_EQ(s.next_seq(), 8u);
}

TEST(SoupSession, StopsForGoodWhenResumingIsImpossibleOrLoginIsRefused) {
    const Credentials c("user", "pass");
    auto after_drop = [&](const std::vector<std::uint8_t>& reply) {
        Null h;
        soup::ClientSession<Null> s(h, c, {});
        s.connecting(0); s.on_connected(0);
        EXPECT_TRUE(give(s, accepted(1), 1));
        EXPECT_TRUE(give(s, sequenced(2), 1));
        s.on_closed(2);
        s.connecting(kNsPerSec); s.on_connected(kNsPerSec);
        EXPECT_FALSE(give(s, reply, kNsPerSec));
        s.on_closed(kNsPerSec);
        EXPECT_EQ(s.state(), soup::State::Halted);
        EXPECT_FALSE(s.wants_connection(INT64_MAX));
    };
    after_drop(accepted(9));                  // messages lost
    after_drop(accepted(3, "SESSION002"));    // another session
    std::vector<std::uint8_t> j;
    const std::uint8_t a = 'A';
    soup::append_packet(j, 'J', &a, 1);
    after_drop(j);
}

TEST(SoupSession, UndecodableMessageIsRetriedThenHalts) {
    Null h;
    h.accept = false;
    const Credentials c("user", "pass");
    soup::ClientSession<Null> s(h, c, {});
    std::int64_t now = 0;
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(s.wants_connection(now));
        s.connecting(now); s.on_connected(now);
        EXPECT_TRUE(give(s, accepted(1), now));
        EXPECT_FALSE(give(s, sequenced(1), now));
        EXPECT_EQ(s.next_seq(), 1u);
        s.on_closed(now);
        now += 60 * kNsPerSec;
    }
    EXPECT_EQ(s.state(), soup::State::Halted);
}

TEST(SoupSession, SilenceClosesTheConnection) {
    Null h;
    const Credentials c("user", "pass");
    soup::ClientSession<Null> s(h, c, {});
    s.connecting(0); s.on_connected(0);
    EXPECT_TRUE(give(s, accepted(1), 0));
    EXPECT_TRUE(s.tick(15 * kNsPerSec));
    EXPECT_FALSE(s.tick(15 * kNsPerSec + 1));
}

TEST(OrderClient, RefusesEverythingUntilReconciledAndAlwaysAnswers) {
    const Credentials c("u", "p");
    ouch::OrderClient o("SYNTH", "QAPP", c, {}, 0);
    EXPECT_FALSE(o.send(NewOrder{OrderId{1}, {}, Side::Buy, Price{100}, Qty{100}, false}, Timestamp{1}));
    int rejected = 0;
    o.drain([&](const ExecutionReport& r) { rejected += r.type == ExecType::Rejected; });
    EXPECT_EQ(rejected, 1);
    EXPECT_EQ(o.orders_sent(), 0u);
}

// A cancel that meets a replace on the way names an order that is gone: it has to follow the new one.
TEST(OrderClient, ACancelBehindAReplaceReachesTheReplacement) {
    const Credentials cred("tester", "t0psecret");
    mock::MockExchange exchange(0, cred, 7, 100'000'000);
    soup::ClientConfig cfg;
    cfg.backoff_min_ns = 5'000'000;
    ouch::OrderClient o("SYNTH", "QAPP", cred, cfg, 1000);
    ouch::OrderTransport link(o, net::Endpoint{0x7F000001U, exchange.port()});
    std::int64_t now = 0;
    const auto run = [&](int ms, auto done) {
        for (int i = 0; i < ms && !done(); ++i) {
            now += 1'000'000;
            exchange.step(now);
            link.step(now);
            o.drain([](const ExecutionReport&) {});
            link.flush(now);
        }
        return done();
    };
    ASSERT_TRUE(run(20'000, [&] { return o.phase() == ouch::OrderClient::Phase::Ready; }));
    ASSERT_TRUE(o.send(NewOrder{OrderId{1}, {}, Side::Buy, Price{100'000}, Qty{100}, false}, Timestamp{now}));
    ASSERT_TRUE(run(2'000, [&] { return exchange.open().size() == 1; }));
    (void)run(50, [] { return false; });
    ASSERT_TRUE(o.replace(OrderId{1}, Price{99'900}, Qty{100}, Timestamp{now}));
    ASSERT_TRUE(o.cancel(OrderId{1}, Timestamp{now}));
    EXPECT_TRUE(run(2'000, [&] { return exchange.open().empty(); }));
}

TEST(Ouch42Inbound, LengthsMustMatchExactlyAndFieldsMustBeInRange) {
    std::vector<std::uint8_t> e(40, ' ');
    e[0] = 'E';
    ouch::put_token(&e[9], 77);
    ouch::put_be32(&e[23], 300);
    ouch::put_be32(&e[27], 1'234'500);
    e[31] = 'R';
    const auto d = ouch::decode(e.data(), e.size());
    ASSERT_TRUE(d);
    EXPECT_EQ(d->token, 77u);
    EXPECT_EQ(d->shares.v, 300);
    EXPECT_EQ(d->price.v, 1'234'500);
    EXPECT_TRUE(ouch::removed_liquidity(d->code));
    for (std::size_t n = 0; n < e.size(); ++n) EXPECT_FALSE(ouch::decode(std::vector<std::uint8_t>(e.begin(), e.begin() + static_cast<std::ptrdiff_t>(n)).data(), n));
    ouch::put_be32(&e[23], 0xFFFFFFFF);
    EXPECT_FALSE(ouch::decode(e.data(), e.size()));
}

namespace {
struct Sink { int delivered{0}, gaps{0}, lost{0};
    void on_message(const std::uint8_t*, std::size_t, Timestamp) { ++delivered; }
    void on_gap(std::uint64_t, std::uint64_t, Timestamp) { ++gaps; }
    void on_recovered(Timestamp) {}
    void on_unrecoverable(Timestamp) { ++lost; } };
}  // namespace

TEST(MoldUdp64, AbsurdSequenceNumbersNeitherAllocateNorRecover) {
    Sink h;
    mold::UdpRewinder rw(net::Fd{}, {});
    mold::Session<Sink, mold::UdpRewinder> s(h, rw);
    std::vector<std::uint8_t> p(mold::kHeader, 'A');
    p[18] = p[19] = 0;  // a heartbeat claiming a colossal next sequence number
    for (int i = 10; i < 18; ++i) p[static_cast<std::size_t>(i)] = 0xFF;
    s.on_packet(p.data(), p.size(), Timestamp{1});
    EXPECT_EQ(h.gaps, 0);
    EXPECT_EQ(s.stats().malformed, 1u);
    p[10] = 0; p[11] = 1;  // plausible, but far more than any rewinder should fetch
    s.on_packet(p.data(), p.size(), Timestamp{2});
    EXPECT_EQ(h.gaps, 1);
    EXPECT_EQ(h.lost, 1);
    EXPECT_FALSE(s.healthy());
}
