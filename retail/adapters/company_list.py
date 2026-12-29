"""The fixed list of companies: public company numbers, names and industry codes, no figures."""
import csv
import os

from ..domain.companies import Company

FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "companies.csv")


def read(path=FILE):
    with open(path, encoding="utf-8", newline="") as f:
        return [Company(int(r["cik"]), r["name"], int(r["industry"]), r["group"], int(r["joined"])) for r in csv.DictReader(f)]


def write(companies, path=FILE):
    with open(path, "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(("cik", "name", "industry", "group", "joined"))
        w.writerows((c.cik, c.name, c.industry, c.group, c.joined) for c in companies)
