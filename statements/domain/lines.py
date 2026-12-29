"""Which tags mean which line of a statement. Order matters: the first tag that was reported wins (for revenue, the largest)."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Line:
    name: str
    title: str
    kind: str                     # "flow" over a period, "average" over a period (cannot be added up), "balance" on a day
    tags: tuple
    fallback: tuple = ()          # only if none of the tags was reported
    largest: bool = False         # several of the tags may be reported, the smaller ones being parts of the total


def _flow(name, title, *tags, **more):
    return Line(name, title, "flow", tags, **more)


def _balance(name, title, *tags, **more):
    return Line(name, title, "balance", tags, **more)


WITH_RESTRICTED = "CashCashEquivalentsRestrictedCashAndRestrictedCashEquivalents"
PAID_INTEREST = ("InterestPaidNet", "InterestPaid")  # interest paid in cash, for companies that only report interest net of what they earned
INCOME = (
    _flow("revenue", "Revenue", "Revenues", "RevenueFromContractWithCustomerExcludingAssessedTax", "SalesRevenueNet", "SalesRevenueGoodsNet",
          fallback=("RevenueFromContractWithCustomerIncludingAssessedTax", "RevenuesNetOfInterestExpense"), largest=True),
    _flow("cost_of_sales", "Cost of sales", "CostOfGoodsAndServicesSold", "CostOfRevenue", "CostOfGoodsSold",
          "CostOfGoodsAndServiceExcludingDepreciationDepletionAndAmortization", "CostOfGoodsSoldExcludingDepreciationDepletionAndAmortization",
          "CostOfMerchandiseSalesBuyingAndOccupancyCosts"),
    _flow("gross_profit", "Gross profit", "GrossProfit"),
    _flow("sga", "Selling, general and administrative", "SellingGeneralAndAdministrativeExpense"),
    _flow("research", "Research and development", "ResearchAndDevelopmentExpense",
          "ResearchAndDevelopmentExpenseExcludingAcquiredInProcessCost"),
    _flow("operating_income", "Operating profit", "OperatingIncomeLoss"),
    _flow("interest", "Interest expense", "InterestExpense", "InterestExpenseNonoperating", "InterestExpenseDebt", "InterestAndDebtExpense",
          "InterestExpenseLongTermDebt", fallback=PAID_INTEREST),
    _flow("pretax", "Profit before tax",
          "IncomeLossFromContinuingOperationsBeforeIncomeTaxesExtraordinaryItemsNoncontrollingInterest",
          "IncomeLossFromContinuingOperationsBeforeIncomeTaxesMinorityInterestAndIncomeLossFromEquityMethodInvestments",
          "IncomeLossFromContinuingOperationsBeforeIncomeTaxes"),
    _flow("tax", "Income tax", "IncomeTaxExpenseBenefit"),
    _flow("net_income", "Net profit", "NetIncomeLoss", "NetIncomeLossAvailableToCommonStockholdersBasic",
          "NetIncomeLossAvailableToCommonStockholdersDiluted", fallback=("ProfitLoss",)),
    Line("diluted_shares", "Diluted shares, average", "average", ("WeightedAverageNumberOfDilutedSharesOutstanding",
                                                                "WeightedAverageNumberOfShareOutstandingBasicAndDiluted")),
    Line("diluted_eps", "Diluted earnings per share", "average", ("EarningsPerShareDiluted", "EarningsPerShareBasicAndDiluted")),
)
FINANCIAL_INCOME = (
    _flow("net_interest_income", "Net interest income", "InterestIncomeExpenseNet"),
    _flow("provisions", "Provision for credit losses", "ProvisionForLoanLeaseAndOtherLosses", "ProvisionForLoanAndLeaseLosses",
          "ProvisionForCreditLosses", "ProvisionForLoanLossesExpensed", "FinancingReceivableCreditLossExpenseReversal",
          "FinancingReceivableExcludingAccruedInterestCreditLossExpenseReversal"),
    _flow("other_income", "Income other than interest", "NoninterestIncome"),
    _flow("premiums", "Premiums earned", "PremiumsEarnedNet", "PremiumsEarnedNetPropertyAndCasualty"),
    _flow("claims", "Claims incurred", "PolicyholderBenefitsAndClaimsIncurredNet", "IncurredClaimsPropertyCasualtyAndLiability"),
)
BALANCE = (
    _balance("cash", "Cash", "CashAndCashEquivalentsAtCarryingValue", "Cash",
             "CashAndCashEquivalentsAtCarryingValueIncludingDiscontinuedOperations",
             "CashCashEquivalentsAndFederalFundsSold", "CashAndDueFromBanks", fallback=(WITH_RESTRICTED, "CashCashEquivalentsAndShortTermInvestments")),
    _balance("short_investments", "Short-term investments", "ShortTermInvestments", "MarketableSecuritiesCurrent",
             "AvailableForSaleSecuritiesDebtSecuritiesCurrent", "AvailableForSaleSecuritiesCurrent"),
    _balance("receivables", "Receivables", "AccountsReceivableNetCurrent", "ReceivablesNetCurrent", "AccountsNotesAndLoansReceivableNetCurrent",
             "AccountsAndOtherReceivablesNetCurrent"),
    _balance("inventory", "Inventory", "InventoryNet", "InventoryFinishedGoodsNetOfReserves",
             "InventoryFinishedGoods", "RetailRelatedInventoryMerchandise"),
    _balance("current_assets", "Current assets", "AssetsCurrent"),
    _balance("fixed_assets", "Property and equipment", "PropertyPlantAndEquipmentNet",
             "PropertyPlantAndEquipmentAndFinanceLeaseRightOfUseAssetAfterAccumulatedDepreciationAndAmortization"),
    _balance("goodwill", "Goodwill", "Goodwill"),
    _balance("assets", "Total assets", "Assets"),
    _balance("payables", "Accounts payable", "AccountsPayableCurrent", "AccountsPayableTradeCurrent", "AccountsPayableAndAccruedLiabilitiesCurrent"),
    _balance("current_liabilities", "Current liabilities", "LiabilitiesCurrent"),
    _balance("short_debt", "Debt due within a year", "DebtCurrent", "NotesPayableCurrent"),
    _balance("long_debt_due", "Long-term debt due within a year", "LongTermDebtCurrent", "LongTermDebtAndCapitalLeaseObligationsCurrent"),
    _balance("borrowings", "Short-term borrowings", "ShortTermBorrowings", "CommercialPaper"),
    _balance("long_debt", "Long-term debt", "LongTermDebtNoncurrent", "LongTermDebtAndCapitalLeaseObligations", "LongTermNotesAndLoans",
             "LongTermNotesPayable", "LongTermLineOfCredit"),
    _balance("all_long_debt", "Long-term debt including the part due", "LongTermDebt", "LongTermDebtAndCapitalLeaseObligationsIncludingCurrentMaturities"),
    _balance("liabilities", "Total liabilities", "Liabilities"),
    _balance("temporary_equity", "Redeemable interests", "TemporaryEquityCarryingAmountIncludingPortionAttributableToNoncontrollingInterests",
             "RedeemableNoncontrollingInterestEquityCarryingAmount", "TemporaryEquityCarryingAmountAttributableToParent"),
    _balance("minority", "Minority interest", "MinorityInterest"),
    _balance("equity", "Equity of the shareholders", "StockholdersEquity"),
    _balance("total_equity", "Equity including minority interest", "StockholdersEquityIncludingPortionAttributableToNoncontrollingInterest"),
    _balance("retained", "Retained earnings", "RetainedEarningsAccumulatedDeficit"),
    _balance("balance_total", "Liabilities and equity", "LiabilitiesAndStockholdersEquity"),
)
FINANCIAL_BALANCE = (
    _balance("loans", "Loans",
             "FinancingReceivableExcludingAccruedInterestAfterAllowanceForCreditLoss", "LoansAndLeasesReceivableNetReportedAmount",
             "LoansAndLeasesReceivableNetOfDeferredIncome",
             "FinancingReceivableExcludingAccruedInterestBeforeAllowanceForCreditLoss"),
    _balance("deposits", "Deposits", "Deposits"),
)
CASH_FLOW = (
    _flow("operating_cash", "Operating cash flow", "NetCashProvidedByUsedInOperatingActivities",
          "NetCashProvidedByUsedInOperatingActivitiesContinuingOperations"),
    _flow("capital_spending", "Capital spending", "PaymentsToAcquirePropertyPlantAndEquipment", "PaymentsToAcquireProductiveAssets",
          "PaymentsToAcquireOtherPropertyPlantAndEquipment", "PaymentsForCapitalImprovements"),
    _flow("depreciation", "Depreciation and amortisation", "DepreciationDepletionAndAmortization", "DepreciationAndAmortization",
          "DepreciationAmortizationAndAccretionNet", "Depreciation"),
    _flow("stock_pay", "Pay in shares", "ShareBasedCompensation"),
    _flow("investing_cash", "Investing cash flow", "NetCashProvidedByUsedInInvestingActivities",
          "NetCashProvidedByUsedInInvestingActivitiesContinuingOperations"),
    _flow("financing_cash", "Financing cash flow", "NetCashProvidedByUsedInFinancingActivities",
          "NetCashProvidedByUsedInFinancingActivitiesContinuingOperations"),
    _flow("dividends", "Dividends", "PaymentsOfDividendsCommonStock", "PaymentsOfDividends"),
    _flow("buybacks", "Share buybacks", "PaymentsForRepurchaseOfCommonStock"),
)
LINES = {line.name: line for line in INCOME + FINANCIAL_INCOME + BALANCE + FINANCIAL_BALANCE + CASH_FLOW}

# Used only to check the cash flow statement against the balance sheet. Each row: the change in cash, its own currency effect tag, its cash balance.
CASH_CHANGES = (
    (WITH_RESTRICTED + "PeriodIncreaseDecreaseIncludingExchangeRateEffect", True, WITH_RESTRICTED),
    (WITH_RESTRICTED + "PeriodIncreaseDecreaseExcludingExchangeRateEffect", False, WITH_RESTRICTED),
    ("CashAndCashEquivalentsPeriodIncreaseDecrease", True, "CashAndCashEquivalentsAtCarryingValue"),
    ("CashAndCashEquivalentsPeriodIncreaseDecreaseExcludingExchangeRateEffect", False, "CashAndCashEquivalentsAtCarryingValue"),
)
CURRENCY_EFFECTS = (
    "EffectOfExchangeRateOnCashCashEquivalentsRestrictedCashAndRestrictedCashEquivalents",
    "EffectOfExchangeRateOnCashCashEquivalentsRestrictedCashAndRestrictedCashEquivalentsIncludingDisposalGroupAndDiscontinuedOperations",
    "EffectOfExchangeRateOnCashAndCashEquivalents",
    "EffectOfExchangeRateOnCashAndCashEquivalentsContinuingOperations",
)
ANCHORS = ("NetIncomeLoss", "NetIncomeLossAvailableToCommonStockholdersBasic", "ProfitLoss",
           "NetCashProvidedByUsedInOperatingActivities", "NetCashProvidedByUsedInOperatingActivitiesContinuingOperations",
           "Revenues", "RevenueFromContractWithCustomerExcludingAssessedTax", "SalesRevenueNet", "IncomeTaxExpenseBenefit")
CHECK_TAGS = {t for row in CASH_CHANGES for t in row if isinstance(t, str)} | set(CURRENCY_EFFECTS)
TAGS = {t for line in LINES.values() for t in line.tags + line.fallback} | CHECK_TAGS | set(ANCHORS)
