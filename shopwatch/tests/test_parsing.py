"""robots.txt, schema.org data, addresses, config and the hash chain: ordinary and hostile input."""
import datetime as dt
import json
import os
import pathlib
import tempfile
import time
import tomllib
import unittest
from decimal import Decimal

from ..adapters import robots
from ..adapters.config import ConfigError, load, parse
from ..adapters.jsonld import NoPrice, amount, blocks, find_offer
from ..adapters.net import FetchError, is_public, split_url
from ..adapters.pages import forbidden, retry_days
from ..adapters.store import Broken, History, WorkingFile, only_one
from ..domain.basket import Offer

TODAY = dt.date(2028, 12, 15)
UTC = dt.timezone.utc


def page(*items):
    return "<html>" + "".join(f'<script type="application/ld+json">{i if isinstance(i, str) else json.dumps(i)}</script>' for i in items) + "</html>"


def product(price=None, **offer):
    return {"@type": "Product", "offers": {"@type": "Offer", "priceCurrency": "USD", **({} if price is None else {"price": price}), **offer}}


class Robots(unittest.TestCase):
    def allows(self, text, path):
        return robots.parse(text, "shopwatch").allows(path)

    def test_longest_match_wins_and_allow_wins_a_tie(self):
        text = "User-agent: *\nDisallow: /a\nAllow: /a/b\nDisallow: /a/b/c\nDisallow: /same\nAllow: /same"
        for path, allowed in (("/", True), ("/a", False), ("/a/b", True), ("/a/b/c/d", False), ("/same", True), ("/robots.txt", True)):
            self.assertEqual(self.allows(text, path), allowed, path)

    def test_own_group_replaces_the_common_one(self):
        text = "User-agent: *\nDisallow: /\n\nUser-agent: other\nUser-agent: ShopWatch/2.0\nDisallow: /x\n\nuser-agent: shopwatch\ndisallow: /y # both apply\nCrawl-delay: 30"
        self.assertTrue(self.allows(text, "/z"))
        self.assertFalse(self.allows(text, "/x") or self.allows(text, "/y"))
        self.assertEqual(robots.parse(text, "shopwatch").delay, 30)
        self.assertTrue(self.allows("User-agent: shopwatch-news\nDisallow: /", "/a"))
        self.assertFalse(self.allows("User-agent: a\nSitemap: https://x.example/\nUser-agent: *\nDisallow: /", "/a"))

    def test_wildcards_and_spelling(self):
        for pattern, path, hit in (("/*.php$", "/a/b.php", True), ("/*.php$", "/a.php?x", False), ("/a*b*c", "/aXbYc/d", True), ("/a$", "/a", True), ("/a$", "/ab", False),
                                   ("/x*y$", "/xy", True), ("/ab*b$", "/ab", False), ("/%7Ejoe", "/~joe", True), ("/a%2fb", "/a/b", False), ("/caf\u00e9", "/caf%C3%A9", True)):
            self.assertEqual(not self.allows(f"User-agent: *\nDisallow: {pattern}", path), hit, (pattern, path))

    def test_empty_and_odd_files(self):
        self.assertTrue(self.allows("User-agent: *\nDisallow:", "/a"))
        self.assertTrue(self.allows("Disallow: /", "/a"))  # belongs to no group
        self.assertFalse(self.allows("\ufeffUser-agent: *\r\nDisallow: /", "/a"))
        self.assertEqual(robots.parse("User-agent: *\nCrawl-delay: nan", "shopwatch").delay, 0)

    def test_meaning_of_the_status(self):
        for status, allowed in ((200, True), (404, True), (410, True), (401, False), (403, False), (429, False), (500, False), (503, False), (304, False)):
            self.assertEqual(robots.from_answer(status, b"", "shopwatch").allows("/a"), allowed, status)

    def test_oversize_file_is_cut_at_a_line(self):
        body = b"User-agent: *\nDisallow: /secret\n" + b"Allow: /filler\n" * 40_000
        rules = robots.from_answer(200, body, "shopwatch")
        self.assertFalse(rules.allows("/secret"))
        self.assertEqual({p for _, p in rules.lines}, {"/secret", "/filler"})

    def test_hostile_pattern_is_fast(self):
        start = time.perf_counter()
        self.allows("User-agent: *\nDisallow: /" + "*a" * 5_000 + "$", "/" + "a" * 1_900 + "b")
        self.assertLess(time.perf_counter() - start, 1)


