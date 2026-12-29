"""How long each source lets single prices be kept, as far as its terms could be read. docs/SHOPWATCH.md has the sources and what is unconfirmed."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Terms:
    longest_hours: int            # single prices are erased after this, whatever the config says, unless the user names a written permission
    needs_approval: bool = False  # the terms forbid this use without written approval, so keys alone do not switch the source on
    must_check: str = ""


SOURCES = {
    "ebay": Terms(24, needs_approval=True, must_check="the API licence allows only short-lived copies, forbids modelling prices of eBay listings, "
                                 "and may need eBay's consent for statistics"),
    "bestbuy": Terms(72, must_check="no copies beyond 72 hours, no derivative works, no use for a third party"),
    "amazon": Terms(24, needs_approval=True, must_check="the licence forbids aggregating or analysing its content without Amazon's prior written approval"),
}
PAGE_HOURS = 72          # default for a shop's own pages
LONGEST_PAGE_DAYS = 800  # two years and some, if the user has checked that the shop allows it


def keep_hours(source, wished=None, permission=""):
    """Hours a single price of an API source may be kept."""
    limit = SOURCES[source].longest_hours
    if wished is None:
        return limit
    return wished if permission or wished <= limit else limit
