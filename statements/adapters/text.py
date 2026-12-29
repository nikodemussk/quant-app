"""Analyses as text for a person, and as plain data for JSON."""
from ..domain.findings import money
from ..domain.kinds import FINANCIAL, NOT_FOR_FINANCIALS, PROPERTY
from ..domain.lines import LINES
from ..domain.measures import common_size, gross_margin, free_cash_flow

PERCENT = ("growth", "margin", "return_on", "change", "accruals", "to_assets", "to_loans", "to_premiums", "to_deposits")
DAYS = ("days",)
MONEY = ("free_cash_flow", "net_interest_income")
NOT_ADVICE = "Not investment advice, and no statement about the share price. " \
             "Automatic reading of tagged data: check the filing before relying on a number."
STATEMENT_LINES = ("revenue", "cost_of_sales", "gross_profit", "sga", "operating_income", "interest", "pretax", "net_income",
                   "diluted_eps", "diluted_shares", "cash", "receivables", "inventory", "current_assets", "fixed_assets", "assets",
                   "payables", "current_liabilities", "debt", "liabilities", "total_equity", "operating_cash", "capital_spending",
                   "depreciation", "dividends", "buybacks")
FINANCIAL_LINES = ("revenue", "net_interest_income", "provisions", "premiums", "claims", "pretax", "net_income", "diluted_eps", "diluted_shares",
                   "cash", "loans", "deposits", "assets", "liabilities", "total_equity")
BESIDE = ("revenue_growth", "gross_margin", "operating_margin", "return_on_equity", "return_on_capital", "current_ratio", "interest_cover", "debt_to_profit",
          "free_cash_flow_margin", "days_of_inventory", "cash_conversion_days", "share_growth")


def show(name, value, currency="USD"):
    if value is None:
        return "not reported"
    if name in MONEY:
        return money(value, currency)
    if any(p in name for p in DAYS):
        return f"{value:.0f} days"
    if any(p in name for p in PERCENT):
        return f"{value:.2%}" if "to_loans" in name else f"{value:.1%}"
    return f"{value:.2f}"


def filings(facts, most=3):
    """The newest filings behind a finding."""
    seen = sorted({(f.filed, f.form) for f in facts}, reverse=True)
    more = f" and {len(seen) - most} more" if len(seen) > most else ""
    return ", ".join(f"{form} filed {filed}" for filed, form in seen[:most]) + more


def summary(a):
    """The plain-English part."""
    title = f"{a.listing.name} ({a.listing.ticker}, CIK {a.listing.cik}), {a.kind}: {a.profile.industry}"
    lines = [title, f"As known on {a.day}: " + (f"{a.view.now.label}, newest filing {newest_filing(a)}" if a.view else "no usable statements")]
    lines.append(f"\nGrade: {a.grade.letter or 'none'} ({a.grade.why})")
    lines.append("Areas: " + ", ".join(f"{area} {mark}" for area, mark in a.grade.areas.items()))
    for good, heading in ((True, "Strengths"), (False, "Warnings")):
        found = [f for f in a.findings if f.good is good]
        lines.append(f"\n{heading}" + ("" if found else ": none by the fixed rules"))
        lines += [f"- {f.text} [{filings(f.sources)}]" for f in found]
    lines += scores(a)
    return "\n".join(lines)


def newest_filing(a):
    facts = [f for name in LINES if a.view.now[name] for f in a.view.now[name].sources]
    return filings(facts, 1).split(" and ")[0]


def scores(a):
    if a.kind in FINANCIAL:
        note = NOT_FOR_FINANCIALS.format(kind=a.kind)
        return ["", note + (" For a property company, funds from operations is the usual measure; it is not tagged." if a.kind == PROPERTY else "")]
    if not a.view:
        return []
    failed = [name for name, ok in a.f.signals.items() if ok is False]
    unknown = [name for name, ok in a.f.signals.items() if ok is None]
    out = ["\nScores", f"- Piotroski F: {a.f.points} of {a.f.known} known signals" + (f"; not met: {', '.join(failed)}" if failed else "")
           + (f"; unknown: {', '.join(unknown)}" if unknown else "")]
    out.append(f"- Altman {a.z.variant}: {a.z.value:.2f}, {a.z.zone}" if a.z else "- Altman Z: not given, an input is missing")
    out.append(f"- Beneish M: {a.m:.2f} (flag above -1.78)" if a.m is not None else "- Beneish M: not given, an input is missing")
    return out


