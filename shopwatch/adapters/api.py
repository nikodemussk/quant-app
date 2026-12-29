"""What the official APIs share: JSON calls that stop at the first refusal, OAuth tokens, and secrets that never show in text."""
import json
import math

from ..domain.basket import Offer
from .net import FetchError, split_url

ANSWER_LIMIT = 5_000_000


class Stopped(Exception):
    """The source refused or failed: no further request in this pass. The text names the host and a reason, nothing else."""


class Secret:
    """A credential that prints as stars."""

    def __init__(self, value):
        self._value = value

    def reveal(self):
        return self._value

    def __repr__(self):
        return "***"


class Api:
    """Calls to one shop's API. Redirects are not followed: they would carry the credentials along."""

    def __init__(self, web, pace, apart):
        self._web, self._pace, self._apart = web, pace, apart  # seconds between requests to a host

    def call(self, url, method="GET", headers=None, body=None, absent=()):
        """The JSON object of the answer; None for a status in `absent` (this product does not exist)."""
        host = split_url(url)[0]
        self._pace.wait(host, self._apart)
        try:
            answer = self._web.request(url, method, {"Accept": "application/json", **(headers or {})}, body, ANSWER_LIMIT)
        except FetchError as e:
            raise Stopped(str(e)) from None
        finally:
            self._pace.done(host)
        if answer.status in absent:
            return None
        if answer.status != 200:
            raise Stopped(f"{host}: {reason(answer.status)}")
        try:
            data = json.loads(answer.body)
        except (ValueError, RecursionError):
            data = None
        if not isinstance(data, dict):
            raise Stopped(f"{host}: the answer is not a JSON object")
        return data

    def token(self, url, headers, body):
        value = self.call(url, "POST", headers, body).get("access_token")
        if not isinstance(value, str) or not value.isascii() or not value.isprintable() or not value:
            raise Stopped(f"{split_url(url)[0]}: no access token in the answer")
        return Secret(value)


def reason(status):
    known = {400: "the request was not accepted", 401: "the credentials were not accepted", 403: "access refused, or the quota is used up",
             429: "too many requests; stopped for today"}
    return f"{known.get(status, 'unexpected answer')} (status {status})"


def at(data, *path):
    """Walks into nested JSON; None as soon as something is missing or of another kind."""
    for key in path:
        data = data.get(key) if isinstance(data, dict) else None
    return data


def as_objects(value):
    return [x for x in value if isinstance(x, dict)] if isinstance(value, list) else []


def number(value):
    try:
        x = float(value) if isinstance(value, (int, float, str)) and not isinstance(value, bool) else math.nan
    except (ValueError, OverflowError):
        return None
    return x if 0 < x < 1e7 else None


def text(value):
    return value if isinstance(value, str) and value.strip() else None


def offer(price, currency, list_price, seller):
    """An Offer, or None without a usable price. These APIs leave the list price out when nothing is reduced."""
    price = number(price)
    if price is None or not text(currency):
        return None
    return Offer(price, currency, max(price, number(list_price) or price), text(seller))


def in_groups(items, size):
    return [items[i:i + size] for i in range(0, len(items), size)]
