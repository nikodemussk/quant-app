"""What the use cases need from the outside world."""
from typing import Protocol


class RateArchive(Protocol):
    def series(self, name) -> dict:
        """{date: yearly rate as a fraction} of one published series; days without a value are left out"""
