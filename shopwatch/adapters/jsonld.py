"""Finds one product's price in a page's schema.org data (JSON-LD), and nothing else on the page. Every byte of it is untrusted."""
import json
import re
from decimal import Decimal

from ..domain.basket import Offer

MOST_BLOCKS, MOST_NODES = 100, 20_000
HIGHEST = Decimal(10_000_000)
UNAVAILABLE = {"outofstock", "discontinued", "soldout"}
NOT_NEW = {"usedcondition", "refurbishedcondition", "damagedcondition"}
LIST_TYPES = {"listprice", "strikethroughprice", "msrp", "srp", "regularprice"}
THREE_DECIMALS = {"BHD", "IQD", "JOD", "KWD", "LYD", "OMR", "TND"}
_START = re.compile(r"<!--|<script\b", re.I)
_END = re.compile(r"</script", re.I)
_TYPE = re.compile(r"""\btype\s*=\s*["']?\s*application/ld\+json\s*(?:;[^"'>]*)?["'\s>]""", re.I)


class NoPrice(Exception):
    """Why this page gives no usable price. The text is ours, never the page's."""


def blocks(html):
    """The JSON-LD scripts of a page in one pass, without those inside comments."""
    at, out = 0, []
    while len(out) < MOST_BLOCKS and (found := _START.search(html, at)):
        if found.group() == "<!--":
            at = html.find("-->", found.end())
        else:
            close = html.find(">", found.end())
            end = _END.search(html, close) if close >= 0 else None
            at = end.end() if end else -1
            if end and _TYPE.search(html[found.start():min(close + 1, found.start() + 2000)]):
                out.append(html[close + 1:end.start()])
        if at < 0:
            break
    return out


def _refuse(_):
    raise ValueError("not a number")


def read(block):
    text = re.sub(r"^\s*(?:<!\[CDATA\[|//\s*<!\[CDATA\[)|(?:\]\]>|//\s*\]\]>)\s*$", "", block[:2_000_000])
    try:
        return json.loads(text, parse_float=Decimal, parse_constant=_refuse, strict=False)
    except (ValueError, RecursionError, ArithmeticError):
        return None


def words(value):
    """Lower-case last parts of schema.org names: ["http://schema.org/InStock"] -> {"instock"}."""
    values = value if isinstance(value, list) else [value]
    return {re.split(r"[/#:]", v)[-1].strip().lower() for v in values[:20] if isinstance(v, str)}


def as_list(value):
    return value if isinstance(value, list) else [] if value is None else [value]


def nodes(roots):
    """Main items of the page: through lists, @graph, mainEntity and variants, not through related or recommended products."""
    waiting, out = list(roots), []
    while waiting and len(out) < MOST_NODES:
        node = waiting.pop()
        if isinstance(node, list):
            waiting += node[:MOST_NODES - len(waiting)] if len(waiting) < MOST_NODES else []
        elif isinstance(node, dict):
            out.append(node)
            waiting += [node[k] for k in ("@graph", "mainEntity", "hasVariant") if k in node]
    return out


def amount(value, currency):
    """A price as Decimal, or None if it is missing, out of range or can be read in two ways."""
    if isinstance(value, bool):
        return None
    if isinstance(value, (int, Decimal)):
        number = Decimal(value) if not isinstance(value, int) or abs(value) < HIGHEST else None
    else:
        number = _from_text(value, currency) if isinstance(value, str) and len(value) <= 40 else None
    return number if number is not None and number.is_finite() and 0 < number < HIGHEST else None


def _from_text(text, currency):
    found = re.fullmatch(r"[^\d.,+\-]{0,6}(\d[\d.,'\u2019 \u00a0\u202f]*)[^\d.,+\-]{0,6}", text.strip())
    if not found or not found.group(1).isascii() and not re.fullmatch(r"[0-9.,'\u2019 \u00a0\u202f]+", found.group(1)):
        return None
    s = re.sub(r"[\u2019 \u00a0\u202f]", "'", found.group(1)).rstrip("'")
    if re.fullmatch(r"\d+", s):
        return Decimal(s)
    if re.fullmatch(r"\d{1,3}\.\d{3}", s) or (currency in THREE_DECIMALS and re.fullmatch(r"\d{1,3},\d{3}", s)):
        return None  # 1.299: one euro thirty or thirteen hundred?
    if re.fullmatch(r"\d+[.,]\d{1,2}", s) or re.fullmatch(r"\d+\.\d{2}0+", s):
        return Decimal(s.replace(",", "."))
    grouped = re.fullmatch(r"(\d{1,3}(?:([.,'])\d{3})(?:\2\d{3})*)(?:([.,])(\d{1,2}))?", s)
    if not grouped or grouped.group(2) == grouped.group(3):
        return None
    return Decimal(re.sub(r"\D", "", grouped.group(1)) + "." + (grouped.group(4) or "0"))


