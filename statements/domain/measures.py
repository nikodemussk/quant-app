"""Ratios of one twelve-month period against the year before. Every function returns None when an input is missing; nothing is taken as zero."""
from dataclasses import dataclass

from .lines import BALANCE, CASH_FLOW, FINANCIAL_BALANCE, FINANCIAL_INCOME, INCOME, LINES
from .statement import Company, Statement

US_TAX = 0.21  # used for the return on capital when a year's own tax rate makes no sense (a loss, or a rate outside 0 to 50%)


def ratio(a, b):
    return None if a is None or b is None or b == 0 else a / b


def less(a, b):
    return None if a is None or b is None else a - b


def plus(a, b):
    return None if a is None or b is None else a + b


def mean(a, b):
    return None if a is None or b is None else (a + b) / 2


def growth(now, before, name):
    """Change of a line in a year. Flows of periods of different length (53 weeks against 52) are compared per day.
    None if there was nothing, or a loss, before."""
    new, old = now.value(name), before.value(name)
    if new is None or old is None or old <= 0:
        return None
    if LINES[name].kind == "flow" and abs(now.days - before.days) >= 5:
        new, old = new / now.days, old / before.days
    return new / old - 1


@dataclass(frozen=True)
class View:
    """What the measures compare: the latest twelve months, those a year and two years before, the latest quarter and the same one a year before."""
    now: Statement
    before: Statement | None
    earlier: Statement | None
    quarter: Statement | None
    quarter_before: Statement | None

    @classmethod
    def of(cls, company: Company):
        """None if no twelve months can be put together."""
        if not company.trailing:
            return None
        now = company.trailing[-1]
        quarter = company.quarters[-1] if company.quarters and company.quarters[-1].end == now.end else None
        return cls(now, Company.year_before(company.trailing, now), Company.year_before(company.trailing, now, 2),
                   quarter, Company.year_before(company.quarters, quarter) if quarter else None)


def operating_profit(s):
    """Operating profit as reported, else profit before tax plus interest. Returns (value, names of the lines used)."""
    if s["operating_income"]:
        return s.value("operating_income"), ("operating_income",)
    return plus(s.value("pretax"), s.value("interest")), ("pretax", "interest")


def before_depreciation(s):
    return plus(operating_profit(s)[0], s.value("depreciation"))


def free_cash_flow(s):
    return less(s.value("operating_cash"), s.value("capital_spending"))


def gross_margin(s):
    return ratio(s.value("gross_profit"), s.value("revenue"))


def tax_rate(s):
    rate = ratio(s.value("tax"), s.value("pretax"))
    return rate if rate is not None and s.value("pretax") > 0 and 0 <= rate <= 0.5 else US_TAX


def return_on_capital(now, before):
    """Operating profit after tax over average debt plus equity."""
    if before is None:
        return None
    capital = mean(plus(now.value("debt"), now.value("total_equity")), plus(before.value("debt"), before.value("total_equity")))
    profit = operating_profit(now)[0]
    return None if capital is None or capital <= 0 or profit is None else profit * (1 - tax_rate(now)) / capital


def average_of(now, before, name):
    return mean(now.value(name), before.value(name)) if before else None


def days_of(s, balance, flow):
    held = ratio(s.value(balance), s.value(flow))
    return None if held is None else held * s.days


def accruals(now, before):
    """The part of profit that did not arrive as cash, over average assets."""
    return ratio(less(now.value("net_income"), now.value("operating_cash")), average_of(now, before, "assets"))


def dupont(now, before):
    """Return on equity as margin x turnover x leverage, all on averages of the year."""
    assets, equity = average_of(now, before, "assets"), average_of(now, before, "equity")
    margin, turnover, leverage = ratio(now.value("net_income"), now.value("revenue")), ratio(now.value("revenue"), assets), ratio(assets, equity)
    sound = None not in (margin, turnover, leverage) and equity > 0
    return {"net_margin": margin, "asset_turnover": turnover, "leverage": leverage if sound else None,
            "return_on_equity": margin * turnover * leverage if sound else None}


