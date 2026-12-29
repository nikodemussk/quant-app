"""The overall grade. The rule was written down before it was applied to any company."""
from dataclasses import dataclass

from .findings import AREAS, FINANCIAL_AREAS
from .kinds import FINANCIAL

STALE_DAYS, STALE_DAYS_ANNUAL = 200, 460
NEEDED = ("revenue", "net_income", "assets", "total_equity")


@dataclass(frozen=True)
class Grade:
    letter: str | None      # None: too thin to grade
    areas: dict             # {area: "good", "fair" or "poor"}
    why: str


def gaps(view, kind, day, has_quarters):
    """What is missing for a grade, in words."""
    if view is None:
        return ["no twelve months of statements can be put together"]
    needed = NEEDED + (() if kind in FINANCIAL else ("operating_cash",))
    out = [f"{name.replace('_', ' ')} was not reported" for name in needed if view.now[name] is None]
    if view.before is None or view.before["revenue"] is None:
        out.append("there is no year-earlier period to compare with")
    age = (day - view.now.end).days
    if age > (STALE_DAYS if has_quarters else STALE_DAYS_ANNUAL):
        out.append(f"the newest statements are {age} days old")
    return out


def area_mark(findings, area):
    balance = sum(1 if f.good else -1 for f in findings if f.area == area)
    return "good" if balance > 0 else "poor" if balance < 0 else "fair"


def grade(view, kind, findings, missing):
    marks = {a: area_mark(findings, a) for a in (FINANCIAL_AREAS if kind in FINANCIAL else AREAS)}
    if missing:
        return Grade(None, marks, "too thin to grade: " + "; ".join(missing))
    score = sum({"good": 1, "poor": -1, "fair": 0}[m] for m in marks.values())
    counted = f"{sum(m == 'good' for m in marks.values())} good and {sum(m == 'poor' for m in marks.values())} poor of {len(marks)} areas"
    if kind in FINANCIAL:
        return Grade({2: "B", -2: "D"}.get(score, "C"), marks,
                     counted + "; financial companies are graded B, C or D only, because capital rules are not in this data")
    letter = "A" if score >= 4 else "B" if score >= 2 else "C" if score >= -1 else "D" if score >= -3 else "E"
    if letter < "D" and {"loss", "negative_fcf"} <= {f.code for f in findings}:
        return Grade("D", marks, counted + "; no better than D because it loses money and spends more cash than it takes in")
    return Grade(letter, marks, counted)