def currency_of(node):
    value = node.get("priceCurrency")
    return value.strip().upper() if isinstance(value, str) and re.fullmatch(r"\s*[A-Za-z]{3}\s*", value) else None


def quotes(offer, currency):
    """(lowest, highest, list price) of one Offer or AggregateOffer in `currency`; None where nothing is stated."""
    now, usual = [], []
    for spec in [offer] + [s for s in as_list(offer.get("priceSpecification"))[:50] if isinstance(s, dict)]:
        if (currency_of(spec) or currency_of(offer)) != currency or "referenceQuantity" in spec or "validForMemberTier" in spec:
            continue
        kinds = words(spec.get("priceType"))
        values = [v for k in ("price", "lowPrice", "highPrice") if (v := amount(spec.get(k), currency)) is not None]
        if kinds & LIST_TYPES:
            usual += values
        elif not kinds or "saleprice" in kinds:
            now += values
    return (min(now), max(now), max(usual) if usual else None) if now else None


def seller_of(offer):
    seller = offer.get("seller")
    name = seller.get("name") if isinstance(seller, dict) else seller
    return name[:200] if isinstance(name, str) and name.strip() and not name.startswith("http") else None


def follow(node, by_id):
    """An offer may be given as {"@id": "#offer"} and spelled out elsewhere."""
    key = node.get("@id")
    return by_id.get(key, node) if isinstance(key, str) and len(node) == 1 else node


def offers_of(product, by_id):
    out = []
    for o in as_list(product.get("offers"))[:200]:
        if isinstance(o, dict):
            o = follow(o, by_id)
            inner = [follow(x, by_id) for x in as_list(o.get("offers"))[:200] if isinstance(x, dict)]
            out += inner if inner else [o]
    return out


def is_the_one(node, sku):
    fields = ("sku", "mpn", "gtin", "gtin8", "gtin12", "gtin13", "gtin14", "productID", "@id")
    return any(str(node.get(f)).strip() == sku for f in fields if isinstance(node.get(f), (str, int)))


def find_offer(html, currency, sku=""):
    """The one product's price on the page, as an Offer. Raises NoPrice when it is missing, unavailable or not unique."""
    found = nodes([b for b in map(read, blocks(html)) if b is not None])
    by_id = {n["@id"]: n for n in found if isinstance(n.get("@id"), str) and len(n) > 1}
    products = [n for n in found if "product" in words(n.get("@type")) or "individualproduct" in words(n.get("@type"))]
    if sku:
        picked = [n for n in products if is_the_one(n, sku)]
        offers = [o for n in picked for o in offers_of(n, by_id)] or [o for n in products for o in offers_of(n, by_id) if is_the_one(o, sku)]
    else:
        offers = [o for n in products for o in offers_of(n, by_id)]
    if not offers:
        raise NoPrice("no schema.org product with an offer" + (" and this sku" if sku else ""))
    fit = [o for o in offers if not words(o.get("availability")) & UNAVAILABLE and not words(o.get("itemCondition")) & NOT_NEW]
    if not fit:
        raise NoPrice("not in stock, or not new")
    priced = [(q, o) for o in fit if (q := quotes(o, currency))]
    if not priced:
        raise NoPrice(f"no readable price in {currency}")
    if len({p for q, _ in priced for p in q[:2]}) > 1:
        raise NoPrice("a range or several prices: give the product's sku in the config")
    if len({seller_of(o) for _, o in priced}) > 1:
        raise NoPrice("several sellers at one price")
    usual = [q[2] for q, _ in priced if q[2] is not None]
    return Offer(float(priced[0][0][0]), currency, float(max(usual)) if usual else None, seller_of(priced[0][1]))
