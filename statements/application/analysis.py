"""Use cases: analyse one company, compare several, screen the table."""
import datetime as dt
from dataclasses import dataclass

from ..domain.findings import examine
from ..domain.grade import Grade, gaps, grade
from ..domain.kinds import FINANCIAL, kind_of
from ..domain.measures import View
from ..domain.scores import altman, beneish, piotroski
from ..domain.statement import Company
from .ports import Listing, NoStatements, Profile


@dataclass(frozen=True)
class Analysis:
    listing: Listing
    profile: Profile
    kind: str
    day: dt.date
    company: Company
    view: View | None
    measures: dict
    findings: list
    grade: Grade
    f: object
    z: object
    m: float | None

    @property
    def codes(self):
        return {x.code for x in self.findings if not x.good}


def judge(listing, profile, book, day, market_value=None):
    """The analysis from the facts in `book` alone. The caller has already cut the book at `day`."""
    kind, company = kind_of(profile.sic), Company(book)
    view = View.of(company)
    measures, findings = examine(view, kind, company.currency, market_value) if view else ({}, [])
    result = grade(view, kind, findings, gaps(view, kind, day, bool(company.quarters)))
    scored = view is not None and kind not in FINANCIAL
    return Analysis(listing, profile, kind, day, company, view, measures, findings, result,
                    piotroski(view.now, view.before, view.earlier) if scored else None,
                    altman(view.now, kind, market_value) if scored else None,
                    beneish(view.now, view.before)[0] if scored else None)


def analyse(archive, listing, day, market_value=None):
    return judge(listing, archive.profile(listing.cik), archive.facts(listing.cik).as_of(day), day, market_value)


def screen(archive, table, day):
    """([Analysis], [(listing, why not)]) over the whole table."""
    done, failed = [], []
    for listing in table.listings():
        try:
            done.append(analyse(archive, listing, day))
        except NoStatements as e:
            failed.append((listing, str(e)))
    return done, failed


def verify(archive, table):
    """[(listing, agrees, what the SEC says)]: the ticker belongs to the CIK today or, for a company that has gone, a name does."""
    out = []
    for listing in table.listings():
        p = archive.profile(listing.cik)
        names = " ".join((p.name,) + p.former_names).lower()
        by_name = listing.name.lower().split()[0].strip(",.'") in names
        agrees = listing.ticker in p.tickers or (not p.tickers and by_name)
        out.append((listing, agrees, f"{p.name}, tickers {', '.join(p.tickers) or 'none any more'}"))
    return out
