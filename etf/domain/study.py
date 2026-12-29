"""What is studied: the pairs, the settings, the days. Fixed in docs/ETF.md before any result."""
from dataclasses import dataclass

LISTED_ON_NASDAQ = {"QQQ", "SQQQ"}            # Tape C; every other fund here is listed on NYSE Arca, Tape B
REBATE = {"B": 0.0018, "C": 0.0013}           # USD a share, as in the market maker's frozen settings

LATENCIES_US = (50, 200, 1_000, 50_000)
HEADLINE_US = 50
HORIZONS_MS = (10, 100, 1_000, 10_000)

LAST_EARLY_DAY = "20200130"                   # settings are chosen on days up to here and tested on the later ones
MIN_ROUND_TRIPS, MIN_DAYS = 40, 4             # a setting that hardly trades cannot be chosen


@dataclass(frozen=True, order=True)
class Pair:
    leader: str
    follower: str
    beta: float = 0.0                         # 0 = estimated from the same day's past

    @property
    def name(self):
        return f"{self.leader}, {self.follower}"


PAIRS = (Pair("QQQ", "SQQQ", -3.0), Pair("QQQ", "XLK"), Pair("QQQ", "IWM"), Pair("EEM", "FXI"), Pair("EEM", "EWZ"), Pair("EEM", "EFA"),
         Pair("GLD", "GDX"))


@dataclass(frozen=True, order=True)
class Setting:
    window_ms: int
    margin: int
    hold_s: int
    form: str                                 # "single" = follower only, "pair" = hedged with the leader

    def __str__(self):
        return f"{self.window_ms / 1000:g} s, {self.margin}x, {self.hold_s} s, {self.form}"


SETTINGS = tuple(Setting(w, m, h, f) for w in (100, 1_000, 10_000) for m in (1, 2) for h in (10, 60) for f in ("single", "pair"))


@dataclass(frozen=True, order=True)
class Pull:
    """Take a resting quote away when the gap over the window speaks against it by this many ticks."""
    window_ms: int
    ticks: float


PULLS = tuple(Pull(w, k) for w in (100, 1_000) for k in (0.5, 1.0))


def rebate(symbol):
    return REBATE["C" if symbol in LISTED_ON_NASDAQ else "B"]


def early(day):
    return day <= LAST_EARLY_DAY