def general(view):
    """{name: value or None} for a company that sells things."""
    now, before = view.now, view.before
    inventory, payables = days_of(now, "inventory", "cost_of_sales"), days_of(now, "payables", "cost_of_sales")
    receivables = days_of(now, "receivables", "revenue")
    fcf = free_cash_flow(now)
    out = {
        "revenue_growth": growth(now, before, "revenue") if before else None,
        "gross_margin": gross_margin(now),
        "gross_margin_change": less(gross_margin(now), gross_margin(before)) if before else None,
        "operating_margin": ratio(operating_profit(now)[0], now.value("revenue")),
        **dupont(now, before),
        "return_on_assets": ratio(now.value("net_income"), average_of(now, before, "assets")),
        "return_on_capital": return_on_capital(now, before),
        "current_ratio": ratio(now.value("current_assets"), now.value("current_liabilities")),
        "quick_ratio": ratio(less(now.value("current_assets"), now.value("inventory")), now.value("current_liabilities")),
        "interest_cover": ratio(operating_profit(now)[0], now.value("interest")),
        "debt_to_profit": ratio(now.value("debt"), before_depreciation(now)),
        "debt_to_equity": ratio(now.value("debt"), now.value("total_equity")),
        "days_of_inventory": inventory, "days_of_receivables": receivables, "days_of_payables": payables,
        "cash_conversion_days": less(plus(inventory, receivables), payables),
        "free_cash_flow": fcf, "free_cash_flow_margin": ratio(fcf, now.value("revenue")),
        "accruals": accruals(now, before),
        "share_growth": growth(now, before, "diluted_shares") if before else None,
    }
    return out | quarter_measures(view)


def quarter_measures(view):
    """The latest quarter against the same quarter a year before: sales, inventory, gross margin."""
    q, p = view.quarter, view.quarter_before
    if not (q and p):
        return {"quarter_sales_growth": None, "inventory_growth": None, "quarter_margin_change": None}
    return {"quarter_sales_growth": growth(q, p, "revenue"), "inventory_growth": growth(q, p, "inventory"),
            "quarter_margin_change": less(gross_margin(q), gross_margin(p))}


def financial(view):
    """{name: value or None} for banks, brokers, insurers and funds."""
    now, before = view.now, view.before
    provisions = ratio(now.value("provisions"), now.value("loans"))
    before_provisions = ratio(before.value("provisions"), before.value("loans")) if before else None
    solvency = ratio(now.value("total_equity"), now.value("assets"))
    return {
        "revenue_growth": growth(now, before, "revenue") if before else None,
        "return_on_assets": ratio(now.value("net_income"), average_of(now, before, "assets")),
        "return_on_equity": dupont(now, before)["return_on_equity"],
        "equity_to_assets": solvency,
        "equity_to_assets_before": ratio(before.value("total_equity"), before.value("assets")) if before else None,
        "loans_to_deposits": ratio(now.value("loans"), now.value("deposits")),
        "provisions_to_loans": provisions, "provisions_to_loans_before": before_provisions,
        "net_interest_income": now.value("net_interest_income"),
        "claims_to_premiums": ratio(now.value("claims"), now.value("premiums")),
        "share_growth": growth(now, before, "diluted_shares") if before else None,
    }


def common_size(s, financial_company):
    """Every line as a share of revenue (flows) or of total assets (balances)."""
    lines = INCOME + CASH_FLOW + BALANCE + ((FINANCIAL_INCOME + FINANCIAL_BALANCE) if financial_company else ())
    out = {}
    for line in lines:
        base = {"flow": "revenue", "balance": "assets"}.get(line.kind)
        share = ratio(s.value(line.name), s.value(base)) if base else None
        if share is not None:
            out[line.name] = share
    return out
