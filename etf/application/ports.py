"""What the study needs from the outside world."""
from dataclasses import dataclass, field
from typing import Protocol


@dataclass(frozen=True)
class DayOfTrading:
    net: float            # USD, after every cost
    at_mid: float         # the same trades at the mid: the move that was caught
    spread: float         # paid for crossing
    fees: float
    round_trips: int
    attempts: int
    shares: int
    forced: int


@dataclass(frozen=True)
class Resting:
    """Executions of other people's resting orders at the touch."""
    shares: int
    worth: float          # USD against the mid 10 s later, before the rebate


@dataclass(frozen=True)
class Quotes:
    listed: str
    spread_ticks: float
    spread_bps: float
    size: float
    price: float


@dataclass
class DayResults:
    trading: dict = field(default_factory=dict)      # (Pair, Setting, latency in us) -> DayOfTrading
    prediction: dict = field(default_factory=dict)   # (leader, follower, horizon in ms) -> Sums
    resting: dict = field(default_factory=dict)      # (Pair, Pull or None for all) -> Resting
    quotes: dict = field(default_factory=dict)       # symbol -> Quotes


class Recordings(Protocol):
    def days(self) -> list:
        """The days available, YYYYMMDD, oldest first"""

    def results(self, day: str) -> DayResults:
        """Every setting run on this day"""
