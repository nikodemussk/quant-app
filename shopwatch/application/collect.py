"""Use case: one pass over the shops, once a day, turned into published daily figures."""
from ..domain.basket import ROLES, is_direct
from ..domain.discount import extend, list_depth, on_sale, own_depth, persistence, summary
from ..domain.index import since_last, year_on_year
from .ports import Wanted


def collect(companies, sources, desk, history, now):
    """Lines for people. Figures of one source are appended together, after its pass is complete."""
    day, lines = now.date(), []
    desk.erase_expired(now)
    desk.save()
    for source in sources:
        wanted = [Wanted((c.ticker, p.key), p.ids[source.name], p.currency, p.sku) for c in companies for p in c.products if source.name in p.ids]
        if not wanted:
            continue
        if any(e["kind"] == "day" and e["day"] >= day.isoformat() and e["source"] == source.name for e in history.entries):
            lines.append(f"{source.name}: already collected today")
            continue
        if not source.retry_same_day and desk.tried(source.name) == day:
            lines.append(f"{source.name}: already tried today; the next pass is tomorrow")
            continue
        desk.mark_tried(source.name, day)
        desk.save()
        answer = source.prices(wanted)
        lines += [f"{source.name}: {len(answer.offers)} of {len(wanted)} products priced"] + [f"{source.name}: {n}" for n in answer.notes]
        if answer.offers:
            publish(companies, source.name, answer.offers, desk, history, now)
    return lines


def publish(companies, source, offers, desk, history, now):
    records, known = [], {e["id"] for e in history.entries if e["kind"] == "basket"}
    for company in companies:
        for role in ROLES:
            products = company.basket(role, source)
            if not products:
                continue
            basket = {"id": f"{company.ticker}/{role}/{source}/" + ",".join(sorted(p.key for p in products)), "products": sorted(p.key for p in products)}
            if basket["id"] not in known:
                records.append({"kind": "basket", **basket})
            records.append(day_record(company, role, source, products, basket["id"], offers, desk, now))
    desk.save()  # before publishing: a crash in between leaves the day open, and repeating it changes nothing
    history.append(records)


def day_record(company, role, source, products, basket, offers, desk, now):
    day, seen, third_party = now.date(), {}, 0
    for p in products:
        offer = offers.get((company.ticker, p.key))
        if offer and is_direct(offer, company):
            seen[p.key] = offer
        elif offer:
            third_party += 1
    lists, owns, streaks = [], [], []
    for key, offer in seen.items():
        item = (company.ticker, key)
        depths = list_depth(offer.price, offer.list_price), own_depth(offer.price, offer.currency, desk.prices(source, item), day)
        streak = extend(desk.streaks(source).get(item), on_sale(depths), day)
        desk.set_streak(source, item, streak)
        desk.remember(source, item, now, offer)
        lists.append(depths[0])
        owns.append(depths[1])
        streaks += [streak] if streak else []
    by_day = prices_by_day(desk, source, company, products)
    link, yearly = since_last(by_day, day), year_on_year(by_day, day)
    return {"kind": "day", "day": day.isoformat(), "company": company.ticker, "role": role, "source": source, "basket": basket, "listed": len(products),
            "seen": len(seen), "third_party": third_party, "list": summary(lists), "own": summary(owns), "sale": persistence(streaks, len(seen)),
            "link": link and {"since": link[0].isoformat(), "matched": link[1], "ratio": round(link[2], 6)},
            "yoy": yearly and {"matched": yearly[0], "ratio": round(yearly[1], 6)}}


def prices_by_day(desk, source, company, products):
    """{date: {product: (price, currency)}} from what may still be kept."""
    out = {}
    for p in products:
        for d, price in desk.prices(source, (company.ticker, p.key)).items():
            out.setdefault(d, {})[p.key] = price
    return out
