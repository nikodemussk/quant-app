// Watchdog, durable journal and ring re-attachment, without processes (tests/fault_injection.py has those).
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <random>

#include "adapters/outbound/journal/engine_journal.hpp"
#include "apps/mm_engine/warm_watchdog.hpp"
#include "platform/shm_ring.hpp"

using namespace qa;
namespace fs = std::filesystem;
using ejournal::OrderRec;
using ejournal::RecType;

namespace {
struct Tmp {
    fs::path dir = fs::temp_directory_path() / ("qa-rec-" + std::to_string(std::random_device{}()));
    Tmp() { fs::create_directories(dir); }
    ~Tmp() { fs::remove_all(dir); }
    std::string file(const char* n = "j") const { return (dir / n).string(); }
};
std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
void spit(const std::string& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; }
OrderRec rec(JournalKind k, std::uint64_t id, Side s, std::int64_t px, std::int64_t qty, std::int64_t pos, std::uint8_t detail = 0) {
    return {100, px, qty, k == JournalKind::Fill ? -20 : 0, pos, id, static_cast<std::uint8_t>(k), static_cast<std::uint8_t>(s), detail, {}};
}
// order 1 fills in two parts, order 2 is cancelled, order 3 is live with a replace unanswered, order 4 never acknowledged
void sample(const std::string& p) {
    ejournal::Writer w(p);
    w.start_new(7, "day");
    auto o = [&](const OrderRec& r) { w.add(RecType::Order, 0, r); };
    o(rec(JournalKind::OrderSent, 1, Side::Buy, 5000, 200, 0));
    o(rec(JournalKind::Ack, 1, Side::Buy, 5000, 200, 0));
    o(rec(JournalKind::Fill, 1, Side::Buy, 5000, 50, 50));
    o(rec(JournalKind::OrderSent, 2, Side::Sell, 5100, 200, 50));
    o(rec(JournalKind::Cancelled, 2, Side::Sell, 5100, 200, 50));
    o(rec(JournalKind::Fill, 1, Side::Buy, 5000, 150, 200));
    o(rec(JournalKind::OrderSent, 3, Side::Sell, 5100, 200, 200));
    o(rec(JournalKind::Fill, 3, Side::Sell, 5100, 100, 100));
    o(rec(JournalKind::ReplaceSent, 3, Side::Sell, 5200, 200, 100));
    o(rec(JournalKind::OrderSent, 4, Side::Buy, 4900, 200, 100));
    w.flush();
}
constexpr std::size_t kOrderBytes = sizeof(ejournal::RecHeader) + sizeof(OrderRec);
}  // namespace

TEST(EngineJournal, RebuildsBooksAndUnprovenOrders) {
    Tmp t;
    sample(t.file());
    const auto r = ejournal::recover(t.file());
    ASSERT_TRUE(r.exists);
    EXPECT_FALSE(r.clean_end);
    const auto& s = r.symbols.at(0);
    EXPECT_EQ(s.position, 100);
    EXPECT_EQ(s.cash_e4, -5000 * 200 + 5100 * 100);
    EXPECT_EQ(s.fees_e4, -20 * 300);
    EXPECT_EQ(s.last_id, 4u);
    ASSERT_EQ(s.open.size(), 2u);
    EXPECT_EQ(s.open.at(3).leaves, 100);
    EXPECT_EQ(s.open.at(3).pending_price, 5200);
    EXPECT_FALSE(s.open.at(4).acked);
}

TEST(EngineJournal, IdsAfterACrashAreBeyondAnythingTheOldEngineSent) {
    const std::int64_t day = 1'798'000'000'000;  // unix ms
    EXPECT_GT(ejournal::id_after_crash(0, day), 0u);
    EXPECT_GT(ejournal::id_after_crash(4, day + 1), ejournal::id_after_crash(4, day) + 9);  // two crashes, nothing flushed between
    EXPECT_EQ(ejournal::id_after_crash(UINT64_MAX / 2, day), UINT64_MAX / 2);               // never backwards
    EXPECT_LT(ejournal::id_after_crash(4, day), std::uint64_t{1} << 53);                    // exact in the console too
}

// Cut the file at every possible byte: always the state after some whole number of records, never an error.
TEST(EngineJournal, EveryTruncationIsATornTail) {
    Tmp t;
    sample(t.file());
    const std::string full = slurp(t.file());
    for (std::size_t n = 0; n <= full.size(); ++n) {
        spit(t.file("cut"), full.substr(0, n));
        const auto r = ejournal::recover(t.file("cut"));
        if (n < sizeof(ejournal::FileHeader)) { EXPECT_FALSE(r.exists); continue; }
        EXPECT_EQ(r.records, (n - sizeof(ejournal::FileHeader)) / kOrderBytes) << n;
        EXPECT_EQ(r.valid_bytes + r.torn_bytes, n);
    }
}

