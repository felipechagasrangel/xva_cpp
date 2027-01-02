"""Um endereco para tudo: carteira, explain, cotacao, aprovacao do FVA e relatorios. Servidor local, so biblioteca padrao.

    py tools/xva_portal.py --open

A pagina inicial leva a cada tela, e o menu do topo aparece em todas. As telas sao as mesmas de xva_dashboards.py e
xva_quotes.py, que continuam funcionando sozinhos.

Quem abre pelo endereco do portal ve tudo. O endereco do Sales, tambem impresso, da so na tela de cotacao: sem menu, sem
FVA antes da aprovacao e sem carteira. PROTOTIPO: a chave no endereco faz o papel do login (ver xva_quotes.py).
"""
import argparse
import html
import secrets
import sys
import webbrowser
from contextlib import closing
from pathlib import Path
from urllib.parse import urlsplit

import xva_dashboards
import xva_http
import xva_quotes
from plot_xva import compose
from xva_db import connect

WEB, ROOT = xva_quotes.WEB, xva_quotes.ROOT
REPORTS = (("xva_report", "Relatório da simulação", "Exposição, XVAs, deltas e vegas de uma rodada do motor"),
           ("xva_25y", "Simulação de 25 anos", "O mesmo relatório, na grade mensal longa"),
           ("xva_daily", "Simulação em grade diária", "O mesmo relatório, com passos diários"))


