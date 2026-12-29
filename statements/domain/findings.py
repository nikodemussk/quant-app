"""Warnings and strengths: what stands out, with its numbers and the filings they come from. The limits were fixed before any company was looked at."""
from dataclasses import dataclass

from .kinds import FINANCIAL, MANUFACTURER, RETAILER
from .lines import PAID_INTEREST
from .measures import before_depreciation, financial, free_cash_flow, general, gross_margin, growth, operating_profit
from .scores import altman, beneish, piotroski

GROWTH, PROFIT, CASH, BALANCE, QUALITY = "growth", "profit", "cash", "balance sheet", "quality"
AREAS = (GROWTH, PROFIT, CASH, BALANCE, QUALITY)
FINANCIAL_AREAS = (PROFIT, BALANCE)


@dataclass(frozen=True)
class Finding:
    area: str
    code: str
    good: bool
    text: str
    sources: tuple  # facts


def money(value, currency="USD"):
    size = abs(value)
    for unit, name in ((1e9, "bn"), (1e6, "m")):
        if size >= unit:
            return f"{value / unit:,.2f}{name} {currency}" if size < 1e10 else f"{value / unit:,.1f}{name} {currency}"
    return f"{value:,.0f} {currency}"


def percent(value):
    return f"{value:.1%}"


def points(value):
    return f"{abs(value) * 100:.1f} points"


class Collector:
    """Gathers findings; a rule whose measure is None says nothing."""

    def __init__(self, currency):
        self.found, self._currency = [], currency

    def add(self, area, code, good, text, *items):
        facts = {f for i in items if i for f in i.sources}
        self.found.append(Finding(area, code, good, text, tuple(sorted(facts, key=lambda f: (f.filed, f.end, f.tag)))))

    def money(self, value):
        return money(value, self._currency)


def lines_of(statement, *names):
    return [statement[n] for n in names] if statement else []


def comparison(view, *names):
    return lines_of(view.now, *names) + lines_of(view.before, *names)


def longer(now, before):
    return "" if before is None or abs(now.days - before.days) < 5 else f", measured per day because the periods have {now.days} and {before.days} days"


def about_growth(view, m, kind, out):
    change = m["revenue_growth"]
    if change is not None and abs(change) > 0.05:
        out.add(GROWTH, "sales_rising" if change > 0 else "sales_falling", change > 0,
                f"Sales {'rose' if change > 0 else 'fell'} {percent(abs(change))} in a year, "
                f"to {out.money(view.now.value('revenue'))}{longer(view.now, view.before)}.",
                *comparison(view, "revenue"))
    about_inventory(view, m, kind, out)
    about_receivables(view, m, out)


def about_inventory(view, m, kind, out):
    """Goods piling up while each sale already earns less: price cuts are under way, and more are likely."""
    stock, sales, margin = m["inventory_growth"], m["quarter_sales_growth"], m["quarter_margin_change"]
    if kind not in (RETAILER, MANUFACTURER) or None in (stock, sales, margin) or not view.quarter.value("assets"):
        return
    if view.quarter.value("inventory") / view.quarter.value("assets") >= 0.05 and stock - sales >= 0.05 and margin <= -0.005:
        q, p = view.quarter, view.quarter_before
        out.add(GROWTH, "discounting_ahead", False,
                f"Discounting ahead: inventory changed by {stock:+.1%} in a year against {sales:+.1%} for the latest quarter's sales, while gross margin "
                f"fell from {percent(gross_margin(p))} to {percent(gross_margin(q))}.",
                *(s[n] for s in (q, p) for n in ("inventory", "revenue", "gross_profit")))


def about_receivables(view, m, out):
    from_customers = view.now.value("receivables")
    change = growth(view.now, view.before, "receivables") if view.before else None
    if None in (change, m["revenue_growth"]) or not view.now.value("assets"):
        return
    if from_customers / view.now.value("assets") >= 0.05 and change - m["revenue_growth"] > 0.10:
        out.add(GROWTH, "receivables_ahead", False, f"Customers owe {percent(change)} more than a year ago, while sales "
                f"changed by {m['revenue_growth']:+.1%}: sales may be booked on easier terms, or collected more slowly.",
                *comparison(view, "receivables", "revenue"))


