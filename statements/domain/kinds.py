"""What kind of company it is decides which measures mean anything."""
BANK, BROKER, INSURER, PROPERTY = "bank or lender", "broker", "insurer", "property company or fund"
MANUFACTURER, RETAILER, OTHER = "manufacturer", "retailer", "other"
FINANCIAL = (BANK, BROKER, INSURER, PROPERTY)
_RANGES = ((6000, 6199, BANK), (6200, 6299, BROKER), (6300, 6411, INSURER), (6500, 6799, PROPERTY),
           (2000, 3999, MANUFACTURER), (5200, 5999, RETAILER))
NOT_FOR_FINANCIALS = ("Not computed, because they do not apply to a {kind}: gross margin, current ratio, interest cover, free cash flow, days of inventory, "
                      "Piotroski F, Altman Z and Beneish M. Its debts are its raw material, and its cash flow moves with lending. "
                      "Regulatory capital and liquidity, which matter most, are not in this data.")


def kind_of(sic):
    """From the SEC's four-digit industry code."""
    return next((kind for low, high, kind in _RANGES if low <= sic <= high), OTHER)
