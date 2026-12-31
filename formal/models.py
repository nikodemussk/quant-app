"""Every claim that is checked, and the answer that is expected. A known gap is a claim too: it must stay refuted, so
that nobody can fix the code, or break the model, without this list noticing."""
from __future__ import annotations

from dataclasses import dataclass

HOLDS, GAP = "holds", "gap"


@dataclass(frozen=True)
class Claim:
    name: str
    module: str
    constants: str
    properties: tuple[str, ...]
    expect: str = HOLDS
    temporal: bool = False
    note: str = ""

    def config(self) -> str:
        kind = "PROPERTIES" if self.temporal else "INVARIANTS"
        return f"SPECIFICATION {'Fair' if self.temporal else 'Spec'}\nCONSTANTS {self.constants}\n{kind} {' '.join(self.properties)}\n"


def orders(quotes='{"bid", "ask"}', prices="{1, 2}", sizes="{1}", sent=3, strict="TRUE", flatten="FALSE", fix="FALSE", venue="FALSE", limit=2, lower=0) -> str:
    return (f"Quotes = {quotes} Prices = {prices} Sizes = {sizes} MaxPos = {limit} LowerTo = {lower} MaxSent = {sent} StrictPull = {strict} "
            f"WithFlatten = {flatten} CountInFlight = {fix} VenueMayCancel = {venue}")


def journal(live="FALSE", ahead="FALSE", records=6, deaths=2, power="FALSE", fsync="FALSE", clock="TRUE") -> str:
    return (f"Live = {live} WriteAhead = {ahead} MaxRecords = {records} MaxDeaths = {deaths} PowerCuts = {power} Fsync = {fsync} ClockIds = {clock}")


LIFE = ("NoBreach", "Agree", "StopLeavesNothing")
BOOKS = ("ToldIsKept", "JournalIsMemory", "NeverCorrupt", "IdsAreUnique", "NoOrphans")
SHM = ("NoTornRead", "NothingUnreadIsOverwritten", "Bounded", "NoLoss", "ExactlyOnce")
LADDER = '{"bid", "bid2", "ask"}'
WATCH = "Timeout = 1 MaxTime = 6 MaxCmds = 1 MaxEpoch = 3 EpochInRearm = TRUE"

