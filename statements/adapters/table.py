"""The committed table of companies, and the user's additions."""
import csv
import datetime as dt
import json
import os

from ..application.ports import Listing, NoStatements

COMMITTED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "companies.csv")
LARGEST_FILE = 50_000_000


def read_table(path):
    with open(path, encoding="utf-8", newline="") as f:
        return [Listing(row["ticker"].strip().upper(), int(row["cik"]), row["name"].strip(), row.get("group") or "",
                        dt.date.fromisoformat(row["bankrupt"]) if row.get("bankrupt") else None) for row in csv.DictReader(f)]


def read_sec_file(path):
    """The SEC's own company_tickers.json, which the user downloads in a browser: www.sec.gov refuses programs without a contact address."""
    if os.path.getsize(path) > LARGEST_FILE:
        raise NoStatements(f"{path} is too large to be the SEC's ticker file")
    with open(path, encoding="utf-8") as f:
        rows = json.load(f)
    return [Listing(str(r["ticker"]).upper(), int(r["cik_str"]), str(r["title"])) for r in rows.values()]


class Table:
    """Company table port. The user's own companies.csv (same columns) comes first; the SEC's file is only used to find single companies."""

    def __init__(self, own=None, sec_file=None):
        mine = read_table(own) if own and os.path.exists(own) else []
        tickers = {x.ticker for x in mine}
        self._listings = mine + [x for x in read_table(COMMITTED) if x.ticker not in tickers]
        self._others = read_sec_file(sec_file) if sec_file else []

    def listings(self):
        return self._listings

    def find(self, ticker):
        found = next((x for x in self._listings + self._others if x.ticker == ticker.upper()), None)
        if not found:
            raise NoStatements(f"{ticker} is not in the table. Give its CIK with --cik, "
                               "add a row to data/statements/companies.csv, or pass the SEC's ticker file with --sec-file.")
        return found