def about_profit(view, m, out):
    profit = view.now.value("net_income")
    if profit is not None and profit < 0:
        out.add(PROFIT, "loss", False, f"It lost {out.money(-profit)} in the last twelve months.", view.now["net_income"])
    if m["return_on_capital"] is not None and m["return_on_capital"] > 0.15:
        out.add(PROFIT, "high_return_on_capital", True, f"It earns {percent(m['return_on_capital'])} after tax on the capital put into it.",
                *lines_of(view.now, *operating_profit(view.now)[1], "tax", "pretax"), *comparison(view, "debt", "total_equity"))
    change = m["gross_margin_change"]
    if change is not None and abs(change) >= 0.01:
        out.add(PROFIT, "margin_rising" if change > 0 else "margin_falling", change > 0,
                f"Gross margin {'rose' if change > 0 else 'fell'} by {points(change)} in a year, to {percent(m['gross_margin'])}.",
                *comparison(view, "gross_profit", "revenue"))


def about_cash(view, m, out):
    now, fcf = view.now, m["free_cash_flow"]
    cash_in, profit = now.value("operating_cash"), now.value("net_income")
    if cash_in is not None and cash_in < 0:
        out.add(CASH, "cash_burn", False, f"Running the business used up {out.money(-cash_in)} of cash in twelve months.", now["operating_cash"])
    elif None not in (cash_in, profit) and cash_in > profit > 0:
        out.add(CASH, "cash_backs_profit", True, f"Profit is backed by cash: {out.money(cash_in)} came in "
                f"from operations against {out.money(profit)} of profit.",
                now["operating_cash"], now["net_income"])
    if fcf is None:
        return
    used = lines_of(now, "operating_cash", "capital_spending")
    if fcf < 0:
        out.add(CASH, "negative_fcf", False, f"After capital spending it was {out.money(-fcf)} short in twelve months.", *used)
        if now.value("cash") is not None and now.value("cash") < -fcf:
            out.add(CASH, "short_runway", False, f"Its cash of {out.money(now.value('cash'))} covers "
                    f"{now.value('cash') / -fcf * 12:.0f} months of that shortfall.",
                    now["cash"], *used)
    elif m["free_cash_flow_margin"] is not None and m["free_cash_flow_margin"] > 0.10:
        out.add(CASH, "high_free_cash_flow", True, f"{percent(m['free_cash_flow_margin'])} of sales is left as free cash flow.", *used, now["revenue"])


def about_debt(view, m, out):
    now, cover, debt = view.now, m["interest_cover"], view.now.value("debt")
    profit, used = operating_profit(now)
    if cover is not None and now.value("interest") > 0 and (cover < 1.5 or cover > 8):
        paid = " paid" if any(f.tag in PAID_INTEREST for f in now["interest"].sources) else ""
        text = f"Operating profit is {cover:.1f} times interest{paid}." if profit > 0 else (
            f"There is no operating profit to pay {out.money(now.value('interest'))} of interest{paid}.")
        out.add(BALANCE, "well_covered" if cover > 8 else "thin_cover", cover > 8, text, now["interest"], *lines_of(now, *used))
    earned = before_depreciation(now)
    if debt and earned is not None and (earned <= 0 or debt / earned > 4):
        text = (f"Debt of at least {out.money(debt)} is " + (f"{debt / earned:.1f} times operating profit before depreciation." if earned > 0
                                                             else "not backed by any operating profit before depreciation."))
        out.add(BALANCE, "heavy_debt", False, text, now["debt"], now["depreciation"], *lines_of(now, *used))
    liquid = None if now.value("cash") is None else now.value("cash") + (now.value("short_investments") or 0)
    if None not in (liquid, debt) and liquid > debt:
        out.add(BALANCE, "net_cash", True, f"Cash and short-term investments of {out.money(liquid)} exceed the reported debt of {out.money(debt)}.",
                now["cash"], now["short_investments"], now["debt"])