class SchemaOrg(unittest.TestCase):
    def price(self, *items, currency="USD", sku=""):
        return find_offer(page(*items), currency, sku)

    def refused(self, *items, **kw):
        with self.assertRaises(NoPrice):
            self.price(*items, **kw)

    def test_plain_and_nested(self):
        self.assertEqual(self.price(product("1,299.99")), Offer(1299.99, "USD"))
        nested = {"@context": "https://schema.org", "@graph": [{"@type": "WebPage", "mainEntity": {"@type": ["Thing", "http://schema.org/Product"], "offers": {"@id": "#o"}}},
                                                              {"@id": "#o", "@type": "Offer", "price": 20, "priceCurrency": "usd"}]}
        self.assertEqual(self.price({"@type": "Organization"}, [nested]).price, 20)

    def test_list_price_and_member_price(self):
        spec = [{"price": "80.00", "priceCurrency": "USD"}, {"priceType": "https://schema.org/StrikethroughPrice", "price": 100, "priceCurrency": "USD"},
                {"price": 5, "priceCurrency": "USD", "referenceQuantity": {"value": 1}}, {"price": 70, "priceCurrency": "USD", "validForMemberTier": {}}]
        self.assertEqual(self.price(product(priceSpecification=spec)), Offer(80, "USD", 100))

    def test_ranges_and_several_prices(self):
        self.refused({"@type": "Product", "offers": {"@type": "AggregateOffer", "lowPrice": 10, "highPrice": 20, "priceCurrency": "USD"}})
        self.assertEqual(self.price({"@type": "Product", "offers": {"lowPrice": 10, "highPrice": "10.00", "priceCurrency": "USD"}}).price, 10)
        self.refused(product(10), product(20))
        variants = {"@type": "ProductGroup", "hasVariant": [{**product(10), "sku": "S"}, {**product(20), "sku": "L"}]}
        self.refused(variants)
        self.assertEqual(self.price(variants, sku="L").price, 20)
        self.refused(variants, sku="XL")
        two = {"@type": "Product", "offers": [{"price": 5, "priceCurrency": "USD", "sku": 7}, {"price": 6, "priceCurrency": "USD"}]}
        self.assertEqual(self.price(two, sku="7").price, 5)

    def test_related_products_are_not_the_product(self):
        self.assertEqual(self.price({**product(10), "isRelatedTo": [product(99)]}).price, 10)
        self.refused({"@type": "Product", "isRelatedTo": product(99)})

    def test_currency_stock_and_condition(self):
        both = product(priceSpecification=[{"price": 10, "priceCurrency": "USD"}, {"price": 9, "priceCurrency": "EUR"}])
        self.assertEqual(self.price(both, currency="EUR").price, 9)
        self.refused(product(10), currency="GBP")
        self.refused({"@type": "Product", "offers": {"price": 10}})
        self.refused(product(10, availability="https://schema.org/OutOfStock"))
        self.refused(product(10, itemCondition="http://schema.org/RefurbishedCondition"))
        self.assertEqual(self.price(product(10, seller={"name": "Other Shop"})).seller, "Other Shop")

    def test_price_texts(self):
        for text, value in (("1299", 1299), ("1,299", 1299), ("1.299,50", "1299.5"), ("1 299,5", "1299.5"), ("1'299.00", 1299), ("$1,234,567.89", "1234567.89"), ("12,5", "12.5"),
                            ("1299.0000", 1299), ("49.0000", 49), ("USD 5", 5), ("5\u00a0\u20ac", 5), (7, 7), (Decimal("1.299"), "1.299"), ("1.299.000", 1299000)):
            self.assertEqual(amount(text, "EUR"), Decimal(value), text)
        for bad in ("1.299", "10-20", "10 - 20", "", "free", "-5", -5, 0, True, None, [1], {"a": 1}, "1,2,3", "1.2.3", "1,299,99", "NaN", "1e5", "9" * 39, 10**400,
                    Decimal("1e999"), Decimal("NaN"), "\u0661\u0662", "1.299.99"):
            self.assertIsNone(amount(bad, "EUR"), bad)
        self.assertIsNone(amount("1,299", "KWD"))

    def test_hostile_blocks(self):
        good = product(10)
        for bad in ("{", "[" * 100_000, '{"a":' * 50_000, "NaN", '{"price": Infinity}', "1" * 6_000, "1e99999999999999999999999", "null", '"x"', "[[[[]]]]",
                    '{"@graph": null, "@type": {"a": 1}, "offers": 7}', '{"@type":"Product","offers":[null,1,"x",{"price":{"a":1}}]}', '{"@id":["x"],"@type":"Product"}'):
            self.assertEqual(self.price(bad, good).price, 10, bad[:30])
        loop = {"@graph": [{"@id": "#a", "@type": "Product", "offers": {"@id": "#a"}}]}
        self.refused(loop)

    def test_hostile_pages_are_fast(self):
        start = time.perf_counter()
        for html in ("<script " * 300_000, "<!--" * 500_000, '<script type="application/ld+json">' * 80_000, "<script>" + "<" * 2_000_000,
                     page([product(i + 1) for i in range(30_000)]), page({"@graph": [[[]] * 1000] * 1000})):
            with self.assertRaises(NoPrice):
                find_offer(html, "USD")
        self.assertLess(time.perf_counter() - start, 6)

    def test_only_real_scripts_count(self):
        self.assertEqual(blocks('<!-- <script type="application/ld+json">1</script> --><script>2</script><SCRIPT id=a type=application/ld+json>3</SCRIPT>'), ["3"])


