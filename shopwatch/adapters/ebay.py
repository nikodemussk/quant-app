"""eBay Browse API, one request per listing. Never eBay's own pages. Sources and open questions: docs/SHOPWATCH.md."""
import base64
from urllib.parse import quote, urlencode

from ..application.ports import Answer
from .api import Api, Stopped, at, offer, text

HOST = "https://api.ebay.com"
SCOPE = "https://api.ebay.com/oauth/api_scope"
DAILY_LIMIT = 4_000  # below the 5,000 a day that eBay is reported to allow
NEW = "1000"         # condition id


class Ebay:
    name, retry_same_day = "ebay", True

    def __init__(self, web, pace, client_id, client_secret, marketplace="EBAY_US", apart=0.5):
        self._api, self._id, self._secret, self._marketplace = Api(web, pace, apart), client_id, client_secret, marketplace

    def prices(self, wanted):
        answer = Answer()
        if len(wanted) > DAILY_LIMIT:
            answer.notes.append(f"only the first {DAILY_LIMIT} products are asked for, to stay inside the daily quota")
        try:
            headers = {"Authorization": "Bearer " + self._token().reveal(), "X-EBAY-C-MARKETPLACE-ID": self._marketplace}
            for w in wanted[:DAILY_LIMIT]:
                item = self._api.call(f"{HOST}/buy/browse/v1/item/{quote(w.id, safe='')}", headers=headers, absent=(404,))
                found = parse(item, w.id) if item else None
                if found and found.currency == w.currency:
                    answer.offers[w.item] = found
        except Stopped as e:
            answer.notes.append(str(e))
        return answer

    def _token(self):
        basic = base64.b64encode(f"{self._id.reveal()}:{self._secret.reveal()}".encode()).decode()
        return self._api.token(f"{HOST}/identity/v1/oauth2/token", {"Authorization": "Basic " + basic, "Content-Type": "application/x-www-form-urlencoded"},
                               urlencode({"grant_type": "client_credentials", "scope": SCOPE}))


def parse(item, wanted_id):
    """New goods at a fixed price only. `marketingPrice` is there when the seller marks the price down."""
    options = item.get("buyingOptions")
    if item.get("itemId") != wanted_id or not isinstance(options, list) or "FIXED_PRICE" not in options or item.get("conditionId") != NEW:
        return None
    seller = at(item, "seller", "username")
    currency, before = at(item, "price", "currency"), at(item, "marketingPrice", "originalPrice")
    if at(before, "currency") not in (None, currency):
        before = None
    return offer(at(item, "price", "value"), currency, at(before, "value"), text(seller) or "unknown seller")
