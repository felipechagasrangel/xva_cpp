"""Portal: menu em todas as telas para quem tem a sessao, e nada alem da cotacao para quem so tem o link do Sales.

    py tests/test_xva_portal.py build/Release/demo_carteiras.exe build/Release/demo_quote.exe pasta_temporaria
"""
import contextlib
import http.client
import io
import json
import re
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import calculadora  # noqa: E402
import xva_db  # noqa: E402
import xva_http  # noqa: E402
import xva_portal  # noqa: E402
import xva_quotes  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


Path(sys.argv[3]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[3]))
subprocess.run([str(Path(sys.argv[1]).resolve()), "--store", str(tmp / "store"), "--days", "3", "--paths", "64"], check=True, stdout=subprocess.DEVNULL)
with contextlib.redirect_stdout(io.StringIO()):
    xva_db.load(tmp / "store", tmp / "xva.db")
(tmp / "xva_report.html").write_text("<body><header></header>relatorio</body>", encoding="utf-8")
(tmp / "segredo.html").write_text("segredo", encoding="utf-8")
KEYS = {"portal": "chave-p", "sales": "chave-s", "trader": "chave-t", "admin": "chave-a", "calc": "chave-c"}
desk = xva_quotes.Desk(sys.argv[2], tmp / "store", 3, 400, None)


def start(desk, why=None, db=tmp / "xva.db"):
    s = xva_http.serve(0, xva_portal.handler(desk, why, db, tmp, KEYS))
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s


def call(s, path, headers=None, body=None, method=None):
    c = http.client.HTTPConnection("127.0.0.1", s.server_port, timeout=60)
    c.request(method or ("GET" if body is None else "POST"), path, None if body is None else json.dumps(body), headers or {})
    r = c.getresponse()
    out = r.status, r.read().decode("utf-8"), r.getheader("Set-Cookie")
    c.close()
    return out


server = start(desk)
status, _, cookie = call(server, "/session", {"X-Key": "chave-p"}, method="POST")
check(status == 200 and "HttpOnly" in cookie and "SameSite=Strict" in cookie, "a chave do portal abre a sessao")
check([call(server, "/session", {"X-Key": k}, method="POST")[0] for k in ("chave-s", "chave-t", "")] == [403] * 3, "nenhuma outra chave abre")
IN = {"Cookie": "outro=1; " + cookie.split(";")[0]}

PAGES = ["/", "/carteira.html", "/explain.html", "/sales", "/trader", "/history", "/admin", "/config", "/relatorio/xva_report"]
got = {p: call(server, p, IN) for p in PAGES}
check(all(s == 200 and t.count('class="site"') == 1 for s, t, _ in got.values()), "as nove telas abrem, todas com o menu")
bar = re.search(r'<div class="site">.*?</div>', got["/"][1])[0]
menu = re.findall(r'<a href="([^"]+)"', bar)
subs = {n: re.findall(r">([^<]+)</a>", x) for n, x in re.findall(r"<details><summary[^>]*>([^<]+)</summary><span>(.*?)</span></details>", bar)}
check(subs == {"Carteira": ["Sensibilidades", "Explain"], "Cotação": ["Nova cotação", "Aprovação do FVA", "Histórico de cotações", "Excluir cotações"]} and "/carteira.html#tab=sens" in menu, "submenus de Carteira e de Cotacao")
on = {p: re.findall(r"<summary class=on>([^<]+)", got[p][1]) for p in PAGES}
check(all(on[p] == ["Carteira"] for p in PAGES[1:3]) and all(on[p] == ["Cotação"] for p in PAGES[3:7]) and not on["/"] + on["/config"], "o grupo da tela atual fica marcado")
check(all(t.count('<script id="theme">') == 1 and "[data-theme=dark]" in t for _, t, _ in got.values()) and '<script id="theme">' in call(server, "/sales")[1], "botao de tema em todas as telas, tambem na do Sales e no relatorio antigo")
colors = (Path(xva_portal.WEB) / "theme.css").read_text(encoding="utf-8")
dark = [re.sub(r"\s", "", x) for x in re.findall(r":root(?::not\(\[data-theme=light\]\)|\[data-theme=dark\])\{(.*?)\}", colors, re.S)]
check(len(dark) == 2 and dark[0] == dark[1], "escuro pelo sistema e pelo botao: as mesmas cores")
check([m.split("#")[0] for m in menu] == PAGES[:8] and all(call(server, m.split("#")[0], IN)[0] == 200 for m in menu), "todo link do menu leva a uma tela")
check(all(f'aria-current=page>' in got[p][1] and re.search(r'href="([^"#]+)[^"]*" aria-current=page', got[p][1])[1] == p for p in PAGES[:8]), "o menu marca a tela atual")

