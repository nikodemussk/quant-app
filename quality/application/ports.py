"""What the use cases need from the outside world."""
from typing import Protocol


class SortArchive(Protocol):
    def table(self, name: str) -> dict:
        """{portfolio: {(year, month): return}}"""

    def factors(self) -> dict:
        """{factor: {(year, month): return}}, with "Mkt-RF" and "RF" """


class FrameArchive(Protocol):
    def frame(self, tag: str, period: str, unit: str = "USD", taxonomy: str = "us-gaap") -> dict:
        """{company: (value, end date, accession number)} as last reported"""


class CompanyArchive(Protocol):
    def company(self, cik: int) -> dict:
        """Industry, names, and the filings that tell whether and why a company left; None if unknown"""
