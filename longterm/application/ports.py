"""What the use cases need from the outside world."""
from typing import Protocol


class WeatherArchive(Protocol):
    def demand(self) -> dict:
        """{date: national degree days}"""


class PriceArchive(Protocol):
    def contract(self, position: int) -> dict:
        """{date: settlement price} of the contract at this position of the curve (1 = next to expire)"""
