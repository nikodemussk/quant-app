"""Natural gas futures settlements from the US Energy Information Administration's history pages (1994 to 5 April 2024)."""
import datetime as dt
import html
import os
import re

from .noaa import download

PAGE = "https://www.eia.gov/dnav/ng/hist/rngc{position}D.htm"
WEEK = re.compile(r"(\d{4})\s+([A-Z][a-z]{2})-\s*(\d{1,2})\s+to\s")


def parse_daily(page):
    """{date: price}. Each row is a week, Monday to Friday, labelled with its Monday."""
    prices = {}
    for row in re.findall(r"<tr.*?</tr>", page, re.S | re.I):
        cells = [html.unescape(re.sub(r"<[^>]*>", "", c)).replace("\xa0", " ").strip() for c in re.findall(r"<td.*?</td>", row, re.S | re.I)]
        week = WEEK.match(cells[0]) if len(cells) == 6 else None
        if not week:
            continue
        monday = dt.datetime.strptime(" ".join(week.groups()), "%Y %b %d").date()
        for i, cell in enumerate(cells[1:]):
            if re.fullmatch(r"\d*\.?\d+", cell):
                prices[monday + dt.timedelta(i)] = float(cell)
    return prices


class EiaPrices:
    """Price archive port."""

    def __init__(self, folder):
        self._folder = folder

    def contract(self, position):
        path = download(PAGE.format(position=position), os.path.join(self._folder, f"rngc{position}D.htm"))
        with open(path, encoding="utf-8", errors="replace") as f:
            prices = parse_daily(f.read())
        if len(prices) < 1000:
            raise ValueError(f"{path}: only {len(prices)} prices found, the page has probably changed")
        return prices
