"""HTTPS requests that cannot be led astray: checked addresses only, bounded size and time, no redirects followed, no proxy, no cookies.

The host name is resolved once, every address must be public, and the connection goes to the address that was checked. A name that changes its
address between check and use (DNS rebinding) therefore gains nothing. Certificates are checked against the name."""
import http.client
import ipaddress
import socket
import ssl
import threading
import time
from dataclasses import dataclass, field
from urllib.parse import urlsplit

USER_AGENT = "shopwatch/1.0 (price research; obeys robots.txt)"
ROBOT_NAME = "shopwatch"
PAGE_LIMIT = 3_000_000   # bytes
STEP_SECONDS = 20        # for connecting and for each wait
TOTAL_SECONDS = 60       # for a whole answer, so that a slow drip ends too
EMBEDDED_V4 = [ipaddress.ip_network(n) for n in ("64:ff9b::/96", "64:ff9b:1::/48", "2002::/16", "2001::/32")]  # an inner IPv4 address could be private


class FetchError(Exception):
    """Says which host and why; never a query, a header or a body."""


@dataclass(frozen=True)
class Response:
    status: int
    headers: dict = field(repr=False)
    body: bytes = field(repr=False)


def is_public(address):
    ip = ipaddress.ip_address(address.split("%")[0])
    if ip.version == 6:
        if ip.ipv4_mapped:
            return is_public(str(ip.ipv4_mapped))
        if ip.is_site_local or any(ip in n for n in EMBEDDED_V4):
            return False
    return ip.is_global and not (ip.is_multicast or ip.is_reserved or ip.is_unspecified or ip.is_loopback or ip.is_link_local)


def split_url(url):
    """(host, path with query) of a plain https address, or FetchError."""
    if len(url) > 2000 or any(ord(c) <= 32 or ord(c) > 126 for c in url):
        raise FetchError("the address has unusual characters or is too long")
    try:
        u = urlsplit(url)
        host, port = (u.hostname or "").rstrip("."), u.port
    except ValueError:
        raise FetchError("the address cannot be read") from None
    if u.scheme != "https":
        raise FetchError("only https is allowed")
    if port not in (None, 443) or u.username is not None or u.password is not None:
        raise FetchError("no port, user name or password is allowed in an address")
    labels = host.split(".")
    if len(labels) < 2 or not all(x and x.replace("-", "").isalnum() for x in labels) or not any(c.isalpha() for c in labels[-1]):
        raise FetchError("the address needs a full host name, not a number")  # 0x7f.1, 127.1 and [::1] end here
    if "\\" in url or any(x.lower().replace("%2e", ".") in (".", "..") for x in u.path.split("/")):
        raise FetchError("the address has a path that could mean two things")  # /a/../b would slip past robots.txt
    return host, (u.path or "/") + ("?" + u.query if u.query else "")


def resolve(host):
    return sorted({info[4][0] for info in socket.getaddrinfo(host, 443, type=socket.SOCK_STREAM)})


def open_tls(address, host):
    raw = socket.create_connection((address, 443), timeout=STEP_SECONDS)
    try:
        return ssl.create_default_context().wrap_socket(raw, server_hostname=host)
    except BaseException:
        raw.close()
        raise


class Web:
    """`resolver` and `opener` are replaced in tests only: the address check in between always runs."""

    def __init__(self, resolver=resolve, opener=open_tls, total_seconds=TOTAL_SECONDS):
        self._resolve, self._open, self._total = resolver, opener, total_seconds

    def request(self, url, method="GET", headers=None, body=None, limit=PAGE_LIMIT, cut=False):
        """One request, one answer. With `cut`, an answer over the limit is shortened instead of refused."""
        host, path = split_url(url)
        try:
            addresses = self._resolve(host)
        except (OSError, UnicodeError):
            raise FetchError(f"{host}: the name cannot be resolved") from None
        if not addresses or not all(is_public(a) for a in addresses):
            raise FetchError(f"{host}: refused, it points to a private or special address")
        try:
            sock = self._open(addresses[0], host)
        except ssl.SSLError:
            raise FetchError(f"{host}: the certificate or TLS connection was not accepted") from None
        except OSError:
            raise FetchError(f"{host}: no connection") from None
        return self._exchange(sock, host, path, method, headers or {}, body, limit, cut)

    def _exchange(self, sock, host, path, method, headers, body, limit, cut):
        expired = threading.Event()
        timer = threading.Timer(self._total, _stop, (sock, expired))
        timer.daemon = True
        connection = http.client.HTTPConnection(host)
        connection.sock = sock
        try:
            timer.start()
            connection.request(method, path, body, {"Host": host, "User-Agent": USER_AGENT, "Connection": "close", **headers})
            answer = connection.getresponse()
            data = _read(answer, host, limit, cut, expired)
            if answer.getheader("Content-Encoding", "identity").strip().lower() not in ("", "identity"):
                raise FetchError(f"{host}: compressed answer refused")  # we asked for none; a small one could unpack to gigabytes
            return Response(answer.status, {k.lower(): v for k, v in answer.getheaders()}, data)
        except (OSError, http.client.HTTPException, ValueError):
            raise FetchError(f"{host}: {'too slow' if expired.is_set() else 'the answer broke off or was malformed'}") from None
        finally:
            timer.cancel()
            connection.close()


def _stop(sock, expired):
    expired.set()
    try:
        sock.shutdown(socket.SHUT_RDWR)
    except OSError:
        pass


def _read(answer, host, limit, cut, expired):
    parts, size = [], 0
    while size <= limit:
        part = answer.read1(65_536)
        if not part:
            break
        parts.append(part)
        size += len(part)
    if expired.is_set():
        raise FetchError(f"{host}: too slow")
    if size > limit:
        if cut:
            return b"".join(parts)[:limit]
        raise FetchError(f"{host}: the answer is larger than {limit:,} bytes")
    if answer.length:
        raise FetchError(f"{host}: the answer broke off")
    return b"".join(parts)


class Pace:
    """Keeps requests to one host apart, counted from the end of one to the start of the next."""

    def __init__(self, clock=time.monotonic, sleep=time.sleep):
        self._clock, self._sleep, self._last = clock, sleep, {}

    def wait(self, host, seconds):
        if host in self._last:
            rest = self._last[host] + seconds - self._clock()
            if rest > 0:
                self._sleep(rest)

    def done(self, host):
        self._last[host] = self._clock()
