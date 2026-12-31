"""What the use cases need from the outside world."""
from dataclasses import dataclass, field
from typing import Protocol


@dataclass(frozen=True)
class Wanted:
    item: tuple  # (ticker, product key)
    id: str      # the shop's id, or the page address
    currency: str
    sku: str = ""


@dataclass
class Answer:
    offers: dict = field(default_factory=dict)  # {item: Offer}
    notes: list = field(default_factory=list)   # for people; never contains a secret or text from a shop


class PriceSource(Protocol):
    name: str
    retry_same_day: bool  # may an attempt that brought nothing be repeated the same day?

    def prices(self, wanted: list) -> Answer:
        """One polite pass. Stops at the first refusal and returns what it has."""


class History(Protocol):
    """Append-only: published daily figures and basket contents."""
    entries: list

    def append(self, records: list): ...


class Desk(Protocol):
    """Short-lived working data: single prices within their retention, streaks, and which shops asked to be left alone."""
    def erase_expired(self, now): ...
    def remember(self, source, item, now, offer): ...
    def prices(self, source, item) -> dict: ...
    def streaks(self, source) -> dict: ...
    def set_streak(self, source, item, streak): ...
    def tried(self, source): ...
    def mark_tried(self, source, day): ...
    def save(self): ...
