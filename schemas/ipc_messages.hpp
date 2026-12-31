// IPC schema between the C++ engine (hot path) and the Java warm path. This header is the single source of
// truth: every message is a fixed-layout, little-endian, trivially copyable struct, read in place on both
// sides (SBE style: no parsing, no allocation). warm/.../ipc/Messages.java mirrors these offsets, and
// apps/ipc_selftest plus the Java IpcSelfTest check that both agree byte for byte.
//
// Why not generated SBE: the build machines here cannot reach Maven Central for sbe-tool, so the codecs are
// hand-written against this header and pinned by static_asserts and a cross-language test.
//
// Every message starts with a RecordHeader written by the ring (length, type). Offsets below are within the
// payload, after that header.
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace qa::ipc {

enum class MsgType : std::uint32_t {
    Padding = 0,
    // engine -> warm (telemetry ring)
    SymbolInfo = 1,
    Snapshot = 2,
    Fill = 3,
    Event = 4,
    Params = 5,
    Heartbeat = 6,
    CommandAck = 7,
    Resync = 8,  // the engine is about to resend symbols, parameters and every fill: forget what you had
    // warm -> engine (control ring)
    CmdEnable = 101,
    CmdKill = 102,
    CmdRearm = 103,
    CmdSetParams = 104,
    CmdFlatten = 105,
    CmdSetSpeed = 106,
    CmdSetOverlay = 107,
    CmdHello = 108,  // the warm path (re)attached: answer with Resync (layout CmdSimple, no ack)
};

inline constexpr std::uint16_t kAllSymbols = 0xFFFF;

// Snapshot.flags
inline constexpr std::uint32_t kFlagOperatorOn = 1u << 0, kFlagInSession = 1u << 1, kFlagQuoting = 1u << 2,
                               kFlagKilled = 1u << 3, kFlagFeedOk = 1u << 4, kFlagSessionOver = 1u << 5,
                               kFlagCaution = 1u << 6, kFlagEventPause = 1u << 7, kFlagFlattening = 1u << 8;

// All strategy and risk parameters, as one block: the warm path sends it whole and the engine echoes it.
struct ParamsBlock {
    double gamma, k, tau_seconds, min_half_spread_ticks, skew_ticks_at_max, pull_imbalance;   //   0..47
    std::int64_t quote_qty, max_position, requote_ticks, max_spread_ticks, join_only;        //  48..87
    std::int64_t max_order_qty, max_order_notional_usd, risk_max_position, collar_ticks, max_msgs_per_second;  // 88..127
};
static_assert(sizeof(ParamsBlock) == 128);

struct SymbolInfo {             // sent once per symbol at start
    std::int64_t ts;            //  0
    std::uint16_t sym_id;       //  8
    char symbol[8];             // 10, space padded
    std::uint8_t pad[6];        // 18
    std::int64_t tick;          // 24 price units (USD x 10^4)
    std::int64_t lot;           // 32
};
static_assert(sizeof(SymbolInfo) == 40 && offsetof(SymbolInfo, tick) == 24);

struct Snapshot {               // per symbol, about 10 times a second of wall time, and on any state change
    std::int64_t ts;            //   0 exchange time, ns since midnight
    std::int64_t wall_ns;       //   8 wall clock, ns since the epoch
    std::uint16_t sym_id;       //  16
    std::uint16_t working;      //  18 our working orders (0..3)
    std::uint32_t flags;        //  20
    std::int64_t bid_px, bid_qty, ask_px, ask_qty;                          // 24..55 market touch (others)
    std::int64_t our_bid_px, our_bid_qty, our_ask_px, our_ask_qty;          // 56..87 0 when not working
    std::int64_t position;      //  88
    double net_pnl_usd;         //  96 marked to fair value
    double fees_usd;            // 104 (negative = rebates earned)
    double fair_px;             // 112 price units
    std::int64_t orders_sent, cancels_sent, replaces_sent, risk_rejects, fills, maker_shares, taker_shares;  // 120..175
};
static_assert(sizeof(Snapshot) == 176 && offsetof(Snapshot, position) == 88 && offsetof(Snapshot, orders_sent) == 120);

struct Fill {
    std::int64_t ts;            //  0
    std::uint16_t sym_id;       //  8
    std::uint8_t side;          // 10 0 buy, 1 sell
    std::uint8_t taker;         // 11
    std::uint32_t resent;       // 12 1 = sent before (resync): rebuild positions from it, do not store it again
    std::uint64_t order_id;     // 16
    std::int64_t price;         // 24
    std::int64_t qty;           // 32
    std::int64_t position_after;  // 40
};
static_assert(sizeof(Fill) == 48);

struct Event {                  // journal events worth a person's attention
    std::int64_t ts;            //  0
    std::uint16_t sym_id;       //  8
    std::uint8_t kind;          // 10 JournalKind
    std::uint8_t detail;        // 11 e.g. RiskVerdict
    std::uint32_t pad;          // 12
    std::uint64_t order_id;     // 16
    std::int64_t price;         // 24
    std::int64_t qty;           // 32
};
static_assert(sizeof(Event) == 40);

struct Params {
    std::int64_t ts;            //  0
    std::uint64_t cmd_seq;      //  8 the command that caused it (0 = startup)
    std::uint16_t sym_id;       // 16
    std::uint8_t pad[6];        // 18
    ParamsBlock p;              // 24
};
static_assert(sizeof(Params) == 152 && offsetof(Params, p) == 24);

struct Heartbeat {
    std::int64_t ts;            //  0 exchange time reached by the replay
    std::int64_t wall_ns;       //  8
    double speed;               // 16 replay speed (0 = as fast as possible)
    double progress;            // 24 0..1 through the day's messages
    std::int64_t messages;      // 32 processed so far
    std::uint32_t killed;       // 40 any symbol
    std::uint32_t done;         // 44 replay finished
    std::uint64_t kill_id;      // 48 grows with every kill, also across restarts: a re-arm names the last one its giver saw
};
static_assert(sizeof(Heartbeat) == 56 && offsetof(Heartbeat, kill_id) == 48);

struct Resync { std::uint64_t generation; std::int64_t ts; };
static_assert(sizeof(Resync) == 16);

// Event.detail for JournalKind::KillSwitch: 0 tripped, 1 re-armed, and two causes only the engine knows.
inline constexpr std::uint8_t kKillWarmLost = 2, kKillRecovered = 3;

struct CommandAck {
    std::uint64_t cmd_seq;      //  0
    std::int64_t ts;            //  8
    std::uint32_t ok;           // 16
    std::uint32_t pad;          // 20
    char reason[40];            // 24 zero terminated when not ok
};
static_assert(sizeof(CommandAck) == 64);

// ---- commands (warm -> engine) -----------------------------------------------------------------
struct CmdEnable { std::uint64_t cmd_seq; std::uint16_t sym_id; std::uint8_t on; std::uint8_t pad[5]; };
static_assert(sizeof(CmdEnable) == 16);
struct CmdSimple { std::uint64_t cmd_seq; };  // Kill
static_assert(sizeof(CmdSimple) == 8);
struct CmdRearm { std::uint64_t cmd_seq; std::uint64_t kill_id; };
static_assert(sizeof(CmdRearm) == 16);
struct CmdSetParams { std::uint64_t cmd_seq; std::uint16_t sym_id; std::uint8_t pad[6]; ParamsBlock p; };
static_assert(sizeof(CmdSetParams) == 144 && offsetof(CmdSetParams, p) == 16);
struct CmdFlatten { std::uint64_t cmd_seq; std::uint16_t sym_id; std::uint8_t pad[6]; };
static_assert(sizeof(CmdFlatten) == 16);
struct CmdSetSpeed { std::uint64_t cmd_seq; double speed; };
static_assert(sizeof(CmdSetSpeed) == 16);
// Event overlay from the information layer: caution 0 normal, 1 half size and a tick back, 2 paused; bias in ticks.
struct CmdSetOverlay { std::uint64_t cmd_seq; std::uint16_t sym_id; std::uint8_t caution; std::uint8_t pad[5]; double bias_ticks; };
static_assert(sizeof(CmdSetOverlay) == 24 && offsetof(CmdSetOverlay, bias_ticks) == 16);

static_assert(std::is_trivially_copyable_v<Snapshot> && std::is_trivially_copyable_v<ParamsBlock>);

}  // namespace qa::ipc
