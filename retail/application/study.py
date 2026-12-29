"""Use case: every question of the plan, answered once. See docs/RETAIL.md for the definitions, which were fixed before the first run."""
from dataclasses import dataclass

from ..domain import prices as p
from ..domain import trading
from ..domain.evidence import Slope, average, beyond, middle, share, slope, thirds
from . import panel

QUARTER_LAGS, MONTH_LAGS, YEAR_LAGS, TRADE_LAGS = 4, 12, 1, 6
PAIRS = {"Clths": "apparel", "Toys": "toys", "Hshld": "home", "Rtail": "general"}
QUESTIONS = 13
FIRST_MONTH = p.month(1963, 7)
TRAINING = (p.month(1990, 1), p.month(2012, 12))
TEST_START = p.month(2013, 1)
COVID = range(2020 * 4, 2022 * 4)


@dataclass(frozen=True)
class Finding:
    question: str
    claim: int      # the sign the owner's sentence needs
    slope: Slope
    unit: str
    careful: Slope  # the interval that survives as many tries as there are questions

    @property
    def verdict(self):
        return self.slope.verdict(self.claim)


def answer(question, claim, data, lags, unit, within=False):
    return Finding(question, claim, slope(data, lags, within=within), unit, slope(data, lags, 1 - 0.05 / QUESTIONS, within))


def margins(rows, signals):
    """Link 1. All effects in points of sales; causes in % or points."""
    ask = lambda text, claim, data: answer(text, claim, data, QUARTER_LAGS, "points per point")
    return [
        ask("1 shelf prices less general prices -> gross margin, same quarter", 1, panel.price_rows(rows, signals, "relative", "margin_change")),
        ask("2 shelf prices less import prices -> gross margin, same quarter", 1, panel.price_rows(rows, signals, "squeeze", "margin_change")),
        ask("3 excess inventory -> gross margin, next quarter", -1, [(r.period, r.excess, r.then(panel.NEXT, "margin_change")) for r in rows]),
        ask("4 excess inventory -> gross margin, a year on", -1, [(r.period, r.excess, r.then(panel.YEAR_ON, "margin_change")) for r in rows]),
        ask("5 excess inventory -> operating income, a year on", -1, [(r.period, r.excess, r.then(panel.YEAR_ON, "income_change")) for r in rows]),
        ask("6 gross margin -> operating income, same quarter", 1, [(r.period, r.margin_change, r.income_change) for r in rows]),
        ask("7 gross margin -> operating income, a year on", 1, [(r.period, r.margin_change, r.then(panel.YEAR_ON, "income_change")) for r in rows]),
    ]


def margins_checked(rows, signals):
    """The same questions on other cuts of the data; no verdicts."""
    first_half = {r.period for r in rows if r.period < 2018 * 4}
    cuts = {"without 2020 and 2021": [r for r in rows if r.period not in COVID], "to 2017": [r for r in rows if r.period in first_half],
            "from 2018": [r for r in rows if r.period not in first_half]}
    out = {name: margins(cut, signals) for name, cut in cuts.items()}
    out["compared within the same quarter only"] = [
        answer(text, claim, data, QUARTER_LAGS, "points per point", within=True) for text, claim, data in (
            ("1 within", 1, panel.price_rows(rows, signals, "relative", "margin_change")),
            ("3 within", -1, [(r.period, r.excess, r.then(panel.NEXT, "margin_change")) for r in rows]),
            ("4 within", -1, [(r.period, r.excess, r.then(panel.YEAR_ON, "margin_change")) for r in rows]),
            ("5 within", -1, [(r.period, r.excess, r.then(panel.YEAR_ON, "income_change")) for r in rows]))]
    return out


