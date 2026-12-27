"""O que os servidores locais tem em comum: so biblioteca padrao, so 127.0.0.1."""
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Server(ThreadingHTTPServer):
    # no Windows, reusar o endereco deixaria dois servidores na mesma porta, e o navegador cairia em qualquer um
    allow_reuse_address = os.name != "nt"


def serve(port, handler):
    try:
        return Server(("127.0.0.1", port), handler)
    except OSError as e:
        raise SystemExit(f"porta {port} indisponivel ({e.strerror}). Feche o outro servidor ou use --port")


class Handler(BaseHTTPRequestHandler):
    server_version = "xva"

    def send(self, status, body, kind="application/json; charset=utf-8", extra=()):
        data = body if isinstance(body, bytes) else (body if isinstance(body, str) else json.dumps(body, ensure_ascii=False)).encode("utf-8")
        self.send_response(status)
        for k, v in (("Content-Type", kind), ("Content-Length", str(len(data))), ("Cache-Control", "no-store"),
                     ("X-Content-Type-Options", "nosniff"), ("X-Frame-Options", "DENY"), ("Referrer-Policy", "no-referrer"), *extra):
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    def page(self, html):
        """Ponto de troca: o portal poe o menu aqui."""
        self.send(200, html, "text/html; charset=utf-8")

    def local(self):
        """Falso se outro site aponta para este endereco."""
        return self.headers.get("Host", "") in (f"127.0.0.1:{self.server.server_port}", f"localhost:{self.server.server_port}")

    def log_message(self, *a):
        pass
