"""What the use cases need from the outside world. A month is year * 12 + number - 1."""
from typing import Protocol


class PriceArchive(Protocol):
    def index(self, name: str) -> dict:
        """{month: level} of a price index, not seasonally adjusted"""


class ReturnArchive(Protocol):
    def industries(self, names: tuple) -> dict:
        """{industry: {month: value-weighted return in %}}"""

    def market(self) -> dict:
        """{month: return of the whole market in %}"""


class FilingArchive(Protocol):
    def inventories(self, tag: str, moment: str) -> dict:
        """{company number: USD} reported by all companies for one calendar quarter end"""

    def profile(self, cik: int) -> dict:
        """name, industry code, and the dates of the filings that tell how a company ended"""

    def facts(self, cik: int) -> dict:
        """{line name: [Fact]}"""