outside = {p: call(server, p) for p in PAGES}
leak = [p for p, (_, t, _) in outside.items() if 'class="site"' in t or any(k in t for k in KEYS.values())]
check(not leak and all('{"enter":true}' in outside[p][1] for p in ("/", "/carteira.html", "/explain.html", "/relatorio/xva_report")), "sem sessao: sem menu, sem chaves, sem carteira")
d = desk.universe["sets"][0]
detail = f"/api/details?date={xva_db.Store(tmp / 'store').dates[-1]}&book={d['book']}"
check(call(server, detail, IN)[1].startswith("{") and '"enter"' in call(server, detail, {"X-Key": "chave-s"})[1], "detalhes da carteira so com a sessao")
check(call(server, "/api/trader/quotes", {"X-Key": "chave-s"})[0] == 403 and call(server, "/api/trader/quotes", IN)[0] == 403, "a API do trader continua pedindo a chave do trader")

ask = {"user": "Vendas", "set": d["id"], "trades": [{"product": "sofr_cdi", "side": 1, "notional": 2e7, "maturity_days": 252, "level": None, "tenor": "3M"}]}
status, text, _ = call(server, "/api/sales/quotes", {"X-Key": "chave-s"}, ask)
q = json.loads(text)["id"]
for _ in range(400):
    view = json.loads(call(server, f"/api/sales/quotes/{q}", {"X-Key": "chave-s"})[1])
    if view["status"] != "pricing":
        break
    time.sleep(0.05)
check(status == 201 and view["status"] == "pending" and "fva" not in view, "cotar pelo portal funciona, com o FVA retido")
check("1 esperando aprova" in call(server, "/", IN)[1], "a pagina inicial conta as cotacoes pendentes")
check([call(server, p, IN)[0] for p in ("/relatorio/segredo", "/relatorio/../segredo", "/segredo.html", "/relatorio/xva_25y")] == [404] * 4, "so os relatorios da lista")
check(call(server, "/", {**IN, "Host": "site.externo"})[0] == 403 and call(server, "/session", {"Host": "site.externo", "X-Key": "chave-p"}, method="POST")[0] == 403, "host desconhecido recusado")
try:
    xva_http.serve(server.server_port, None)
    busy = False
except SystemExit as e:
    busy = "--port" in str(e)
check(busy, "porta ocupada: erro claro, em vez de dois servidores na mesma porta")

# A calculadora em outro processo, pelo endereco do portal
far = xva_quotes.Desk(sys.argv[2], tmp / "longe", 3, 400, None, calculators=0)
gate = start(far)
q = far.submit({"user": "Vendas", "set": None, "rating": "AAA", "csa": "none", "trades": [{"product": "ndf_usd", "side": 1, "notional": 1e7, "maturity_days": 252, "level": None}]})["id"]
crew = calculadora.Crew(1, sys.argv[2], ["--url", f"http://127.0.0.1:{gate.server_port}", "--orfa", "5"], {"XVA_CALC_KEY": KEYS["calc"]})
end = time.monotonic() + 40
while far.state(q)["status"] == "pricing" and time.monotonic() < end:
    time.sleep(0.1)
check(far.state(q)["status"] == "pending" and far.trader_view(q)["timing"]["by"] == "calculadora-1", "calculadora em outro processo atende pelo portal")
check([call(gate, "/api/calc/take", {"X-Key": k}, {"engine": far.engine, "name": "x", "wait": 0})[0] for k in ("chave-p", "chave-s", "chave-t", "")] == [403] * 4, "nenhuma chave de tela entra na fila")
crew.close()

bare = start(None, "Falta compilar", tmp / "nao_existe.db")
c2 = {"Cookie": call(bare, "/session", {"X-Key": "chave-p"}, method="POST")[2].split(";")[0]}
s, t, _ = call(bare, "/", c2)
check(s == 200 and "Falta compilar" in t and "xva_db.py load" in t and call(bare, "/sales", c2)[0] == 503 and call(bare, "/carteira.html", c2)[0] == 503,
      "sem motor compilado e sem banco: a pagina inicial abre e diz o que falta")
for s in (server, gate, bare):
    s.shutdown()
    s.server_close()
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