// Flip a bit in every byte before the last record: always refused.
TEST(EngineJournal, DamageBeforeTheEndIsRefused) {
    Tmp t;
    sample(t.file());
    const std::string full = slurp(t.file());
    for (std::size_t i = 0; i < full.size() - kOrderBytes; ++i) {
        std::string bad = full;
        bad[i] = static_cast<char>(bad[i] ^ 0x10);
        spit(t.file("bad"), bad);
        EXPECT_THROW((void)ejournal::recover(t.file("bad")), ejournal::CorruptJournal) << i;
    }
}

TEST(EngineJournal, MissingRecordAndWrongBooksAreRefused) {
    Tmp t;
    sample(t.file());
    std::string gap = slurp(t.file());
    gap.erase(sizeof(ejournal::FileHeader) + 2 * kOrderBytes, kOrderBytes);
    spit(t.file("gap"), gap);
    EXPECT_THROW((void)ejournal::recover(t.file("gap")), ejournal::CorruptJournal);
    {
        ejournal::Writer w(t.file("sum"));
        w.start_new(7, "day");
        w.add(RecType::Order, 0, rec(JournalKind::Fill, 1, Side::Buy, 5000, 50, 60));
        w.flush();
    }
    EXPECT_THROW((void)ejournal::recover(t.file("sum")), ejournal::CorruptJournal);
}

TEST(EngineJournal, ResumeCutsTheTornTailAndContinues) {
    Tmp t;
    sample(t.file());
    const std::string full = slurp(t.file());
    spit(t.file(), full.substr(0, full.size() - 5));
    const auto r = ejournal::recover(t.file());
    {
        ejournal::Writer w(t.file());
        w.resume(r);
        w.add(RecType::End, 0, std::int64_t{200});
        w.flush();
    }
    const auto again = ejournal::recover(t.file());
    EXPECT_EQ(again.torn_bytes, 0u);
    EXPECT_EQ(again.records, r.records + 1);
    EXPECT_TRUE(again.clean_end);
}

TEST(EngineJournal, OneWriterAtATime) {
    Tmp t;
    ejournal::Writer w(t.file());
    EXPECT_THROW(ejournal::Writer(t.file()), std::runtime_error);
}

TEST(WarmWatchdog, NeedsMovementNotJustAStamp) {
    WarmWatchdog w(100, 5);  // 5 was left behind by a dead process
    EXPECT_EQ(w.update(5, 1'000'000), WarmWatchdog::Change::None);
    EXPECT_EQ(w.state(), WarmWatchdog::State::Waiting);
    EXPECT_EQ(w.update(6, 1'000'000), WarmWatchdog::Change::Connected);
    EXPECT_EQ(w.update(6, 1'000'100), WarmWatchdog::Change::None);
    EXPECT_EQ(w.update(6, 1'000'101), WarmWatchdog::Change::Lost);
    EXPECT_EQ(w.update(6, 2'000'000), WarmWatchdog::Change::None);  // reported once
    EXPECT_EQ(w.update(4, 2'000'001), WarmWatchdog::Change::Back);  // the warm path's clock stepped back: still alive
    EXPECT_EQ(w.update(3, 9'000'000), WarmWatchdog::Change::None);  // the engine itself stalled: not the warm path's fault
}

TEST(ShmRing, EngineReattachesWithoutReplacingTheFile) {
    Tmp t;
    const std::string p = t.file("r.ring");
    EXPECT_FALSE(ShmRing::reusable(p, 1 << 12));
    const std::uint64_t v = 42;
    {
        ShmRing a(p, 1 << 12, true);
        a.bump_generation();
        ASSERT_TRUE(a.try_write(9, &v, sizeof v));
        ShmRing reader(p, 1 << 12, false);  // the process that stays alive
        ASSERT_TRUE(ShmRing::reusable(p, 1 << 12));
        ShmRing b(p, 1 << 12, false);  // the restarted producer
        b.bump_generation();
        ASSERT_TRUE(b.try_write(9, &v, sizeof v));
        EXPECT_EQ(reader.generation(), 2u);
        EXPECT_EQ(reader.read([&](std::uint32_t type, const std::uint8_t*, std::size_t) { EXPECT_EQ(type, 9u); }), 2u);
    }
    EXPECT_FALSE(ShmRing::reusable(p, 1 << 13));
    std::string raw = slurp(p);
    raw[0] = 'x';
    spit(p, raw);
    EXPECT_FALSE(ShmRing::reusable(p, 1 << 12));
}