def plain_terms(rows):
    """How often the direction is right, and the counter-cases: shares of company quarters."""
    fell = lambda x: x < 0
    out = {}
    for name, days, what in (("gross margin fell next quarter", panel.NEXT, "margin_change"), ("gross margin fell a year on", panel.YEAR_ON, "margin_change"),
                             ("operating income fell a year on", panel.YEAR_ON, "income_change")):
        groups = thirds([(r.period, r.excess, r.then(days, what)) for r in rows])
        out[name] = [share(g, fell) for g in groups]
    excess = sorted((r for r in rows if r.excess is not None), key=lambda r: r.excess)
    n = len(excess)
    out["excess inventory, mean of the third"] = [sum(r.excess for r in excess[n * k // 3:n * (k + 1) // 3]) / (n // 3) for k in range(3)]
    cuts = [r for r in rows if r.margin_change is not None and r.margin_change <= -1 and r.income_change is not None]
    out["quarters with gross margin down a point or more"] = len(cuts)
    out["of these: sales rose"] = share(cuts, lambda r: r.quarter.sales_growth > 0)
    out["of these: gross profit in dollars rose"] = share(cuts, lambda r: r.quarter.now.gross > r.quarter.before.gross)
    out["of these: operating income in dollars rose"] = share(cuts, lambda r: r.quarter.now.income > r.quarter.before.income)
    out["of these: sales and operating income both rose"] = share(
        cuts, lambda r: r.quarter.sales_growth > 0 and r.quarter.now.income > r.quarter.before.income)
    return out


def failures(rows, filing_archive):
    """Share of company quarters followed by a bankruptcy report within a year of the filing, by third of excess inventory and of margin change."""
    dates = {r.company: [d for form, d in filing_archive.profile(r.company.cik)["filings"] if form == "bankruptcy"] for r in rows}

    def failed(r):
        start, end = r.quarter.filed.isoformat(), r.quarter.filed.replace(year=r.quarter.filed.year + 1, day=min(r.quarter.filed.day, 28)).isoformat()
        return 100.0 if any(start <= d <= end for d in dates[r.company]) else 0.0
    return {"by excess inventory, low to high": [sum(g) / len(g) for g in thirds([(r.period, r.excess, failed(r)) for r in rows])],
            "by margin change, worst to best": [sum(g) / len(g) for g in thirds([(r.period, r.margin_change, failed(r)) for r in rows])]}


def industry_signals(price_archive):
    """{signal: {industry: {month: value}}}; a negative value means more discounting than usual."""
    out = {s: {} for s in trading.SIGNALS}
    for industry, group in PAIRS.items():
        measures = panel.shelf_signals(price_archive, group)
        out["relative price"][industry] = p.unusual(measures["relative"])
        out["deeper discounts"][industry] = p.change(measures["relative"], 3)
        out["squeeze"][industry] = p.unusual(measures["squeeze"])
    return out


def excess_returns(return_archive):
    market = return_archive.market()
    return {i: {m: r - market[m] for m, r in series.items() if m in market} for i, series in return_archive.industries(tuple(PAIRS)).items()}


def return_rows(signals, excess, first_lag, last_lag, first=FIRST_MONTH, last=10**9):
    """(month, signal, sum of the industry's returns less the market's over the months first_lag..last_lag after the month of the prices)."""
    out = []
    for i, series in signals.items():
        for m, v in series.items():
            window = [excess[i].get(m + k) for k in range(first_lag, last_lag + 1)]
            if first <= m + min(first_lag, 0) and m + max(last_lag, 0) <= last and None not in window:
                out.append((m, v, sum(window)))
    return out


def share_prices(signals, excess):
    """Link 2 for industries. The first month that can be earned is two months after the month of the prices."""
    relative = signals["relative price"]
    ask = lambda text, a, b: answer(text, 1, return_rows(relative, excess, a, b), MONTH_LAGS, "% per point")
    return [ask("8 shelf prices -> next month's return less the market", trading.DELAY, trading.DELAY),
            ask("9 shelf prices -> next three months' return less the market", trading.DELAY, trading.DELAY + 2),
            ask("10 shelf prices -> return less the market over the year that had already passed", -11, 0)]


def share_prices_checked(signals, excess):
    relative = signals["relative price"]
    out = {i: slope(return_rows({i: relative[i]}, excess, 2, 4), MONTH_LAGS) for i in relative}
    out["all, months up to 2012"] = slope(return_rows(relative, excess, 2, 4, last=TRAINING[1]), MONTH_LAGS)
    out["all, months from 2013"] = slope(return_rows(relative, excess, 2, 4, first=TEST_START), MONTH_LAGS)
    for a, b in ((-23, -12), (-11, -6), (-5, -3), (-2, 0), (1, 1), (2, 4), (5, 13)):
        out[f"months {a} to {b} from the month of the prices"] = slope(return_rows(relative, excess, a, b), MONTH_LAGS)
    return out


def market_values(filing_archive, companies, tags, vanished="bankrupt lost"):
    """Link 2 for companies, with yearly market values. Rows and findings."""
    rows = panel.value_rows(filing_archive, companies, tags, vanished)
    ask = lambda text, claim, data: answer(text, claim, data, YEAR_LAGS, "% per point")
    return rows, [ask("11 excess inventory -> market value over the next year", -1, [(r[0], r[1], r[4]) for r in rows]),
                  ask("12 gross margin -> market value over the next year", 1, [(r[0], r[2], r[4]) for r in rows]),
                  ask("13 gross margin during the year -> market value over that same year", 1, [(r[0], r[3], r[4]) for r in rows])]


def trade(rule, signals, excess, first, last, cost_multiple=1.0):
    months = trading.run(rule, signals[rule.signal], excess, first, last, cost_multiple)
    return months, average([(m, r.net * 12) for m, r in months.items()], TRADE_LAGS)


def sharpe(months):
    net = [r.net for r in months.values()]
    mean = sum(net) / len(net)
    risk = (sum((x - mean) ** 2 for x in net) / len(net)) ** 0.5
    return mean / risk * 12 ** 0.5 if risk else 0.0


def choose(signals, excess):
    """The rule with the best return for its risk in the training years, and all scores."""
    scores = {rule: trade(rule, signals, excess, *TRAINING) for rule in trading.CANDIDATES}
    return max(scores, key=lambda rule: sharpe(scores[rule][0])), scores


def last_month(excess):
    return min(max(series) for series in excess.values())


def afterwards(rows, value_rows, excess):
    """Looked at only after the results of the plan were seen, to understand them. No verdicts."""
    nexts = [(r.period, r.excess, r.then(panel.NEXT, "margin_change"), r.margin_change) for r in rows]
    income = [(r.period, r.excess, r.then(panel.NEXT, "income_change")) for r in rows]
    mean = lambda g: sum(g) / len(g)
    always = average([(m, sum(s[m] for s in excess.values()) / len(excess) * 12) for m in range(TEST_START, last_month(excess) + 1)], TRADE_LAGS)
    slopes = {"excess inventory -> gross margin next quarter, beyond the margin change already reported": slope(beyond(nexts), QUARTER_LAGS),
              "excess inventory -> operating income next quarter": slope(income, QUARTER_LAGS),
              "always holding the four industries less the market, 2013 on, before costs, % a year": always}
    groups = {"excess inventory: mean change of gross margin next quarter": [mean(g) for g in thirds([r[:3] for r in nexts])],
              "excess inventory: mean change of operating income next quarter": [mean(g) for g in thirds(income)],
              "margin change of the year: median market value change less the list's, same year":
                  [middle(g) for g in thirds([(r[0], r[3], r[4]) for r in value_rows])],
              "margin change of the year: share of companies that fell behind the list, same year":
                  [share(g, lambda x: x < 0) for g in thirds([(r[0], r[3], r[4]) for r in value_rows])],
              "excess inventory: median market value change less the list's, next year":
                  [middle(g) for g in thirds([(r[0], r[1], r[4]) for r in value_rows])]}
    return slopes, groups
