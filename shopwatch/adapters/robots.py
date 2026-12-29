"""robots.txt as RFC 9309 defines it, plus Crawl-delay, which it does not define but many shops still use."""
import re
from dataclasses import dataclass, field
from urllib.parse import quote, unquote_to_bytes

SIZE_LIMIT = 512_000  # bytes read; the RFC asks for at least 500 KiB
_KEEP = "/?:@!$&'()*+,;=-._~[]#"


@dataclass
class Rules:
    lines: list = field(default_factory=list)  # (allow, pattern)
    delay: float = 0.0

    def allows(self, path):
        """Longest matching pattern wins; allow wins a tie; without a match everything is allowed."""
        path = normal(path)
        best = max(((len(p), allow) for allow, p in self.lines if matches(p, path)), default=(0, True))
        return path == "/robots.txt" or best[1]


NOTHING = Rules([(False, "/")])   # unreachable: assume complete disallow
EVERYTHING = Rules()


def normal(path):
    """The same spelling for %7e, ~ and raw UTF-8, while %2F stays apart from /."""
    parts = re.split(r"(%[0-9A-Fa-f]{2})", path)
    out = []
    for p in parts:
        if re.fullmatch(r"%[0-9A-Fa-f]{2}", p):
            raw = unquote_to_bytes(p)
            out.append(raw.decode() if raw.isalnum() or raw in b"-._~" else p.upper())
        else:
            out.append(quote(p, safe=_KEEP))
    return "".join(out)


def matches(pattern, path):
    """`*` is any text, a final `$` is the end. Goes through the path once, so a hostile pattern cannot stall it."""
    anchored = pattern.endswith("$")
    first, *rest = pattern.removesuffix("$").split("*")
    if not path.startswith(first):
        return False
    at = len(first)
    if not rest:
        return not anchored or at == len(path)
    for part in rest[:-1] if anchored else rest:
        at = path.find(part, at)
        if at < 0:
            return False
        at += len(part)
    return not anchored or (path.endswith(rest[-1]) and len(path) - len(rest[-1]) >= at)


def parse(text, robot):
    """The rules for `robot`: all groups naming it together, otherwise those for `*`."""
    named, common, current, naming = Rules(), Rules(), [], False
    found = False
    for line in text.lstrip("\ufeff").splitlines():
        key, colon, value = line.split("#", 1)[0].partition(":")
        key, value = key.strip().lower(), value.strip()
        if not colon:
            continue
        if key == "user-agent":
            token = re.match(r"[A-Za-z_-]*", value).group().lower()
            if not naming:
                current = []
            naming = True
            if token == robot.lower():
                found = True
                current.append(named)
            elif value.startswith("*"):
                current.append(common)
        elif key in ("allow", "disallow"):
            naming = False
            if value:
                for rules in current:
                    rules.lines.append((key == "allow", normal(value)))
        elif key == "crawl-delay":
            for rules in current:
                rules.delay = max(rules.delay, seconds(value))
    return named if found else common


def seconds(value):
    return min(float(value), 1e9) if re.fullmatch(r"\d{1,9}(\.\d{1,9})?", value) else 0.0


def from_answer(status, body, robot):
    """What an answer to /robots.txt means. Stricter than the RFC for 401, 403 and 429: a shop that refuses even this wants no robots."""
    if 200 <= status < 300:
        cut = body[:SIZE_LIMIT]
        if len(body) >= SIZE_LIMIT:
            cut = cut[:cut.rfind(b"\n") + 1]
        return parse(cut.decode("utf-8", "replace"), robot)
    if 400 <= status < 500 and status not in (401, 403, 429):
        return EVERYTHING
    return NOTHING
