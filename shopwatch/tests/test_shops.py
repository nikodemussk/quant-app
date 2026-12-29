"""The sources and the whole program against a local server. No real shop is ever contacted."""
import base64
import datetime as dt
import json
import os
import pathlib
import shutil
import ssl
import subprocess
import tempfile
import time
import unittest
from urllib.parse import parse_qs, unquote, urlsplit

from ..__main__ import main
from ..adapters import net
from ..adapters.amazon import Amazon
from ..adapters.api import Secret
from ..adapters.bestbuy import BestBuy
from ..adapters.ebay import Ebay
from ..adapters.net import FetchError
from ..adapters.pages import Pages
from ..adapters.store import WorkingFile
from ..application.collect import collect
from ..application.ports import Answer, Wanted
from ..application.report import report
from ..domain.basket import Company, Offer, Product
from .local_shops import LocalShops

NOW = dt.datetime(2028, 12, 15, 6, tzinfo=dt.timezone.utc)
SHOP = "shop.example.com"
KEY, SECRET, TOKEN = "k3y-VERY-private", "s3cret+/=VERY", "t0ken-VERY-private"


def reply(data, status=200, **headers):
    return status, {k.replace("_", "-"): v for k, v in headers.items()}, data if isinstance(data, bytes) else json.dumps(data).encode()


def html(price, list_price=None, **offer):
    spec = [{"priceType": "https://schema.org/ListPrice", "price": list_price, "priceCurrency": "USD"}] if list_price else []
    data = {"@type": "Product", "offers": {"price": price, "priceCurrency": "USD", "priceSpecification": spec, **offer}}
    return 200, {}, f'<script type="application/ld+json">{json.dumps(data)}</script>'.encode()


def want(*ids, currency="USD"):
    return [Wanted(("X", f"p{n}"), i, currency) for n, i in enumerate(ids)]


class Base(unittest.TestCase):
    def setUp(self):
        self.shops = LocalShops()
        self.addCleanup(self.shops.close)

    def route(self, host, path, answer):
        self.shops.routes[host, path] = answer


class SafeRequests(Base):
    def refused(self, text, url=f"https://{SHOP}/a", web=None, **kw):
        with self.assertRaisesRegex(FetchError, text):
            (web or self.shops.web()).request(url, **kw)

    def test_private_addresses_are_never_connected_to(self):
        for addresses in (["127.0.0.1"], ["8.8.8.8", "10.0.0.5"], ["169.254.169.254"], ["::1"], []):
            self.shops.names[SHOP] = addresses
            self.refused("private")
        self.assertEqual(self.shops.opened, [])

    def test_dns_rebinding(self):
        """The name changes to a private address after the check. The connection goes to the checked one, and the next request is refused."""
        answers = iter([["8.8.8.8"], ["127.0.0.1"]])
        self.shops.names[SHOP] = lambda: next(answers)
        self.route(SHOP, "/a", (200, {}, b"ok"))
        self.assertEqual(self.shops.web().request(f"https://{SHOP}/a").body, b"ok")
        self.refused("private")
        self.assertEqual(self.shops.opened, ["8.8.8.8"])

    def test_size_time_and_broken_answers(self):
        self.route(SHOP, "/a", (200, {}, b"x" * 200_000))
        self.refused("larger", limit=100_000)
        self.assertEqual(len(self.shops.web().request(f"https://{SHOP}/a", limit=100_000, cut=True).body), 100_000)
        self.route(SHOP, "/a", (200, {"Content-Length": "500", "Connection": "close"}, b"short"))
        self.refused("broke off|too slow", web=self.shops.web(total_seconds=1))
        self.route(SHOP, "/a", (200, {"Content-Encoding": "gzip"}, b"\x1f\x8b"))
        self.refused("compressed")

        def drip(handler, _):
            handler.wfile.write(b"HTTP/1.1 200 OK\r\n\r\n")
            for _ in range(100):
                time.sleep(0.02)
                try:
                    handler.wfile.write(b"x")
                except OSError:
                    break
            return None, None, None
        self.route(SHOP, "/a", drip)
        start = time.perf_counter()
        self.refused("too slow", web=self.shops.web(total_seconds=0.2))
        self.assertLess(time.perf_counter() - start, 1.5)

    def test_our_name_is_honest(self):
        self.route(SHOP, "/a", (200, {}, b""))
        self.shops.web().request(f"https://{SHOP}/a")
        headers = self.shops.seen[0][3]
        self.assertEqual((headers["User-Agent"], headers["Host"]), (net.USER_AGENT, SHOP))
        self.assertNotIn("Cookie", headers)
        self.assertNotIn("@", net.USER_AGENT)

    @unittest.skipUnless(shutil.which("openssl"), "needs openssl")
    def test_an_untrusted_certificate_is_refused(self):
        with tempfile.TemporaryDirectory() as folder:
            cert, key = os.path.join(folder, "c.pem"), os.path.join(folder, "k.pem")
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", f"/CN={SHOP}", "-addext", f"subjectAltName=DNS:{SHOP}",
                            "-keyout", key, "-out", cert], check=True, capture_output=True)
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(cert, key)
            self.route(SHOP, "/a", (200, {}, b"ok"))
            server = LocalShops()
            self.addCleanup(server.close)
            server.server.socket = context.wrap_socket(server.server.socket, server_side=True)
            server.routes[SHOP, "/a"] = (200, {}, b"ok")

            def opener(trust):
                def go(_, host):
                    raw = net.socket.create_connection(server.server.server_address, timeout=5)
                    return (ssl.create_default_context(cafile=trust)).wrap_socket(raw, server_hostname=host)
                return go
            self.refused("certificate", web=net.Web(self.shops.resolve, opener(None)))
            self.assertEqual(net.Web(self.shops.resolve, opener(cert)).request(f"https://{SHOP}/a").body, b"ok")
            self.refused("certificate", "https://other.example.com/a", net.Web(self.shops.resolve, opener(cert)))


