"""Amazon Creators API (successor of the Product Advertising API). Never Amazon's own pages. Sources and open questions: docs/SHOPWATCH.md.

Its licence forbids aggregating or analysing the content without Amazon's prior written approval, so this source needs that approval in the config
as well as the credentials."""
import json

from ..application.ports import Answer
from .api import Api, Stopped, as_objects, at, in_groups, offer, text

URL = "https://creatorsapi.amazon/catalog/v1/getItems"
TOKEN_URLS = {"NA": "https://api.amazon.com/auth/o2/token", "EU": "https://api.amazon.co.uk/auth/o2/token", "FE": "https://api.amazon.co.jp/auth/o2/token"}
ITEMS_PER_REQUEST = 10
RESOURCES = ["offersV2.listings.price", "offersV2.listings.isBuyBoxWinner", "offersV2.listings.merchantInfo", "offersV2.listings.condition"]


class Amazon:
    name, retry_same_day = "amazon", True

    def __init__(self, web, pace, credential_id, credential_secret, partner_tag, marketplace="www.amazon.com", region="NA", apart=1.2):
        self._api, self._id, self._secret, self._tag = Api(web, pace, apart), credential_id, credential_secret, partner_tag
        self._marketplace, self._token_url = marketplace, TOKEN_URLS[region]

    def prices(self, wanted):
        answer = Answer()
        try:
            token = self._api.token(self._token_url, {"Content-Type": "application/json"}, json.dumps(
                {"grant_type": "client_credentials", "client_id": self._id.reveal(), "client_secret": self._secret.reveal(),
                 "scope": "creatorsapi::default"}))
            headers = {"Authorization": "Bearer " + token.reveal(), "x-marketplace": self._marketplace, "Content-Type": "application/json"}
            for group in in_groups(wanted, ITEMS_PER_REQUEST):
                by_asin = {w.id: w for w in group}
                data = self._api.call(URL, "POST", headers, json.dumps(
                    {"itemIds": sorted(by_asin), "itemIdType": "ASIN", "marketplace": self._marketplace, "partnerTag": self._tag.reveal(),
                     "resources": RESOURCES}))
                for item in as_objects(at(data, "itemsResult", "items")):
                    w, found = by_asin.get(str(item.get("asin"))), parse(item)
                    if w and found and found.currency == w.currency:
                        answer.offers[w.item] = found
        except Stopped as e:
            hint = "; Amazon also answers this when the Associates account has too few recent sales"
            answer.notes.append(str(e) + (hint if "status 403" in str(e) else ""))
        return answer


def parse(item):
    """The new-goods offer that wins the buy box, with the seller's name: most sellers are not Amazon."""
    for listing in as_objects(at(item, "offersV2", "listings")):
        if listing.get("isBuyBoxWinner") is True and at(listing, "condition", "value") in (None, "New"):
            now, before = at(listing, "price", "money"), at(listing, "price", "savingBasis", "money")
            if at(before, "currency") not in (None, at(now, "currency")):
                before = None
            merchant = at(listing, "merchantInfo", "name")
            return offer(at(now, "amount"), at(now, "currency"), at(before, "amount"), text(merchant) or "unknown seller")
    return None