class Addresses(unittest.TestCase):
    def test_special_addresses(self):
        for a in ("127.0.0.1", "10.1.2.3", "172.16.0.1", "192.168.1.1", "169.254.169.254", "100.64.0.1", "0.0.0.0", "224.0.0.1", "255.255.255.255", "::1", "::", "fe80::1%eth0",
                  "fc00::1", "fec0::1", "ff02::1", "::ffff:127.0.0.1", "::ffff:10.0.0.1", "64:ff9b::a00:1", "2002:7f00:1::1", "2001:db8::1", "198.18.0.1", "192.0.2.1"):
            self.assertFalse(is_public(a), a)
        for a in ("8.8.8.8", "2606:4700:4700::1111", "::ffff:8.8.8.8"):
            self.assertTrue(is_public(a), a)

    def test_address_forms(self):
        self.assertEqual(split_url("https://Shop.Example.com/a?b=1#c"), ("shop.example.com", "/a?b=1"))
        for bad in ("http://shop.example.com/", "https://127.0.0.1/", "https://2130706433/", "https://0x7f.1/", "https://[::1]/", "https://localhost/", "https://u:p@shop.example.com/",
                    "https://shop.example.com:8443/", "https://shop.example.com/a b", "https://shop.example.com/\r\nX: y", "file:///etc/passwd", "", "https://shop.example.com/ok/../private",
                    "https://shop.example.com/ok/%2E%2e/private", "https://shop.example.com/a\\b", "https://[bad/", "https://sh\u00f6p.example.com/", "https://shop.example.com:x/"):
            with self.assertRaises(FetchError, msg=bad):
                split_url(bad)

    def test_refuse_list(self):
        for h in ("www.amazon.com", "amazon.co.uk", "smile.amazon.de", "www.ebay.com", "ebay.us", "a.co", "amzn.to", "www.walmart.com", "www.etsy.com", "www.bestbuy.com"):
            self.assertTrue(forbidden(h), h)
        self.assertFalse(forbidden("shop.example.com") or forbidden("amazonas-tea.example"))

    def test_retry_after(self):
        self.assertEqual([retry_days(x) for x in ("", "60", "86400", "86401", "soon", "-5", "9" * 50)], [0, 1, 1, 2, 0, 0, 0])


CONFIG = {"sources": {"bestbuy": {"terms_checked": TODAY}}, "shops": {"shop.example.com": {"terms_checked": TODAY, "keep_prices_days": 400}},
          "companies": [{"ticker": "EXMPL", "products": [{"key": "a", "role": "own", "bestbuy": "1", "page": "https://shop.example.com/a"}]}]}


