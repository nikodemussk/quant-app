"""What the use cases need from the outside world."""
import datetime as dt
from dataclasses import dataclass
from typing import Protocol

from ..domain.facts import FactBook


class NoStatements(Exception):
    """The company or its figures cannot be read; the text says why, for the user."""


@dataclass(frozen=True)
class Listing:
    """A row of the table of companies."""
    ticker: str
    cik: int
    name: str
    group: str = ""
    bankrupt: dt.date | None = None  # day of its Chapter 11 filing


@dataclass(frozen=True)
class Profile:
    """What the SEC says about a company today."""
    name: str
    sic: int
    industry: str
    tickers: tuple
    former_names: tuple


class CompanyTable(Protocol):
    def listings(self) -> list:
        """All Listings"""

    def find(self, ticker: str) -> Listing:
        """Raises NoStatements if it is not in the table."""


class FilingArchive(Protocol):
    def profile(self, cik: int) -> Profile: ...

    def facts(self, cik: int) -> FactBook: ...
