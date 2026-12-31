"""Best Buy Products API. The key has to travel in the address, so addresses never appear in messages. Sources: docs/SHOPWATCH.md."""
from urllib.parse import quote

from ..application.ports import Answer
from .api import Api, Stopped, as_objects, in_groups, offer

HOST = "https://api.bestbuy.com"
SKUS_PER_REQUEST = 50
PAGE_SIZE = 100
MOST_PAGES = 20


class BestBuy:
    name, retry_same_day = "bestbuy", True

    def __init__(self, web, pace, key, apart=1.0, page_size=PAGE_SIZE):
        self._api, self._key, self._page_size = Api(web, pace, apart), key, page_size

    def prices(self, wanted):
        answer = Answer()
        try:
            for group in in_groups(wanted, SKUS_PER_REQUEST):
                by_sku = {w.id: w for w in group}
                for product in self._products(sorted(by_sku)):
                    w, found = by_sku.get(str(product.get("sku"))), parse(product)
                    if w and found and found.currency == w.currency:
                        answer.offers[w.item] = found
        except Stopped as e:
            answer.notes.append(str(e))
        return answer

    def _products(self, skus):
        page, pages = 1, 1
        while page <= min(pages, MOST_PAGES):
            data = self._api.call(f"{HOST}/v1/products(sku%20in({','.join(skus)}))?format=json&show=sku,regularPrice,salePrice"
                                  f"&pageSize={self._page_size}&page={page}&apiKey={quote(self._key.reveal(), safe='')}")
            products, total = data.get("products"), data.get("totalPages")
            if not isinstance(products, list):
                raise Stopped("api.bestbuy.com: no product list in the answer")
            yield from as_objects(products)
            pages = total if isinstance(total, int) else 1
            page += 1


def parse(product):
    return offer(product.get("salePrice"), "USD", product.get("regularPrice"), None)