CLAIMS = [
    # ---- the code as it is
    Claim("orders-prices", "OrderFlow", orders(), LIFE),
    Claim("orders-sizes", "OrderFlow", orders(prices="{1}", sizes="{1, 2}"), LIFE),
    Claim("orders-both", "OrderFlow", orders(sizes="{1, 2}", sent=2), LIFE),
    Claim("orders-flatten", "OrderFlow", orders(flatten="TRUE"), LIFE + ("FlattenNeverFlips",)),
    Claim("orders-flatten-sizes", "OrderFlow", orders(quotes=LADDER, prices="{1}", sizes="{2}", sent=2, flatten="TRUE"), LIFE + ("FlattenNeverFlips",)),
    Claim("orders-flatten-goes-out", "OrderFlow", orders(prices="{1}", sent=2, flatten="TRUE"), ("FlattenGoesOut",), temporal=True),
    Claim("orders-ladder", "OrderFlow", orders(quotes=LADDER, prices="{1}"), LIFE),
    Claim("orders-kill-drains", "OrderFlow", orders(prices="{1}", sent=2), ("KilledDrains",), temporal=True),
    Claim("spsc-2", "SpscRing", "Cap = 2 W = 8 Items = 6 StoreBuffer = FALSE", ("NoRace", "Fifo", "Bounded")),
    Claim("spsc-4", "SpscRing", "Cap = 4 W = 8 Items = 9 StoreBuffer = FALSE", ("NoRace", "Fifo", "Bounded")),
    Claim("spsc-all-arrive", "SpscRing", "Cap = 2 W = 8 Items = 5 StoreBuffer = FALSE", ("AllArrive",), temporal=True),
    Claim("shm-8", "ShmRing", "Cap = 8 Lens = {1, 2, 3, 5} Items = 5 Crashes = 0", SHM),
    Claim("shm-crashes", "ShmRing", "Cap = 4 Lens = {1, 2, 3} Items = 4 Crashes = 2", SHM),
    Claim("journal", "Journal", journal(deaths=3), BOOKS),
    Claim("journal-power-fsync", "Journal", journal(deaths=3, power="TRUE", fsync="TRUE"), BOOKS),
    Claim("journal-comes-back", "Journal", journal(records=4), ("AlwaysBack",), temporal=True),
    Claim("watchdog", "Watchdog", WATCH, ("NoWarmNoQuotes", "LostMeansKilled", "RearmIsInformed")),
    Claim("live-ids", "Journal", journal(live="TRUE", records=2), ("IdsAreUnique",)),
    # ---- known gaps: these must stay refuted until the code changes. The limit and self-trade gaps are the default, count_in_flight off
    Claim("gap-limit-replace", "OrderFlow", orders(sizes="{1, 2}"), ("PositionLimit",), GAP, note="a fill crosses a replace"),
    Claim("gap-limit-ladder", "OrderFlow", orders(quotes=LADDER, prices="{1}", sizes="{2}"), ("PositionLimit",), GAP, note="the second order ignores the first, still in flight"),
    Claim("gap-self-trade", "OrderFlow", orders(), ("NoSelfTrades",), GAP, note="the check ignores orders in flight"),
    Claim("gap-venue-cancel", "OrderFlow", orders(venue="TRUE"), ("NoBreach",), GAP, note="trips the kill switch: fails safe"),
    Claim("gap-not-strict", "OrderFlow", orders(strict="FALSE"), ("StopLeavesNothing",), GAP, note="documented; the engine runs strict"),
    Claim("gap-power", "Journal", journal(power="TRUE"), ("ToldIsKept",), GAP, note="documented; --journal-fsync 1"),
    Claim("gap-live-orphans", "Journal", journal(live="TRUE", ahead="TRUE"), ("NoOrphans",), GAP, note="documented; needs a check against the venue"),
    # ---- fixes: the last one is a proposal, the others are in the code (count_in_flight is off by default)
    Claim("fix-count-in-flight", "OrderFlow", orders(sizes="{1, 2}", fix="TRUE"), LIFE + ("PositionLimit", "NoSelfTrades")),
    Claim("fix-count-in-flight-ladder", "OrderFlow", orders(quotes=LADDER, prices="{1, 2}", fix="TRUE", sent=2), LIFE + ("PositionLimit", "NoSelfTrades")),
    Claim("fix-count-in-flight-buys", "OrderFlow", orders(quotes='{"bid", "bid2"}', sizes="{2}", limit=4, fix="TRUE"), LIFE + ("PositionLimit",)),
    Claim("limit-lowered", "OrderFlow", orders(sizes="{1, 3}", sent=2, limit=3, lower=1, fix="TRUE"), LIFE + ("RestWithinLimit", "CanReduce")),
    Claim("limit-lowered-ladder", "OrderFlow", orders(quotes=LADDER, prices="{1}", limit=2, lower=1, fix="TRUE"), LIFE + ("RestWithinLimit", "CanReduce")),
    Claim("fix-write-ahead", "Journal", journal(live="TRUE", ahead="TRUE", records=5), BOOKS[:4]),
]

# The same with larger bounds, for `check.py --deep`: minutes, not seconds.
DEEP = [
    Claim("deep-orders", "OrderFlow", orders(sizes="{1, 2}"), LIFE),
    Claim("deep-orders-longer", "OrderFlow", orders(sent=4), LIFE),
    Claim("deep-fix", "OrderFlow", orders(sent=4, fix="TRUE"), LIFE + ("PositionLimit", "NoSelfTrades")),
    Claim("deep-fix-ladder", "OrderFlow", orders(quotes=LADDER, fix="TRUE"), LIFE + ("PositionLimit", "NoSelfTrades")),
    Claim("deep-limit-lowered", "OrderFlow", orders(sizes="{1, 2}", lower=1, fix="TRUE"), LIFE + ("RestWithinLimit", "CanReduce")),
    Claim("deep-spsc-8", "SpscRing", "Cap = 8 W = 16 Items = 20 StoreBuffer = FALSE", ("NoRace", "Fifo", "Bounded")),
    Claim("deep-shm", "ShmRing", "Cap = 8 Lens = {1, 2, 3, 5} Items = 6 Crashes = 2", SHM),
    Claim("deep-journal", "Journal", journal(records=8, deaths=3), BOOKS),
    Claim("deep-watchdog", "Watchdog", "Timeout = 2 MaxTime = 7 MaxCmds = 2 MaxEpoch = 3 EpochInRearm = TRUE", ("NoWarmNoQuotes", "LostMeansKilled", "RearmIsInformed")),
]

TRACE = ('SPECIFICATION TraceSpec\nCONSTANTS Quotes = {"bid", "ask"} Prices = {} Sizes = {} MaxPos = 2000 LowerTo = 0 MaxSent = 1000000 StrictPull = FALSE '
         "WithFlatten = TRUE CountInFlight = FALSE VenueMayCancel = FALSE IocFills <- JournalFills\nINVARIANTS NotExplained NoBreach\n")

PROOFS = ["OrderState.lean", "Ledger.lean", "Ring.lean", "Exposure.lean", "Contract.lean"]