def table(statements, currency, financial):
    """Periods side by side, in millions."""
    names = FINANCIAL_LINES if financial else STATEMENT_LINES
    out = [f"{'millions ' + currency:<42}" + "".join(f"{s.end!s:>13}" for s in statements)]
    for name in names:
        values = [s.value(name) for s in statements]
        if any(v is not None for v in values):
            form = (lambda v: f"{v:,.2f}") if name == "diluted_eps" else (lambda v: f"{v / 1e6:,.0f}")
            out.append(f"{LINES[name].title if name in LINES else 'Debt, at least':<42}"
                       + "".join(f"{'-' if v is None else form(v):>13}" for v in values))
    if not financial:
        for title, calculate, form in (("Free cash flow", free_cash_flow, lambda v: f"{v / 1e6:,.0f}"),
                                       ("Gross margin", gross_margin, lambda v: f"{v:.1%}")):
            out.append(f"{title:<42}" + "".join(f"{'-' if calculate(s) is None else form(calculate(s)):>13}" for s in statements))
    return "\n".join(out)


def measures(a):
    return "\n".join(f"{name.replace('_', ' '):<28}{show(name, value, a.company.currency)}" for name, value in a.measures.items())


def report(a):
    parts = [summary(a)]
    if a.view:
        financial = a.kind in FINANCIAL
        parts.append("Measures, last twelve months\n" + measures(a))
        parts.append("Fiscal years\n" + table(a.company.years[-5:], a.company.currency, financial))
        if a.company.quarters:
            parts.append("Quarters (a fourth quarter is the year less nine months)\n" + table(a.company.quarters[-5:], a.company.currency, financial))
        sizes, before = common_size(a.view.now, financial), common_size(a.view.before, financial) if a.view.before else {}
        parts.append("Common size: share of revenue (flows) or of total assets (balances), now and a year before\n" + "\n".join(
            f"{LINES[n].title:<42}{v:>9.1%}{'-' if n not in before else format(before[n], '.1%'):>9}" for n, v in sizes.items()))
    return "\n\n".join(parts + [NOT_ADVICE])


def comparison(analyses):
    out = [f"{'':<26}" + "".join(f"{a.listing.ticker:>14}" for a in analyses)]
    rows = [("grade", [a.grade.letter or "none" for a in analyses]),
            ("twelve months to", [str(a.view.now.end) if a.view else "-" for a in analyses])]
    rows += [(n.replace("_", " "), ["-" if a.measures.get(n) is None else show(n, a.measures[n]) for a in analyses]) for n in BESIDE]
    rows += [("Piotroski F", [f"{a.f.points}/{a.f.known}" if a.f else "-" for a in analyses]),
             ("Altman", [f"{a.z.value:.2f} {a.z.zone}" if a.z else "-" for a in analyses])]
    rows += [("Beneish M", [f"{a.m:.2f}" if a.m is not None else "-" for a in analyses]), ("warnings", [str(len(a.codes)) for a in analyses])]
    out += [f"{name:<26}" + "".join(f"{v:>14}" for v in values) for name, values in rows]
    return "\n".join(out + ["", *(f"{a.listing.ticker}: {', '.join(sorted(a.codes)) or 'no warnings'}" for a in analyses), "", NOT_ADVICE])


def as_data(a):
    """For --json."""
    def source(f):
        return {"tag": f.tag, "end": str(f.end), "filed": str(f.filed), "form": f.form, "accession": f.accession}

    def item(i):
        return i and {"value": i.value, "how": i.how, "facts": [source(f) for f in i.sources]}

    def statement(s):
        return {"start": str(s.start), "end": str(s.end), "days": s.days, "lines": {n: item(s[n]) for n in (*LINES, "debt") if s[n]}}
    return {
        "ticker": a.listing.ticker, "cik": a.listing.cik, "name": a.listing.name, "kind": a.kind, "as_of": str(a.day), "currency": a.company.currency,
        "grade": a.grade.letter, "grade_reason": a.grade.why, "areas": a.grade.areas, "measures": a.measures,
        "scores": {"piotroski": a.f and {"points": a.f.points, "known": a.f.known, "signals": a.f.signals},
                   "altman": a.z and {"variant": a.z.variant, "value": a.z.value, "zone": a.z.zone}, "beneish": a.m},
        "findings": [{"area": f.area, "code": f.code, "good": f.good, "text": f.text,
                      "filings": sorted({f"{x.form} {x.filed} {x.accession}" for x in f.sources})}
                     for f in a.findings],
        "trailing": statement(a.view.now) if a.view else None,
        "years": [statement(s) for s in a.company.years], "quarters": [statement(s) for s in a.company.quarters], "note": NOT_ADVICE,
    }
