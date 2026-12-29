"""Reads the user's config file (TOML) and refuses what it does not understand. It holds no secrets: those come from the environment."""
import datetime as dt
import re
import tomllib
from dataclasses import dataclass, field

from ..domain.basket import ROLES, Company, Product
from ..domain.terms import LONGEST_PAGE_DAYS, PAGE_HOURS, SOURCES, keep_hours
from .net import FetchError, split_url
from .pages import forbidden

ID_SHAPES = {"ebay": r"v1\|\d{6,19}\|\d{1,19}", "bestbuy": r"\d{1,12}", "amazon": r"[A-Z0-9]{10}"}


class ConfigError(Exception):
    pass


@dataclass(frozen=True)
class Terms:
    checked: dt.date
    hours: int
    permission: str = ""


@dataclass(frozen=True)
class Config:
    example: bool
    companies: tuple
    sources: dict = field(hash=False)  # {API source: Terms}
    shops: dict = field(hash=False)    # {host: Terms}
    options: dict = field(hash=False)  # {API source: other settings}

    def hours(self, source, item):
        """Retention of one product's prices."""
        if source in SOURCES:
            return self.sources[source].hours if source in self.sources else SOURCES[source].longest_hours
        address = next((p.ids["pages"] for c in self.companies for p in c.products if (c.ticker, p.key) == item and "pages" in p.ids), None)
        shop = self.shops.get(split_url(address)[0]) if address else None
        return shop.hours if shop else PAGE_HOURS


def load(path, today):
    try:
        with open(path, "rb") as f:
            return parse(tomllib.load(f), today)
    except tomllib.TOMLDecodeError as e:
        raise ConfigError(f"the config is not valid TOML: {e}") from None


def parse(raw, today):
    only(raw, {"example", "sources", "shops", "companies"}, "the config")
    sources, options = {}, {}
    for name, t in table(raw, "sources").items():
        if name not in SOURCES:
            raise ConfigError(f"unknown source {name!r}: known are {', '.join(SOURCES)}")
        only(t, {"terms_checked", "written_permission", "keep_prices_hours", "marketplace", "region"}, f"sources.{name}")
        permission = str(t.get("written_permission", "")).strip()
        hours = keep_hours(name, whole(t, "keep_prices_hours", 24 * LONGEST_PAGE_DAYS, name), permission)
        sources[name] = Terms(checked(t, today, f"sources.{name}"), hours, permission)
        options[name] = option(t, name)
    shops = {host.lower(): shop(host.lower(), t, today) for host, t in table(raw, "shops").items()}
    companies = tuple(company(c, shops) for c in raw.get("companies", []))
    names = [c.ticker for c in companies]
    if len(set(names)) < len(names):
        raise ConfigError("a company is listed twice")
    return Config(raw.get("example") is True, companies, sources, shops, options)


def table(raw, key):
    t = raw.get(key, {})
    if not isinstance(t, dict) or not all(isinstance(x, dict) for x in t.values()):
        raise ConfigError(f"{key} must be tables")
    return t


def only(t, known, where):
    unknown = set(t) - known if isinstance(t, dict) else {"?"}
    if unknown:
        raise ConfigError(f"{where}: unknown setting {', '.join(sorted(unknown))}")


def checked(t, today, where):
    day = t.get("terms_checked")
    if type(day) is not dt.date or not dt.date(2020, 1, 1) <= day <= today:
        raise ConfigError(f"{where}: refused. Read the shop's terms, then set terms_checked to the date you did "
                          "(terms_checked = YYYY-MM-DD, not in the future)")
    return day


def whole(t, key, most, where):
    n = t.get(key)
    if n is not None and (type(n) is not int or not 1 <= n <= most):
        raise ConfigError(f"{where}: {key} must be a whole number from 1 to {most}")
    return n


def option(t, name):
    shapes = {"ebay": {"marketplace": r"EBAY_[A-Z]{2,5}"}, "amazon": {"marketplace": r"www\.amazon\.[a-z.]{2,6}", "region": "NA|EU|FE"}}.get(name, {})
    out = {k: t[k] for k in ("marketplace", "region") if k in t}
    for k, v in out.items():
        if k not in shapes or not isinstance(v, str) or not re.fullmatch(shapes[k], v):
            raise ConfigError(f"sources.{name}: {k} is not valid here")
    return out


def shop(host, t, today):
    where = f"shops.{host!r}"
    if forbidden(host):
        raise ConfigError(f"{where}: refused. This shop forbids automated access to its pages; use its official API")
    only(t, {"terms_checked", "keep_prices_days"}, where)
    days = whole(t, "keep_prices_days", LONGEST_PAGE_DAYS, where)
    return Terms(checked(t, today, where), 24 * days if days else PAGE_HOURS)


def company(raw, shops):
    only(raw, {"ticker", "direct_sellers", "products"}, "companies")
    ticker = raw.get("ticker")
    if not isinstance(ticker, str) or not re.fullmatch(r"[A-Z0-9][A-Z0-9.\-]{0,14}", ticker):
        raise ConfigError("companies: a ticker in capital letters is needed")
    sellers = raw.get("direct_sellers", [])
    if not isinstance(sellers, list) or not all(isinstance(s, str) for s in sellers):
        raise ConfigError(f"{ticker}: direct_sellers must be a list of names")
    products = tuple(product(p, ticker, shops) for p in raw.get("products", []))
    if len({p.key for p in products}) < len(products):
        raise ConfigError(f"{ticker}: a product key is used twice")
    for source in (*ID_SHAPES, "pages"):
        ids = [(p.ids[source], p.sku) for p in products if source in p.ids]
        if len(set(ids)) < len(ids):
            raise ConfigError(f"{ticker}: one {source} product is listed twice")
    return Company(ticker, products, frozenset(s.strip().lower() for s in sellers))


def product(raw, ticker, shops):
    only(raw, {"key", "role", "currency", "sku", "page", *ID_SHAPES}, f"{ticker}: products")
    key, role, currency, sku = raw.get("key"), raw.get("role"), raw.get("currency", "USD"), raw.get("sku", "")
    if not isinstance(key, str) or not re.fullmatch(r"[a-z0-9][a-z0-9._\-]{0,39}", key):
        raise ConfigError(f"{ticker}: every product needs a key of small letters, digits, dots and dashes")
    where = f"{ticker}/{key}"
    if role not in ROLES:
        raise ConfigError(f'{where}: role must be "own" (the company\'s brand) or "resold" (another maker\'s goods)')
    if not isinstance(currency, str) or not re.fullmatch(r"[A-Z]{3}", currency) or not isinstance(sku, str) or len(sku) > 60:
        raise ConfigError(f"{where}: currency must be a three-letter code and sku a short text")
    ids = {}
    for source, shape in ID_SHAPES.items():
        if source in raw:
            if not isinstance(raw[source], str) or not re.fullmatch(shape, raw[source]):
                raise ConfigError(f"{where}: this is not a {source} product id")
            ids[source] = raw[source]
    if "page" in raw:
        ids["pages"] = page(raw["page"], where, shops)
    if not ids:
        raise ConfigError(f"{where}: no shop is given")
    return Product(key, role, ids, currency, sku)


def page(address, where, shops):
    try:
        host = split_url(address if isinstance(address, str) else "")[0]
    except FetchError as e:
        raise ConfigError(f"{where}: {e}") from None
    if forbidden(host):
        raise ConfigError(f"{where}: refused. {host} forbids automated access to its pages; use its official API")
    if host not in shops:
        raise ConfigError(f'{where}: refused. Read the terms of {host}, then add [shops."{host}"] with terms_checked')
    return address
