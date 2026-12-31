"""One local HTTP server that plays every shop, told apart by the Host header, and a Web that reaches it under public-looking addresses.

Only the last step, opening the socket, is replaced: names, addresses, redirects, sizes and times go through the real code."""
import socket
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from ..adapters.net import Pace, Web

PUBLIC = "93.184.216.34"


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def answer(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length)
        shops = self.server.shops
        shops.seen.append((self.headers["Host"], self.command, self.path, dict(self.headers), body))
        route = shops.routes.get((self.headers["Host"], self.path.split("?")[0]), (404, {}, b""))
        status, headers, content = route(self, body) if callable(route) else route
        if status is None:
            return
        self.send_response(status)
        for k, v in {"Content-Length": str(len(content)), **headers}.items():
            self.send_header(k, v)
        self.end_headers()
        try:
            self.wfile.write(content)
        except OSError:
            pass  # the client hung up on an oversize answer

    do_GET = do_POST = answer

    def log_message(self, *_):
        pass


class LocalShops:
    """`routes`: {(host, path): (status, headers, body) or function(handler, body)}. `names`: {host: addresses or function}."""

    def __init__(self):
        self.routes, self.names, self.seen, self.opened, self.slept, self.time = {}, {}, [], [], [], 0.0
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        self.server.shops = self
        threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True).start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()

    def web(self, **kw):
        return Web(self.resolve, self.open, **kw)

    def pace(self):
        return Pace(lambda: self.time, self.sleep)

    def resolve(self, host):
        found = self.names.get(host, [PUBLIC])
        return found() if callable(found) else found

    def open(self, address, host):
        self.opened.append(address)
        return socket.create_connection(self.server.server_address, timeout=5)

    def sleep(self, seconds):
        self.slept.append(seconds)
        self.time += seconds

    def paths(self, host):
        return [path for h, _, path, _, _ in self.seen if h == host]