class ShopPages(Base):
    def setUp(self):
        super().setUp()
        self.away = {}
        self.route(SHOP, "/robots.txt", (404, {}, b""))

    def prices(self, *paths, shops=(SHOP,), today=NOW.date()):
        self.source = Pages(self.shops.web(), self.shops.pace(), shops, self.away, today)
        return self.source.prices(want(*[p if p.startswith("https:") else f"https://{SHOP}{p}" for p in paths]))

    def test_robots_first_and_ten_seconds_apart(self):
        self.route(SHOP, "/a", html(80, 100))
        self.route(SHOP, "/b", html(50))
        answer = self.prices("/a", "/b")
        self.assertEqual(answer.offers, {("X", "p0"): Offer(80, "USD", 100), ("X", "p1"): Offer(50, "USD")})
        self.assertEqual(self.shops.paths(SHOP), ["/robots.txt", "/a", "/b"])
        self.assertEqual(self.shops.slept, [10, 10])

    def test_crawl_delay_and_forbidden_paths(self):
        self.route(SHOP, "/robots.txt", (200, {}, b"User-agent: *\nCrawl-delay: 45\nDisallow: /private"))
        self.route(SHOP, "/a", html(80))
        answer = self.prices("/private/x", "/a")
        self.assertEqual(self.shops.paths(SHOP), ["/robots.txt", "/a"])
        self.assertEqual(self.shops.slept, [45])
        self.assertIn("robots.txt forbids", answer.notes[0])
        self.route(SHOP, "/robots.txt", (200, {}, b"User-agent: shopwatch\nCrawl-delay: 86400"))
        self.assertEqual(self.prices("/a").offers, {})

    def test_unreadable_robots_means_nothing_is_fetched(self):
        for bad in ((500, {}, b""), (503, {}, b""), (403, {}, b""), (429, {}, b""), (302, {"Location": "/robots.txt"}, b""), (302, {"Location": "http://shop.example.com/r"}, b""),
                    (302, {"Location": "https://www.amazon.com/robots.txt"}, b"")):
            self.shops.seen.clear()
            self.away.clear()
            self.route(SHOP, "/robots.txt", bad)
            self.route(SHOP, "/a", html(80))
            self.assertEqual(self.prices("/a", "/a?2").offers, {}, bad[0])
            self.assertEqual(set(self.shops.paths(SHOP)), {"/robots.txt"})
            self.assertEqual(self.shops.paths("www.amazon.com"), [])
        self.shops.names[SHOP] = ["10.0.0.1"]
        self.assertEqual(self.prices("/a").offers, {})

    def test_robots_may_live_elsewhere(self):
        self.route(SHOP, "/robots.txt", (301, {"Location": "https://cdn.example.com/robots.txt"}, b""))
        self.route("cdn.example.com", "/robots.txt", (200, {}, b"User-agent: *\nDisallow: /a"))
        self.route(SHOP, "/a", html(80))
        self.assertEqual(self.prices("/a").offers, {})
        self.assertEqual(self.shops.paths(SHOP), ["/robots.txt"])

    def test_refusal_ends_the_pass_and_is_remembered(self):
        for status, header, days in ((429, {}, 1), (403, {}, 7), (429, {"Retry-After": "200000"}, 3), (429, {"Retry-After": "99999999"}, 30)):
            self.away.clear()
            self.shops.seen.clear()
            self.route(SHOP, "/a", (status, header, b"<h1>are you a robot?</h1>"))
            self.route(SHOP, "/b", html(50))
            self.assertEqual(self.prices("/a", "/b").offers, {})
            self.assertEqual(self.shops.paths(SHOP), ["/robots.txt", "/a"])
            until = NOW.date() + dt.timedelta(days)
            self.assertEqual(self.away, {SHOP: until.isoformat()})
            self.prices("/b", today=until - dt.timedelta(1))
            self.assertEqual(self.shops.paths(SHOP), ["/robots.txt", "/a"])  # not even robots.txt
        self.assertEqual(len(self.prices("/b", today=until).offers), 1)

    def test_redirects_are_checked_like_first_addresses(self):
        self.route(SHOP, "/robots.txt", (200, {}, b"User-agent: *\nDisallow: /private"))
        self.shops.names["inside.example.com"] = ["192.168.0.10"]
        self.route("inside.example.com", "/robots.txt", (200, {}, b""))
        self.route("free.example.com", "/a", html(1))
        for target in ("https://169.254.169.254/latest/meta-data", "https://inside.example.com/a", "http://shop.example.com/b", "https://www.ebay.com/itm/1", "https://free.example.com/a",
                       "/private/x", "/loop", "https://[::1]/", "file:///etc/passwd", ""):
            self.shops.opened.clear()
            self.shops.seen.clear()
            self.route(SHOP, "/loop", (302, {"Location": target}, b""))
            self.assertEqual(self.prices("/loop", shops=(SHOP, "inside.example.com")).offers, {}, target)
            self.assertEqual({h for h, *_ in self.shops.seen}, {SHOP}, target)
            self.assertNotIn("/private/x", self.shops.paths(SHOP))
            self.assertLessEqual(len(self.shops.seen), 7)
        self.route(SHOP, "/moved", (301, {"Location": "https://www.shop.example.com/new"}, b""))
        self.route("www.shop.example.com", "/new", html(33))
        self.assertEqual(self.prices("/moved", shops=(SHOP, "www.shop.example.com")).offers["X", "p0"].price, 33)
        self.assertIn("/robots.txt", self.shops.paths("www.shop.example.com"))

    def test_bad_pages_cost_only_themselves(self):
        self.route(SHOP, "/big", (200, {}, b"x" * (net.PAGE_LIMIT + 1)))
        self.route(SHOP, "/evil", (200, {}, b'<script type="application/ld+json">' + b"[" * 1_000_000 + b"</script>\xff\xfe"))
        self.route(SHOP, "/good", html(5))
        answer = self.prices("/big", "/evil", "/gone", "/good")
        self.assertEqual(list(answer.offers), [("X", "p3")])
        self.assertEqual(len(answer.notes), 3)


