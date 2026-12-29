"""The use cases' answers as lines of text."""
from ..domain.evidence import best_of_worthless, detectable, weigh_months, weigh_years
from ..domain.holding import Costs
from ..domain.ranking import COMBINED, RULES, fifths
from ..domain.returns import ASSUMPTIONS, CENTRAL, DROPPED, HARSH_LONG, HARSH_SHORT
from ..domain.sorts import CANDIDATES, FORMS, SortCosts, break_even_side
from . import companies, history, known_prices

NO_COSTS = SortCosts(0.0, 0.0, 0.0)
LONG_SHORT, LONG_ONLY = FORMS
DEAR = 0.012  # a year: the published ceiling for yearly rebalanced rules


def line(name, e):
    return (f"{name:<44}{e.yearly:7.2%} a year [{e.low:7.2%}, {e.high:7.2%}]  volatility {e.volatility:6.2%}  "
            f"Sharpe {e.sharpe:5.2f}  worst fall {e.worst_fall:5.1%}")


# Test 1

def history_choose(months):
    out = []
    for form in FORMS:
        chosen, found = history.choose(months, form)
        out.append(f"{form}, {len(found[chosen])} training months")
        for rule, series in found.items():
            wide = weigh_months(series, tries=len(CANDIDATES) * len(FORMS))
            out.append(line(rule.name, weigh_months(series)) + f"  for 14 tries [{wide.low:.2%}, {wide.high:.2%}]" + ("  <- chosen" if rule == chosen else ""))
    out.append(f"best Sharpe expected from 7 independent worthless rules: {best_of_worthless(7, len(found[chosen]) / 12):.2f}")
    return out


def history_test(months):
    test, out = history.within(months, history.TEST), []
    for form in FORMS:
        chosen, _ = history.choose(months, form)
        legs = 2 if form == LONG_SHORT else 1
        net = history.results(test, chosen, form)
        gross = weigh_months(history.results(test, chosen, form, NO_COSTS)).yearly
        verdict = weigh_months(net, tries=history.TESTS)
        rest, beta = history.market_part(test, net)
        out += [f"== {form}: {chosen.name}, {len(test)} test months, interval for {history.TESTS} tries ==", line(chosen.name, verdict),
                f"verdict: {verdict.verdict}; plain 95% [{weigh_months(net).low:.2%}, {weigh_months(net).high:.2%}]",
                f"before costs {gross:.2%}; nothing left at {break_even_side(gross, chosen, legs, SortCosts()):.2%} per dollar traded (assumed 0.10%); "
                f"at {DEAR:.1%} a year of costs per leg pair {gross - DEAR - (SortCosts().borrow if legs == 2 else 0):.2%}",
                f"market beta {beta:+.2f}; left after the market's part {rest:.2%} a year",
                "others, plain 95%, no verdict"]
        for rule in CANDIDATES:
            series = history.results(test, rule, form)
            rest, beta = history.market_part(test, series)
            out.append(line("  " + rule.name, weigh_months(series)) + f"  beta {beta:+.2f}, rest {rest:.2%}")
    out.append(line("market less bills", weigh_months([row["excess"] for _, row in test])))
    return out


# Test 2

def well_known(panel):
    rows = known_prices.compare(panel)
    gaps = sorted(abs(ours - web) for _, _, ours, web in rows)
    return (["company       formed    ours     web"] + [f"{name:<13} {year}  {ours:7.1%} {web:7.1%}" for name, year, ours, web in rows]
            + [f"median absolute gap {(gaps[3] + gaps[4]) / 2:.1%}, largest {gaps[-1]:.1%}"])


def check(years, market, frames):
    out = ["formed  companies  weighted by size  plain mean  market"]
    rows = companies.against_market(years, market)
    out += [f"{y}    {n:>5}    {big:8.1%}         {mean:8.1%}   {m:7.1%}" for y, n, big, mean, m in rows]
    _, alike, _, gap = companies.summary([(big, m) for _, _, big, _, m in rows])
    out.append(f"weighted by size against the market: correlation {alike:.3f}, mean gap {gap:+.2%} a year")
    n, alike, median, gap = companies.summary(companies.against_buybacks(years, frames))
    out.append(f"against prices paid for own shares: {n} pairs, correlation {alike:.3f}, median absolute gap {median:.1%}, mean gap {gap:+.1%}")
    out.append("companies without a return, by reason")
    for year in years:
        reasons = [o for o in year.outcomes.values() if isinstance(o, str)]
        out.append(f"{year.formed}: {len(year.outcomes)} companies; " + ", ".join(f"{r} {reasons.count(r)}" for r in sorted(set(reasons))))
    return out