def handler(desk, why, db, out, keys, betas=None):
    """desk pode ser None (why diz o motivo): o resto do portal funciona sem a cotacao."""
    Dash = xva_dashboards.handler(db, betas)
    Quote = xva_quotes.handler(desk, {r: keys[r] for r in ("sales", "trader", "admin", "calc") if r in keys})
    style, script = ((WEB / "theme.css").read_text(encoding="utf-8") + (WEB / "menu.css").read_text(encoding="utf-8"), (WEB / "theme.js").read_text(encoding="utf-8"))
    links = {"/": ("Início", "/"), "/carteira.html": ("Carteira", "/carteira.html"), "/explain.html": ("Explain", "/explain.html")}
    # O menu do topo: um link, ou um grupo que abre um submenu
    menu = [("Início", "/", "/"), ("Carteira", [("Sensibilidades", "/carteira.html", "/carteira.html#tab=sens"), ("Explain", "/explain.html", "/explain.html")])]
    if desk:
        links.update({"/sales": ("Nova cotação", f"/sales#k={keys['sales']}"), "/trader": ("Aprovação do FVA", f"/trader#k={keys['trader']}"),
                      "/history": ("Histórico de cotações", f"/history#k={keys['trader']}"), "/config": ("Configuração", f"/config#k={keys['trader']}")})
        if "admin" in keys:
            links["/admin"] = ("Excluir cotações", f"/admin#k={keys['admin']}")
        menu += [("Cotação", [(links[p][0], p, links[p][1]) for p in ("/sales", "/trader", "/history", "/admin") if p in links]), ("Configuração", "/config", links["/config"][1])]

    def bar(here):
        link = lambda name, path, href: f'<a href="{html.escape(href)}"{" aria-current=page" if path == here else ""}>{name}</a>'
        group = lambda name, items: f'<details><summary{" class=on" if here in [i[1] for i in items] else ""}>{name}</summary><span>{"".join(link(*i) for i in items)}</span></details>'
        return "".join(group(*m) if len(m) == 2 else link(*m) for m in menu)

    def day(d):
        return "/".join(reversed(d.split("-")))

    def home():
        try:
            with closing(connect(db)) as con:
                n, last = con.execute("SELECT count(DISTINCT date), max(date) FROM runs").fetchone()
            data, problem = f"{n} datas, a última em {day(last)}" if n else "banco vazio", None
        except SystemExit as e:  # fail(): banco ausente, de outra versao ou ocupado
            data, problem = None, str(e)
        pending = sum(q["status"] == "pending" for q in desk.listing("sales")) if desk else 0

        def item(path, what, state, bad):
            return {"name": links[path][0] if path in links else "Nova cotação", "what": what, "state": bad or state, "href": None if bad else links[path][1]}
        groups = [{"title": "Fechamento do dia", "items": [
            item("/carteira.html", "XVAs, riscos, limites, fluxos futuros e estresse, por carteira ou no total", data, problem),
            item("/explain.html", "Por que o XVA mudou de um dia para o outro, e o slippage do hedge", data, problem)]},
            {"title": "Durante o dia", "items": [
                item("/sales", "Tela do Sales: monta os trades e pede o preço", None, why),
                *([item("/trader", "Tela do trader: vê a distribuição do FVA e libera o preço",
                        "nenhuma cotação esperando" if not pending else f"{pending} esperando aprovação", None),
                   item("/history", "Todas as cotações: margem sobre o modelo, o que fechou e o que não fechou", None, None),
                   item("/config", "MPOR, cenários e PFE: as premissas de todas as cotações", None, None),
                   *([item("/admin", "Perfil admin: tira cotações das telas, e restaura", None, None)] if "/admin" in links else [])] if desk else [])]}]
        reports = [{"name": n, "what": w, "state": None, "href": f"/relatorio/{f}"} for f, n, w in REPORTS if (out / f"{f}.html").is_file()]
        if reports:
            groups.append({"title": "Relatórios do motor", "items": reports})
        return compose(WEB / "portal.html", {"subtitle": "Dados sintéticos", "groups": groups})

    class Portal(xva_http.Handler):
        def inside(self):
            cookie = f"xva{self.server.server_port}={keys['portal']}"  # a porta no nome: cookies de localhost valem para todas
            sent = [c.strip() for c in self.headers.get("Cookie", "").split(";")]
            return any(secrets.compare_digest(c.encode(), cookie.encode()) for c in sent)

        def page(self, text):
            if self.inside():
                if '<script id="theme">' not in text:  # relatorio gravado antes do botao de tema
                    text = text.replace("<header>", f'<script id="theme">{script}</script>\n<header>', 1)
                text = text.replace("<header>", f'<style>{style}</style><div class="site"><div>{bar(urlsplit(self.path).path)}</div></div>\n<header>', 1)
            super().page(text)

        def do_GET(self):
            path = urlsplit(self.path).path
            if not self.local():
                return self.send(403, {"error": "host recusado"})
            if path in ("/sales", "/trader", "/history", "/config", "/admin") or path.startswith(("/api/sales/", "/api/trader/", "/api/admin/", "/api/calc/")):
                return Quote.do_GET(self) if desk else self.send(503, {"error": why})
            if not self.inside():  # a carteira mostra FVA: so com a sessao do portal
                return self.page(compose(WEB / "portal.html", {"enter": True}))
            if path == "/":
                return self.page(home())
            name = path.removeprefix("/relatorio/")
            if path != name and name in [f for f, *_ in REPORTS] and (out / f"{name}.html").is_file():
                return self.page((out / f"{name}.html").read_text(encoding="utf-8"))
            Dash.do_GET(self)

        def do_POST(self):
            if self.path != "/session":
                return Quote.do_POST(self) if desk else self.send(503, {"error": why})
            if not self.local() or not secrets.compare_digest(self.headers.get("X-Key", "").encode(), keys["portal"].encode()):
                return self.send(403, {"error": "chave invalida"})
            self.send(200, {}, extra=(("Set-Cookie", f"xva{self.server.server_port}={keys['portal']}; Path=/; HttpOnly; SameSite=Strict"),))

        def route(self, method):
            Quote.route(self, method)

    return Portal


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    xva_quotes.options(p)
    p.add_argument("--db", default=ROOT / "out" / "xva.db", help="banco da carteira e do explain (xva_db.py load)")
    p.add_argument("--betas", help="CSV de betas contra IBOV e S&P (bolsa.py), para a aba Bolsa. Exemplo inventado: data/betas_ilustrativo.csv")
    p.add_argument("--port", type=int, default=8760)
    p.add_argument("--open", action="store_true", help="abre no navegador")
    a = p.parse_args()
    xva_quotes.calculadora.keep_free(a)
    keys = {r: secrets.token_urlsafe(16) for r in ("portal", "sales", "trader", "admin")}
    keys["calc"] = xva_quotes.calc_key()
    desk, why = None, None
    if not Path(a.exe).is_file():
        why = "Falta compilar: cmake --build build --config Release"
    else:
        try:
            desk = xva_quotes.open_desk(a)
        except (OSError, RuntimeError) as e:
            why = f"A calculadora de cotação falhou: {e}"
    server = xva_http.serve(a.port, handler(desk, why, Path(a.db), Path(a.db).resolve().parent, keys, a.betas))
    base = f"http://127.0.0.1:{server.server_port}"
    print(f"Portal:   {base}/#k={keys['portal']}" + (f"\nSo Sales: {base}/sales#k={keys['sales']}" if desk else f"\n{why}") + "\nCtrl+C para parar", flush=True)
    if a.open:
        webbrowser.open(f"{base}/#k={keys['portal']}")
    crew = xva_quotes.start_crew(a, base, keys["calc"]) if desk else None
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        if crew:
            crew.close()


if __name__ == "__main__":
    sys.exit(main())