class OfficialApis(Base):
    def setUp(self):
        super().setUp()
        self.items = {}
        self.route("api.ebay.com", "/identity/v1/oauth2/token", self.ebay_token)
        self.route("api.bestbuy.com", "/v1/products(sku%20in(1,2,3))", self.bestbuy)
        self.route("api.amazon.com", "/auth/o2/token", self.amazon_token)
        self.route("creatorsapi.amazon", "/catalog/v1/getItems", self.amazon)

    def ebay(self, *ids):
        for i in ids:
            self.route("api.ebay.com", "/buy/browse/v1/item/" + i.replace("|", "%7C"), self.ebay_item)
        return Ebay(self.shops.web(), self.shops.pace(), Secret(KEY), Secret(SECRET)).prices(want(*ids))

    def ebay_token(self, handler, body):
        good = handler.headers["Authorization"] == "Basic " + base64.b64encode(f"{KEY}:{SECRET}".encode()).decode()
        form = parse_qs(body.decode())
        good &= form == {"grant_type": ["client_credentials"], "scope": ["https://api.ebay.com/oauth/api_scope"]} and handler.command == "POST"
        return reply({"access_token": TOKEN, "expires_in": 7200, "token_type": "Application Access Token"} if good else {"error": KEY}, 200 if good else 401)

    def ebay_item(self, handler, _):
        if handler.headers["Authorization"] != "Bearer " + TOKEN or handler.headers["X-EBAY-C-MARKETPLACE-ID"] != "EBAY_US":
            return reply({}, 401)
        item = self.items.get(unquote(handler.path).rsplit("/", 1)[1])
        return reply(item) if item else reply({"errors": [{"errorId": 11001}]}, 404)

    def listing(self, item_id, value, before=None, seller="brand", **more):
        price = {"value": value, "currency": "USD"}
        self.items[item_id] = {"itemId": item_id, "price": price, "seller": {"username": seller}, "conditionId": "1000", "buyingOptions": ["FIXED_PRICE"]} | (
            {"marketingPrice": {"originalPrice": {"value": before, "currency": "USD"}, "discountPercentage": "20"}} if before else {}) | more

    def test_ebay(self):
        ids = [f"v1|10000000000{n}|0" for n in range(7)]
        self.listing(ids[0], "80.00", "100.00")
        self.listing(ids[1], "50.00")
        self.listing(ids[2], "9.00", buyingOptions=["AUCTION"])
        self.listing(ids[3], "9.00", conditionId="3000")
        self.listing(ids[4], "nan")
        self.listing(ids[5], "7", seller=None)
        answer = self.ebay(*ids)
        self.assertEqual(answer.offers, {("X", "p0"): Offer(80, "USD", 100, "brand"), ("X", "p1"): Offer(50, "USD", 50, "brand"), ("X", "p5"): Offer(7, "USD", 7, "unknown seller")})
        self.assertEqual(self.shops.paths("api.ebay.com").count("/identity/v1/oauth2/token"), 1)
        self.assertEqual(answer.notes, [])

    def test_ebay_stops_at_429_and_at_bad_credentials(self):
        ids = ["v1|100000000001|0", "v1|100000000002|0", "v1|100000000003|0"]
        self.listing(ids[0], "80.00")
        self.shops.routes["api.ebay.com", "/buy/browse/v1/item/v1%7C100000000001%7C0"] = self.ebay_item
        source = Ebay(self.shops.web(), self.shops.pace(), Secret(KEY), Secret(SECRET))
        for i, answer in zip(ids, (self.ebay_item, reply({}, 429), self.ebay_item)):
            self.route("api.ebay.com", "/buy/browse/v1/item/" + i.replace("|", "%7C"), answer)
        answer = source.prices(want(*ids))
        self.assertEqual(len(answer.offers), 1)
        self.assertIn("429", answer.notes[0])
        self.assertEqual(len(self.shops.seen), 3)
        self.shops.seen.clear()
        bad = Ebay(self.shops.web(), self.shops.pace(), Secret("wrong-key"), Secret(SECRET)).prices(want(*ids))
        self.assertEqual((bad.offers, len(self.shops.seen)), ({}, 1))
        self.assertNotIn("wrong-key", str(bad.notes))

    def bestbuy(self, handler, _):
        query = parse_qs(urlsplit(handler.path).query)
        if query["apiKey"] != [KEY]:
            return reply({"error": query["apiKey"]}, 403)
        products = [{"sku": 1, "regularPrice": 100.0, "salePrice": 75.0}, {"sku": 2, "regularPrice": 20.0, "salePrice": 20.0}, {"sku": 3, "salePrice": "x"}]
        page, size = int(query["page"][0]), int(query["pageSize"][0])
        return reply({"totalPages": -(-len(products) // size), "products": products[(page - 1) * size:page * size]})

    def test_bestbuy_paging(self):
        answer = BestBuy(self.shops.web(), self.shops.pace(), Secret(KEY), page_size=1).prices(want("1", "2", "3"))
        self.assertEqual(answer.offers, {("X", "p0"): Offer(75, "USD", 100), ("X", "p1"): Offer(20, "USD", 20)})
        self.assertEqual(len(self.shops.seen), 3)
        self.assertEqual(self.shops.slept, [1, 1])

    def test_bestbuy_key_never_shows(self):
        for status in (403, 500, 302):
            self.route("api.bestbuy.com", "/v1/products(sku%20in(1,2,3))", reply({"message": KEY}, status, Location=f"https://evil.example.com/?k={KEY}"))
            source = BestBuy(self.shops.web(), self.shops.pace(), Secret(KEY))
            answer = source.prices(want("1", "2", "3"))
            self.assertNotIn(KEY, str(answer) + repr(vars(source)))
            self.assertIn(str(status), answer.notes[0])
        self.assertEqual({h for h, *_ in self.shops.seen}, {"api.bestbuy.com"})

    def amazon_token(self, _, body):
        good = json.loads(body) == {"grant_type": "client_credentials", "client_id": KEY, "client_secret": SECRET, "scope": "creatorsapi::default"}
        return reply({"access_token": TOKEN} if good else {}, 200 if good else 400)

    def amazon(self, handler, body):
        asked = json.loads(body)
        if handler.headers["Authorization"] != "Bearer " + TOKEN or handler.headers["x-marketplace"] != "www.amazon.com" or len(asked["itemIds"]) > 10:
            return reply({}, 401)

        def listing(price, before, merchant, winner):
            saving = {"savingBasis": {"money": {"amount": before, "currency": "USD"}, "savingBasisType": "LIST_PRICE"}} if before else {}
            return {"isBuyBoxWinner": winner, "merchantInfo": {"name": merchant}, "condition": {"value": "New"}, "price": {"money": {"amount": price, "currency": "USD"}, **saving}}
        offers = {"B000000001": [listing(5, None, "Cheap", False), listing(60, 80, "Amazon.com", True)], "B000000002": [listing(30, None, "Third Party", True)]}
        return reply({"itemsResult": {"items": [{"asin": a, "offersV2": {"listings": offers.get(a, [])}} for a in asked["itemIds"]]}})

    def test_amazon(self):
        ids = [f"B{n:09d}" for n in range(1, 13)]
        answer = Amazon(self.shops.web(), self.shops.pace(), Secret(KEY), Secret(SECRET), Secret("tag-20")).prices(want(*ids))
        self.assertEqual(answer.offers, {("X", "p0"): Offer(60, "USD", 80, "Amazon.com"), ("X", "p1"): Offer(30, "USD", 30, "Third Party")})
        self.assertEqual(len(self.shops.paths("creatorsapi.amazon")), 2)  # ten at a time

    def test_malformed_answers(self):
        for bad in (b"", b"[]", b"[" * 100_000, b'{"access_token": 5}', b'{"access_token": "a\\r\\nX: y"}'):
            self.route("api.ebay.com", "/identity/v1/oauth2/token", reply(bad))
            self.assertEqual(self.ebay("v1|100000000001|0").offers, {})
        for bad in ({}, {"itemsResult": []}, {"itemsResult": {"items": [None, {"asin": "B000000001", "offersV2": {"listings": [1, {"isBuyBoxWinner": True, "price": 5}]}}]}}):
            self.route("creatorsapi.amazon", "/catalog/v1/getItems", reply(bad))
            self.assertEqual(Amazon(self.shops.web(), self.shops.pace(), Secret(KEY), Secret(SECRET), Secret("t")).prices(want("B000000001")).offers, {})


def config(products=12, shop="keep_prices_days = 400", extra=""):
    text = f'[shops."{SHOP}"]\nterms_checked = 2028-12-01\n{shop}\n{extra}\n[[companies]]\nticker = "EXMPL"\n'
    return text + "".join(f'[[companies.products]]\nkey = "p{n}"\nrole = "own"\npage = "https://{SHOP}/{n}"\n' for n in range(products))


class WholeProgram(Base):
    def setUp(self):
        super().setUp()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.data, self.env = pathlib.Path(folder.name), {}
        (self.data / "config.toml").write_text(config(), encoding="utf-8")
        self.route(SHOP, "/robots.txt", (404, {}, b""))
        self.shop_prices([100.0] * 12)

    def shop_prices(self, prices, list_price=100):
        for n, p in enumerate(prices):
            self.route(SHOP, f"/{n}", html(p, list_price))

    def run_it(self, command, day=0):
        lines = []
        self.code = main([command, "--data", str(self.data)], self.env, self.shops.web(), self.shops.pace(), NOW + dt.timedelta(day), lines.append)
        return "\n".join(lines)

    def history(self):
        return [json.loads(x) for x in (self.data / "history.jsonl").read_text(encoding="utf-8").splitlines()]

    def test_two_days(self):
        self.assertIn("12 of 12", self.run_it("collect"))
        self.shop_prices([80.0] * 6 + [100.0] * 6)
        self.run_it("collect", 1)
        basket, first, second = self.history()
        self.assertEqual((basket["kind"], first["list"]["share"], second["list"]["share"], second["list"]["mean_depth"]), ("basket", 0, 0.5, 0.1))
        self.assertAlmostEqual(second["link"]["ratio"], 0.8 ** 0.5, 5)
        self.assertIsNone(second["yoy"])
        shown = self.run_it("report", 1)
        for text in ("Untested hypothesis", "not enough data", "50% of 12", "chained daily, may drift): -10.6%", second["hash"]):
            self.assertIn(text, shown)

    def test_third_party_sellers_are_counted_and_left_out(self):
        self.shop_prices([80.0] * 12)
        self.route(SHOP, "/0", html(10, 100, seller={"@type": "Organization", "name": "Someone Else"}))
        self.run_it("collect")
        day = self.history()[-1]
        self.assertEqual((day["seen"], day["third_party"], day["list"]["mean_depth"]), (11, 1, 0.2))

    def test_once_a_day_even_after_a_failure(self):
        self.route(SHOP, "/robots.txt", (500, {}, b""))
        self.run_it("collect")
        self.assertIn("already tried today", self.run_it("collect"))
        self.assertEqual(len(self.shops.seen), 1)
        self.route(SHOP, "/robots.txt", (404, {}, b""))
        self.run_it("collect", 1)
        self.assertIn("already collected today", self.run_it("collect", 1))
        self.assertEqual(len(self.shops.seen), 14)

    def test_published_history_holds_no_single_price_id_or_address(self):
        self.shop_prices([73.31 + n for n in range(12)])
        self.run_it("collect")
        text = (self.data / "history.jsonl").read_text(encoding="utf-8")
        for secret in ("73.31", "79.31", "https", SHOP):
            self.assertNotIn(secret, text)

    def test_prices_are_erased_by_every_command(self):
        (self.data / "config.toml").write_text(config(shop=""), encoding="utf-8")
        self.shop_prices([73.31] * 12)
        self.run_it("collect")
        self.assertIn("73.31", (self.data / "working.json").read_text(encoding="utf-8"))
        self.run_it("report", 3)
        self.assertNotIn("73.31", (self.data / "working.json").read_text(encoding="utf-8"))

    def test_edited_history_stops_the_program(self):
        self.run_it("collect")
        path = self.data / "history.jsonl"
        path.write_text(path.read_text(encoding="utf-8").replace('"seen": 12', '"seen": 11'), encoding="utf-8")
        self.assertIn("hash chain", self.run_it("collect", 1))
        self.assertEqual(self.code, 2)
        self.assertEqual(len(self.shops.seen), 13)

    def test_without_keys_or_terms_nothing_is_contacted(self):
        products = '[[companies.products]]\nkey = "x"\nrole = "own"\nebay = "v1|100000000001|0"\nbestbuy = "1"\namazon = "B000000001"\n'
        (self.data / "config.toml").write_text(config(0) + products, encoding="utf-8")
        shown = self.run_it("check")
        for name in ("ebay: off", "bestbuy: off", "amazon: off", "pages: off", "QA_SHOP_EBAY_CLIENT_SECRET", "terms_checked"):
            self.assertIn(name, shown)
        self.assertIn("no source is on", self.run_it("collect"))
        self.env = {v: KEY for v in ("QA_SHOP_AMAZON_CREDENTIAL_ID", "QA_SHOP_AMAZON_CREDENTIAL_SECRET", "QA_SHOP_AMAZON_PARTNER_TAG")}
        text = config(0, extra="[sources.amazon]\nterms_checked = 2028-12-01") + products
        (self.data / "config.toml").write_text(text, encoding="utf-8")
        self.assertIn("written_permission", self.run_it("check"))
        self.assertIn("no source is on", self.run_it("collect"))
        self.assertEqual((self.shops.seen, self.shops.opened), ([], []))

    def test_secrets_never_show(self):
        self.env = {"QA_SHOP_BESTBUY_API_KEY": KEY, "QA_SHOP_EBAY_CLIENT_ID": KEY + "2", "QA_SHOP_EBAY_CLIENT_SECRET": SECRET}
        extra = "[sources.bestbuy]\nterms_checked = 2028-12-01\n[sources.ebay]\nterms_checked = 2028-12-01\nwritten_permission = \"test\""
        product = '[[companies.products]]\nkey = "x"\nrole = "own"\nebay = "v1|100000000001|0"\nbestbuy = "1"\n'
        (self.data / "config.toml").write_text(config(extra=extra) + product, encoding="utf-8")
        self.route("api.bestbuy.com", "/v1/products(sku%20in(1))", reply({"m": KEY}, 403))
        self.route("api.ebay.com", "/identity/v1/oauth2/token", reply({"m": SECRET}, 401))
        shown = "".join(self.run_it(c) for c in ("check", "collect", "report"))
        self.assertIn("bestbuy: on", shown)
        self.assertIn("status 401", shown)
        stored = "".join(p.read_text(encoding="utf-8") for p in self.data.iterdir())
        for secret in (KEY, SECRET, base64.b64encode(f"{KEY}2:{SECRET}".encode()).decode()):
            self.assertNotIn(secret, shown + stored)

    def test_example_config_is_refused(self):
        shutil.copy(pathlib.Path(__file__).parents[1] / "example.toml", self.data / "config.toml")
        self.assertIn("example", self.run_it("collect"))
        self.assertEqual(self.shops.seen, [])
        (self.data / "config.toml").unlink()
        self.assertIn("no config file", self.run_it("check"))


class LongRun(unittest.TestCase):
    def test_a_year_and_a_half_of_days(self):
        """The whole chain of use cases: list prices are doubled fiction all along; from day 470 on, real prices fall by a quarter for good."""
        class Memory:
            entries = []

            def append(self, records):
                self.entries += records

        class Desk(WorkingFile):
            def save(self):
                pass

        class Source:
            name, retry_same_day = "pages", False

            def prices(self, wanted):
                return Answer({w.item: Offer(price, "USD", 200) for w in wanted if (int(w.id) + day) % 11})  # some items are missing every day
        company = Company("X", tuple(Product(f"p{n}", "own", {"pages": str(n)}) for n in range(20)))
        desk, history, states = Desk("/nowhere/working.json", lambda *_: 24 * 400), Memory(), {}
        for day in range(540):
            price, now = (75 if day >= 470 else 100), NOW + dt.timedelta(day)
            collect([company], [Source()], desk, history, now)
            if day in (30, 300, 469, 480, 539):
                states[day] = report(history.entries, [company], desk, now.date())[0]
        self.assertEqual([s.status.state for s in states.values()], ["not enough data", "not comparable yet", "no warning", "no warning", "no warning"])
        last, early = states[539], states[480].last
        # Against the fictional list price the basket was always on sale, so the share cannot rise: the list measure stays silent, the price index does not.
        self.assertEqual((last.last["list"]["share"], states[300].last["list"]["share"], last.last["yoy"]["ratio"]), (1, 1, 0.75))
        self.assertAlmostEqual(last.quarter[1], 0.75)
        self.assertEqual((early["own"]["median_depth"], last.last["own"]["median_depth"]), (0.25, 0))  # the usual price has sunk to the new one


if __name__ == "__main__":
    unittest.main()
