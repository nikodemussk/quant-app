"""The results of the tests on real data, as text."""
import collections
import random

from ..application.validation import rate

LETTERS = ("A", "B", "C", "D", "E")


def share(hits, n):
    return f"{hits}/{n} ({hits / n:.1%})" if n else "none"


def identities(results, failed):
    by_name, causes = collections.defaultdict(list), collections.defaultdict(collections.Counter)
    for ticker, rows in results.items():
        for c, why in rows:
            by_name[c.name].append((ticker, c, why))
            if why:
                causes[c.name][why] += 1
    out = []
    for name, rows in by_name.items():
        out.append(f"{name}: {share(sum(not why for _, _, why in rows), len(rows))}, {len({t for t, _, _ in rows})} companies")
        out += [f"    {n:>4}  {why}" for why, n in causes[name].most_common()]
    out.append("\nCompanies, all checks: misses/checks")
    out.append(", ".join(f"{t} {sum(bool(w) for _, w in rows)}/{len(rows)}" for t, rows in sorted(results.items())))
    out.append("\nLargest misses, one per company and check")
    seen = set()
    for t, c, why in sorted(((t, c, w) for rows in by_name.values() for t, c, w in rows if w), key=lambda x: -abs(x[1].gap / (abs(x[1].right) or 1))):
        if (t, c.name) not in seen:
            seen.add((t, c.name))
            out.append(f"  {t:<6}{c.end}  {c.name}: {c.left / 1e6:,.1f} against {c.right / 1e6:,.1f} m, {why}")
    return "\n".join(out[:140] + [f"\nnot read: {t}: {why}" for t, why in failed.items()])


def replay(listing, history):
    out = [f"{listing.name}, bankrupt on {listing.bankrupt}. What the tool says on the day of each report, from what was filed by then."]
    for form, a in history:
        m = a.measures
        z = f"{a.z.value:.2f} {a.z.zone}" if a.z else "-"
        out.append(f"\n{a.day} {form}  grade {a.grade.letter}  F {a.f.points}/{a.f.known}  Z {z}  "
                   f"M {'-' if a.m is None else format(a.m, '.2f')}  " + ", ".join(
            f"{n.replace('_', ' ')} {m[n]:+.1%}" for n in ("quarter_sales_growth", "inventory_growth", "quarter_margin_change") if m.get(n) is not None))
        out += [f"    {'+' if f.good else '-'} {f.text}" for f in a.findings]
    return "\n".join(out)


def rate_line(name, rows, test):
    r = rate(rows, test, random.Random(1).choices)
    return (f"{name:<28}{r.share:>7.1%} [{r.low:.1%}, {r.high:.1%}]  {r.hits}/{r.filings} filings;  ever: {r.companies_hit}/{r.companies} companies")


def alarms(readings, pattern, failure):
    healthy, failing = [r for r in readings if r.healthy], [r for r in readings if r.failing]
    out = [f"The pattern of {failure.name}: {', '.join(sorted(pattern))}"]
    for title, rows in (("Healthy filings", healthy), ("Filings within 24 months before a bankruptcy (hand-picked failures)", failing)):
        out += [f"\n{title}: {len(rows)}", "grades: " + ", ".join(f"{g or 'none'} {sum(r.letter == g for r in rows)}" for g in (*LETTERS, None))]
        out.append(rate_line("whole pattern", rows, lambda r: pattern <= r.warnings))
        out.append(rate_line("grade D or E", rows, lambda r: r.letter in ("D", "E")))
        out.append(rate_line("grade E", rows, lambda r: r.letter == "E"))
        for code in sorted({w for r in readings for w in r.warnings}):
            out.append(rate_line(code, rows, lambda r, code=code: code in r.warnings))
    shown = collections.Counter(r.listing.ticker for r in healthy if pattern <= r.warnings)
    out.append("\nhealthy companies with the whole pattern: " + (", ".join(f"{t} {n}" for t, n in shown.most_common()) or "none"))
    return "\n".join(out)
