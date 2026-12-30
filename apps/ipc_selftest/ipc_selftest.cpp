// Cross-language check of the IPC schema (schemas/ipc_messages.hpp) against the Java codecs.
//
//   ipc_selftest write DIR   create telemetry.ring and control.ring in DIR, put one of each engine message
//                            (with known values) on the telemetry ring
//   ipc_selftest check DIR   read the control ring and check the commands the Java test wrote
//
// The Java half is WarmSelfTest's "codec" case: it reads what `write` produced and writes the commands that
// `check` expects. Any offset that differs between the two languages fails one side or the other.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "platform/shm_ring.hpp"
#include "schemas/ipc_messages.hpp"

using namespace qa;
namespace fs = std::filesystem;

namespace {

ipc::ParamsBlock sample_block() {
    ipc::ParamsBlock b{};
    b.gamma = 0.05; b.k = 300; b.tau_seconds = 30; b.min_half_spread_ticks = 0.5; b.skew_ticks_at_max = 3; b.pull_imbalance = 0.5;
    b.quote_qty = 100; b.max_position = 1000; b.requote_ticks = 1; b.max_spread_ticks = 1'000'000; b.join_only = 1;
    b.max_order_qty = 500; b.max_order_notional_usd = 500'000; b.risk_max_position = 1000; b.collar_ticks = 50; b.max_msgs_per_second = 200;
    return b;
}

int fail(const char* what) { std::fprintf(stderr, "ipc_selftest: %s\n", what); return 1; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: ipc_selftest write|check DIR\n"); return 2; }
    const std::string mode = argv[1];
    const fs::path dir = argv[2];
    if (mode == "write") {
        fs::create_directories(dir);
        ShmRing tel((dir / "telemetry.ring").string(), 1 << 16, true);
        ShmRing ctl((dir / "control.ring").string(), 1 << 16, true);
        auto put = [&](ipc::MsgType t, const auto& m) { return tel.try_write(static_cast<std::uint32_t>(t), &m, sizeof m, 123); };
        ipc::SymbolInfo si{};
        si.ts = 1; si.sym_id = 3; std::memcpy(si.symbol, "QQQ     ", 8); si.tick = 100; si.lot = 100;
        ipc::Snapshot s{};
        s.ts = 34'200'000'000'000; s.wall_ns = 1'700'000'000'000'000'000; s.sym_id = 3; s.working = 2;
        s.flags = ipc::kFlagOperatorOn | ipc::kFlagQuoting | ipc::kFlagFeedOk;
        s.bid_px = 1'550'100; s.bid_qty = 700; s.ask_px = 1'550'200; s.ask_qty = 900;
        s.our_bid_px = 1'550'100; s.our_bid_qty = 100; s.our_ask_px = 1'550'200; s.our_ask_qty = 100;
        s.position = -300; s.net_pnl_usd = 12.34; s.fees_usd = -5.5; s.fair_px = 1'550'150.5;
        s.orders_sent = 11; s.cancels_sent = 12; s.replaces_sent = 13; s.risk_rejects = 14; s.fills = 15; s.maker_shares = 1600; s.taker_shares = 17;
        ipc::Fill f{34'200'000'000'001, 3, 1, 1, 0, 99, 1'550'100, 200, -300};
        ipc::Event e{34'200'000'000'002, 3, 8, 7, 0, 77, 1'550'000, 100};
        ipc::Params p{};
        p.ts = 5; p.cmd_seq = 42; p.sym_id = 3; p.p = sample_block();
        ipc::Heartbeat hb{34'200'000'000'003, 9, 60.0, 0.25, 123'456, 1, 0, 1'800'000'000'123};
        ipc::CommandAck ack{42, 6, 0, 0, {}};
        std::strcpy(ack.reason, "quote size above the max order size");
        // Enough records to wrap the 64 KB ring once, so the padding path is exercised too.
        bool ok = put(ipc::MsgType::SymbolInfo, si);
        for (int i = 0; i < 300 && ok; ++i) ok = put(ipc::MsgType::Snapshot, s);
        ok = ok && put(ipc::MsgType::Fill, f) && put(ipc::MsgType::Event, e) && put(ipc::MsgType::Params, p) &&
             put(ipc::MsgType::Heartbeat, hb) && put(ipc::MsgType::CommandAck, ack);
        if (!ok) return fail("telemetry ring full");
        std::printf("ipc_selftest: wrote 306 records to %s\n", dir.string().c_str());
        return 0;
    }
    if (mode == "check") {
        ShmRing ctl((dir / "control.ring").string(), 1 << 16, false);
        int seen = 0, bad = 0;
        ctl.read([&](std::uint32_t type, const std::uint8_t* p, std::size_t n) {
            ++seen;
            switch (static_cast<ipc::MsgType>(type)) {
                case ipc::MsgType::CmdEnable: {
                    ipc::CmdEnable c; std::memcpy(&c, p, std::min(n, sizeof c));
                    if (c.cmd_seq != 1 || c.sym_id != 3 || c.on != 1) ++bad;
                    break;
                }
                case ipc::MsgType::CmdKill: { ipc::CmdSimple c; std::memcpy(&c, p, sizeof c); if (c.cmd_seq != 2) ++bad; break; }
                case ipc::MsgType::CmdRearm: { ipc::CmdRearm c; std::memcpy(&c, p, sizeof c); if (c.cmd_seq != 3 || c.kill_id != 1'800'000'000'123) ++bad; break; }
                case ipc::MsgType::CmdSetParams: {
                    ipc::CmdSetParams c; std::memcpy(&c, p, std::min(n, sizeof c));
                    const ipc::ParamsBlock want = sample_block();
                    if (c.cmd_seq != 4 || c.sym_id != 0xFFFF || std::memcmp(&c.p, &want, sizeof want) != 0) ++bad;
                    break;
                }
                case ipc::MsgType::CmdFlatten: { ipc::CmdFlatten c; std::memcpy(&c, p, sizeof c); if (c.cmd_seq != 5 || c.sym_id != 3) ++bad; break; }
                case ipc::MsgType::CmdSetSpeed: { ipc::CmdSetSpeed c; std::memcpy(&c, p, sizeof c); if (c.cmd_seq != 6 || c.speed != 120.5) ++bad; break; }
                case ipc::MsgType::CmdSetOverlay: {
                    ipc::CmdSetOverlay c; std::memcpy(&c, p, std::min(n, sizeof c));
                    if (c.cmd_seq != 7 || c.sym_id != 3 || c.caution != 2 || c.bias_ticks != -0.25) ++bad;
                    break;
                }
                default: ++bad;
            }
        });
        if (seen != 7 || bad != 0) {
            std::fprintf(stderr, "ipc_selftest: %d commands seen, %d wrong\n", seen, bad);
            return 1;
        }
        std::printf("ipc_selftest: all 7 Java-encoded commands decoded as expected\n");
        return 0;
    }
    return fail("unknown mode");
}
