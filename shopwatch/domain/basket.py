"""What is watched: a fixed basket per company, and one shop's answer about one product."""
from dataclasses import dataclass, field

ROLES = ("own", "resold")  # the company's own brand, or goods of other makers that it sells: never added together


@dataclass(frozen=True)
class Product:
    key: str
    role: str
    ids: dict = field(hash=False)  # {source: the product's id or page address there}
    currency: str = "USD"
    sku: str = ""                  # picks one product or variant on a page that shows several


@dataclass(frozen=True)
class Company:
    ticker: str
    products: tuple
    direct_sellers: frozenset = frozenset()  # lower-case seller names whose prices the company answers for

    def basket(self, role, source):
        return [p for p in self.products if p.role == role and source in p.ids]


@dataclass(frozen=True)
class Offer:
    price: float
    currency: str
    list_price: float | None = None  # None: the shop shows no reference price, so no discount can be claimed or denied
    seller: str | None = None        # None: the shop itself


def is_direct(offer, company):
    """Is this the company's own decision? A third-party seller's price cut says nothing about its margin."""
    return offer.seller is None or offer.seller.strip().lower() in company.direct_sellers
