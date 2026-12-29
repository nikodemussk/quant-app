"""One polite, cached download. Every answer is kept on disk; a refusal stops the program instead of being worked around."""
import gzip
import io
import os
import time
import urllib.error
import urllib.request

AGENT = "quant-app-research/1.0"
LARGEST = 80_000_000  # bytes; anything bigger is not what was asked for
PAUSE = 0.4           # seconds between requests: at most 2.5 a second
WAITS = (30, 120)     # seconds before the second and third try when told to slow down


class Refused(RuntimeError):
    """The host said no (or kept telling us to slow down)."""


_last = [0.0]


def _get(url):
    time.sleep(max(0.0, _last[0] + PAUSE - time.monotonic()))
    _last[0] = time.monotonic()
    request = urllib.request.Request(url, headers={"User-Agent": AGENT, "Accept-Encoding": "gzip"})
    with urllib.request.urlopen(request, timeout=90) as r:
        body, packed = r.read(LARGEST + 1), r.headers.get("Content-Encoding") == "gzip"
    if len(body) > LARGEST:
        raise ValueError(f"answer too large: {url}")
    return unpack(body) if packed else body


def unpack(body):
    """Gunzips, but never into more than LARGEST bytes."""
    with gzip.GzipFile(fileobj=io.BytesIO(body)) as f:
        out = f.read(LARGEST + 1)
    if len(out) > LARGEST:
        raise ValueError("unpacked answer too large")
    return out


def fetch(url):
    """The body, or None if there is no such page. Slows down when asked to, then gives up."""
    for wait in WAITS + (None,):
        try:
            return _get(url)
        except urllib.error.HTTPError as e:
            if e.code == 404:
                return None
            if e.code not in (429, 503) or wait is None:
                raise Refused(f"{url}: HTTP {e.code}") from None
        time.sleep(wait)


def cached(url, path, keep=lambda body: body):
    """The kept part of the page, from disk if it was fetched before. A missing page is remembered as an empty file."""
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        body = fetch(url)
        with open(path + ".tmp", "wb") as f:
            f.write(b"" if body is None else gzip.compress(keep(body), 6, mtime=0))
        os.replace(path + ".tmp", path)
    with open(path, "rb") as f:
        body = f.read()
    return unpack(body) if body else None