def about_balance(view, m, kind, market_value, out):
    now, current, fcf, equity = view.now, m["current_ratio"], m["free_cash_flow"], view.now.value("total_equity")
    about_debt(view, m, out)
    if None not in (current, fcf) and current < 1 and fcf < 0:
        out.add(BALANCE, "short_of_current_assets", False, f"What falls due within a year exceeds current assets (current ratio {current:.2f}), "
                "and free cash flow is negative.",
                *lines_of(now, "current_assets", "current_liabilities", "operating_cash", "capital_spending"))
    if equity is not None and equity < 0:
        out.add(BALANCE, "negative_equity", False, f"Debts exceed assets by {out.money(-equity)}. "
                "Past losses cause this, but so do large share buybacks.", now["total_equity"])
    score = altman(now, kind, market_value)
    if score and score.zone != "grey":
        out.add(BALANCE, "z_" + score.zone, score.zone == "safe", f"Altman {score.variant} is {score.value:.2f}, in the {score.zone} zone.",
                *lines_of(now, "current_assets", "current_liabilities", "retained", "assets", "liabilities",
                          "total_equity", "revenue", *operating_profit(now)[1]))


def about_quality(view, m, out):
    if m["accruals"] is not None and m["accruals"] > 0.05:
        out.add(QUALITY, "high_accruals", False, f"Profit exceeds operating cash flow by {percent(m['accruals'])} of assets: "
                "much of it has not arrived as cash.",
                view.now["net_income"], view.now["operating_cash"], *comparison(view, "assets"))
    score, _ = beneish(view.now, view.before)
    if score is not None and score > -1.78:
        out.add(QUALITY, "m_flag", False, f"Beneish M is {score:.2f}, above -1.78: the accounts share features with those of known "
                "manipulators. Fast growth alone can cause this.",
                *comparison(view, "receivables", "revenue", "gross_profit", "assets", "sga", "depreciation", "long_debt"))
    shares = m["share_growth"]
    if shares is not None and (shares > 0.05 or shares < -0.02):
        out.add(QUALITY, "dilution" if shares > 0 else "fewer_shares", shares < 0,
                f"The diluted share count {'rose' if shares > 0 else 'fell'} {percent(abs(shares))} in a year.",
                *comparison(view, "diluted_shares"))
    f = piotroski(view.now, view.before, view.earlier)
    if f.complete and (f.points <= 2 or f.points >= 8):
        out.add(QUALITY, "strong_f" if f.points >= 8 else "weak_f", f.points >= 8, f"Piotroski F is {f.points} of 9.",
                *comparison(view, "net_income", "operating_cash", "long_debt", "revenue", "gross_profit"))


def about_financial(view, m, out):
    now, profit, roe = view.now, view.now.value("net_income"), m["return_on_equity"]
    if profit is not None and profit < 0:
        out.add(PROFIT, "loss", False, f"It lost {out.money(-profit)} in the last twelve months.", now["net_income"])
    if roe is not None and (roe < 0.05 or roe > 0.12):
        out.add(PROFIT, "high_return" if roe > 0.12 else "low_return", roe > 0.12, f"Return on equity is {percent(roe)}.",
                now["net_income"], *comparison(view, "equity"))
    solid, solid_before = m["equity_to_assets"], m["equity_to_assets_before"]
    if None not in (solid, solid_before) and solid <= 0.9 * solid_before:
        out.add(BALANCE, "thinner_equity", False, f"Equity fell from {percent(solid_before)} to {percent(solid)} of assets in a year.",
                *comparison(view, "total_equity", "assets"))
    cost, cost_before = m["provisions_to_loans"], m["provisions_to_loans_before"]
    if None not in (cost, cost_before) and cost_before > 0 and cost >= 1.5 * cost_before:
        out.add(BALANCE, "provisions_up", False, f"Provisions for bad loans rose from {cost_before:.2%} to {cost:.2%} of loans.",
                *comparison(view, "provisions", "loans"))


def examine(view, kind, currency, market_value=None):
    """(measures, findings)"""
    out = Collector(currency)
    if kind in FINANCIAL:
        m = financial(view)
        about_financial(view, m, out)
        return m, out.found
    m = general(view)
    about_growth(view, m, kind, out)
    about_profit(view, m, out)
    about_cash(view, m, out)
    about_balance(view, m, kind, market_value, out)
    about_quality(view, m, out)
    return m, out.found
