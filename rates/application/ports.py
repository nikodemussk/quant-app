"""What the use cases need from the outside world."""
from typing import Protocol


class CurveArchive(Protocol):
    def curves(self) -> dict:
        """{date: Curve} for the days on which the curve reaches 30 years"""


class RateArchive(Protocol):
    def funds_rate(self) -> dict:
        """{date: effective federal funds rate as a fraction}, every calendar day"""

    def par_yields(self, years: int) -> dict:
        """{date: constant-maturity par yield as a fraction}, from a source other than the fitted curve"""