def series(results, field):
    return [getattr(r, field) for r in results.values()]


def judge(years, rule, field):
    """(evidence under the central assumption for all tries, verdict): supported only if both harsh means stay above zero too."""
    evidence = weigh_years(series(companies.run(years, rule), field), tries=companies.TRIES)
    harsh = [weigh_years(series(companies.run(years, rule, a), field)).yearly for a in (HARSH_LONG, HARSH_SHORT)]
    solid = evidence.verdict != "supported" or min(harsh) > 0
    return evidence, evidence.verdict if solid else "not settled (depends on what vanished companies earned)"


def company_test(years, market):
    out = [f"{len(years)} yearly results; {companies.TRIES} tries, so the verdict uses 99.5% intervals"]
    for field, title in (("spread", "best against worst fifth"), ("over_all", "best fifth over all companies")):
        out.append(f"\n== {title}, after costs ==")
        for rule in RULES:
            evidence, verdict = judge(years, rule, field)
            results = companies.run(years, rule)
            plain = weigh_years(series(results, field))
            out.append(line(rule.name, evidence) + f"  plain 95% [{plain.low:.2%}, {plain.high:.2%}]  verdict: {verdict}")
            excess = {y: market[y][1] for y in results}
            out.append(f"    market beta {companies.beta(series(results, field), {y: (0, e) for y, e in excess.items()}):+.2f}; traded per dollar of a leg "
                       f"{sum(series(results, 'traded')) / len(results):.0%} a year; true edge needed to be found (80%): "
                       f"{detectable(evidence.volatility, len(results), companies.TRIES):.1%}")
            out.append("    " + "; ".join(f"{a.name} {weigh_years(series(companies.run(years, rule, a), field)).yearly:.2%}" for a in ASSUMPTIONS)
                       + f"; costs doubled {weigh_years(series(companies.run(years, rule, CENTRAL, Costs(0.003, 0.01)), field)).yearly:.2%}")
    out.append("\nbest fifth, after costs, against the market (no verdict: our returns are rough and the market's are not)")
    for rule in RULES:
        long = companies.run(years, rule)
        out.append(line(rule.name, weigh_years([r.long - market[y][0] for y, r in long.items()])))
    out.append("\nyear by year, best against worst fifth\n" + " " * 21 + " ".join(f"{y.formed:>7}" for y in years))
    for rule in RULES:
        out.append(f"{rule.name:<21}" + " ".join(f"{v:7.1%}" for v in series(companies.run(years, rule), "spread")))
    return out


def portfolio(panel, years, formed, today):
    evidence, verdict = judge(years, COMBINED, "over_all")
    known = {c: k for c, k in panel.eligible(formed).items() if panel.listed_now(c)}
    scores = COMBINED.scores(known)
    best, _ = fifths(scores)
    head = ("SUPPORTED by its test" if verdict == "supported" else f"NOT SUPPORTED by its test (verdict: {verdict}); do not trade it")
    out = [f"{head}: best fifth over all companies {evidence.yearly:+.2%} a year after costs [{evidence.low:.2%}, {evidence.high:.2%}], {evidence.count} years",
           f"Paper portfolio of the combined rank, {today}. Statements of {formed - 1}, chosen as of 30 June {formed}, held to June {formed + 1}. No order is placed.",
           f"{len(best)} of {len(scores)} companies, each {1 / len(best):.2%}", "  weight  score  ticker  name"]
    for c in best:
        found = panel.describe(c)
        out.append(f"  {1 / len(best):.2%}  {scores[c]:.3f}  {(found['tickers'] or ['-'])[0]:<7} {found['name']}")
    return out
