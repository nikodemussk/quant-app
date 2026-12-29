"""Switches on the sources that have everything they need. A source that is off is never built, so it contacts nothing."""
from dataclasses import dataclass

from ..domain.terms import SOURCES
from .amazon import Amazon
from .api import Secret
from .bestbuy import BestBuy
from .ebay import Ebay
from .pages import Pages

VARIABLES = {
    "ebay": ("QA_SHOP_EBAY_CLIENT_ID", "QA_SHOP_EBAY_CLIENT_SECRET"),
    "bestbuy": ("QA_SHOP_BESTBUY_API_KEY",),
    "amazon": ("QA_SHOP_AMAZON_CREDENTIAL_ID", "QA_SHOP_AMAZON_CREDENTIAL_SECRET", "QA_SHOP_AMAZON_PARTNER_TAG"),
}
KINDS = {"ebay": Ebay, "bestbuy": BestBuy, "amazon": Amazon}
TERMS_AGE = 365  # days after which the user is reminded to read the terms again


@dataclass(frozen=True)
class State:
    name: str
    missing: tuple  # what keeps it off; empty when on
    notes: tuple = ()


def reminder(terms, today):
    return (f"terms last read on {terms.checked}: read them again",) if (today - terms.checked).days > TERMS_AGE else ()


def states(config, env, today):
    """Every source with what it lacks. Names of variables only, never their values."""
    out = []
    for name, variables in VARIABLES.items():
        missing = [f"environment variable {v}" for v in variables if not env.get(v, "").strip()]
        terms = config.sources.get(name)
        if terms is None:
            missing.append(f"[sources.{name}] with terms_checked in the config")
        elif SOURCES[name].needs_approval and not terms.permission:
            missing.append(f"written_permission under [sources.{name}]: {SOURCES[name].must_check}")
        count = sum(name in p.ids for c in config.companies for p in c.products)
        if not count:
            missing.append("a product with its id")
        notes = (f"{count} products, single prices kept {terms.hours} h", f"check yourself: {SOURCES[name].must_check}",
                 *reminder(terms, today)) if terms else ()
        out.append(State(name, tuple(missing), notes))
    count = sum("pages" in p.ids for c in config.companies for p in c.products)
    notes = [f"{host}: terms read on {t.checked}, single prices kept {t.hours // 24} days" for host, t in sorted(config.shops.items())]
    notes += [f"{host}: {r}" for host, t in sorted(config.shops.items()) for r in reminder(t, today)]
    out.append(State("pages", () if count else ("a product with a page",), (f"{count} products", *notes)))
    return out


def build(config, env, web, pace, away, today):
    out = []
    for s in states(config, env, today):
        if s.missing:
            continue
        if s.name == "pages":
            out.append(Pages(web, pace, config.shops, away, today))
        else:
            out.append(KINDS[s.name](web, pace, *(Secret(env[v].strip()) for v in VARIABLES[s.name]), **config.options[s.name]))
    return out


def scrub(text, env):
    """Last line of defence: no credential leaves the program in a message, whatever produced it."""
    for name in {v for vs in VARIABLES.values() for v in vs}:
        value = env.get(name, "").strip()
        if value:
            text = text.replace(value, "***")
    return text