class ConfigFile(unittest.TestCase):
    def changed(self, **new):
        return parse(CONFIG | new, TODAY)

    def test_retention_by_source_and_shop(self):
        c = self.changed()
        self.assertEqual((c.hours("bestbuy", ("EXMPL", "a")), c.hours("pages", ("EXMPL", "a")), c.hours("pages", ("GONE", "a"))), (72, 9600, 72))

    def test_terms_must_be_confirmed(self):
        for t in ({}, {"terms_checked": "yes"}, {"terms_checked": TODAY + dt.timedelta(1)}, {"terms_checked": True}, {"terms_checked": dt.datetime(2028, 1, 1)}):
            for bad in ({"shops": {"shop.example.com": t}}, {"sources": {"bestbuy": t}}, {"shops": {}}):
                with self.assertRaises(ConfigError):
                    self.changed(**bad)

    def test_forbidden_shops_are_refused_even_with_terms(self):
        for host in ("www.amazon.com", "www.ebay.com"):
            with self.assertRaisesRegex(ConfigError, "refused"):
                self.changed(shops={host: {"terms_checked": TODAY}})
            with self.assertRaisesRegex(ConfigError, "refused"):
                self.changed(companies=[{"ticker": "X", "products": [{"key": "a", "role": "own", "page": f"https://{host}/dp/1"}]}])

    def test_mistakes_are_refused(self):
        def one(**p):
            return {"companies": [{"ticker": "X", "products": [{"key": "a", "role": "own", "bestbuy": "1"} | p]}]}
        for bad in (one(bestbuy="1) or (sku>0"), one(ebay="123"), one(amazon="b0"), one(role="both"), one(key="A b"), one(currency="usd"), one(price=5), {"source": {}},
                    {"sources": {"walmart": {"terms_checked": TODAY}}}, {"companies": CONFIG["companies"] * 2}, {"sources": 5}):
            with self.assertRaises(ConfigError, msg=bad):
                self.changed(**bad)

    def test_example_file(self):
        path = pathlib.Path(__file__).parents[1] / "example.toml"
        c = load(path, dt.date(2026, 12, 29))
        self.assertTrue(c.example)
        self.assertIn("EXAMPLE", path.read_text(encoding="utf-8").splitlines()[0])
        self.assertEqual(tomllib.loads(path.read_text(encoding="utf-8"))["companies"][0]["ticker"], "EXMPL")


class Store(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = os.path.join(folder.name, "x", "history.jsonl")

    def lines(self):
        return pathlib.Path(self.path).read_text(encoding="utf-8").splitlines(True)

    def test_any_change_is_noticed(self):
        h = History(self.path)
        h.append([{"kind": "day", "v": 1}, {"kind": "day", "v": 2}])
        h.append([{"kind": "day", "v": 3}])
        self.assertEqual(History(self.path).entries, h.entries)
        a, b, c = self.lines()
        for tampered in ([a.replace('"v": 1', '"v": 9'), b, c], [b, c], [a, c], [a, c, b], [a, b, c[:-1]], [a, b, c[:20]], [a, "\n", b, c], [a, b, "[]\n"]):
            pathlib.Path(self.path).write_text("".join(tampered), encoding="utf-8")
            with self.assertRaises(Broken):
                History(self.path)
        pathlib.Path(self.path).write_text(a + b, encoding="utf-8")
        self.assertNotEqual(History(self.path).head, h.head)  # a cut end is only visible against a head noted elsewhere

    def test_prices_are_erased_on_time(self):
        now, item = dt.datetime(2028, 12, 15, 6, tzinfo=UTC), ("X", "a")
        w = WorkingFile(self.path, lambda source, item: 72)
        w.remember("s", item, now, Offer(123.45, "USD"))
        w.save()
        w = WorkingFile(self.path, lambda source, item: 72)
        w.erase_expired(now + dt.timedelta(hours=71))
        self.assertEqual(w.prices("s", item), {now.date(): (123.45, "USD")})
        w.erase_expired(now + dt.timedelta(hours=72))
        w.save()
        self.assertNotIn("123.45", self.lines()[0])
        if os.name == "posix":
            self.assertEqual(os.stat(self.path).st_mode & 0o777, 0o600)

    def test_one_collector_at_a_time(self):
        with only_one(self.path):
            with self.assertRaises(Broken), only_one(self.path):
                pass
        with only_one(self.path):
            pass


if __name__ == "__main__":
    unittest.main()
