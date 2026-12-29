"""What the use cases need from the outside world."""
from typing import Protocol


class SeriesArchive(Protocol):
    def series(self, name: str) -> dict:
        """{date: value}, missing values left out"""
