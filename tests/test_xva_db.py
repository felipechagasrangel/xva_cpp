"""Carga do SQLite e dashboards ao vivo.

    py tests/test_xva_db.py build/Release/demo_carteiras.exe build/Release/demo_quote.exe pasta_temporaria
"""
import contextlib
import http.client
import io
import json
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from contextlib import closing
from http.server import ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import ftp  # noqa: E402
import xva_dashboards as xd  # noqa: E402
import xva_db  # noqa: E402
import xva_quotes as xq  # noqa: E402

failures = 0


def move(a, b):
    """rename; no Windows, o antivirus pode segurar uma pasta recem-criada por um instante."""
    for left in range(20, -1, -1):
        try:
            return a.rename(b)
        except PermissionError:
            if not left:
                raise
            time.sleep(0.25)


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


Path(sys.argv[3]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[3]))
store, path = tmp / "store", tmp / "xva.db"
subprocess.run([str(Path(sys.argv[1]).resolve()), "--store", str(store), "--days", "5", "--paths", "64"], check=True, stdout=subprocess.DEVNULL)


def load(src=store):
    """(mensagem de erro ou None, texto impresso)"""
    out = io.StringIO()
    try:
        with contextlib.redirect_stdout(out):
            xva_db.load(src, path)
    except SystemExit as e:
        return str(e), out.getvalue()
    return None, out.getvalue()


def ask(sql, *a):
    with closing(sqlite3.connect(path)) as c:
        return c.execute(sql, a).fetchall()


def dump():
    with closing(sqlite3.connect(path)) as c:
        return list(c.iterdump())


def pages(st):
    with contextlib.redirect_stdout(io.StringIO()):
        return json.dumps([xd.build_portfolio(st), xd.build_explain(st, check=True)])


err, out = load()
st = xva_db.Store(store)
D = st.dates
check(err is None and f"{len(D)} datas carregadas" in out, "primeira carga")
with closing(xva_db.connect(path)) as con:
    check(pages(st) == pages(xva_db.Db(con)), "dashboards do banco = dashboards dos CSVs, numero por numero")
before = dump()
err, out = load()
check(err is None and " 0 datas carregadas" in out and dump() == before, "repetir a carga nao muda nada")

lv = xva_db.levels(st, D[2], "CARTEIRA_1")
want = sum(v["cva"] - v["dva"] + v["fva"] + v["colva"] + v["mva"] for v in lv.values())
got = ask("SELECT sum(total) FROM xva WHERE date = ? AND portfolio = 'CARTEIRA_1'", D[2])[0][0]
check(abs(got - want) < 1e-6 * abs(want), "visao xva: total = CVA - DVA + FVA + ColVA + MVA, sem contar FCA e FBA de novo")
a, p, s = ask("SELECT sum(actual), sum(predicted), sum(slippage) FROM slippage WHERE effect = 'delta'")[0]
ex = [r for d in D[1:] for b in st.parts[d] for r in st.read("explain", d, b) if r["effect"] == "delta"]
sign = lambda r: -1 if r["measure"] == "dva" else 1
check(abs(a - sum(sign(r) * r["actual"] for r in ex)) < 1e-3 and abs(a - p - s) < 1e-3 and a != 0, "visao slippage = explain dos CSVs")


q = ask("SELECT sum(delta), sum(explain_theta), sum(explain_market), sum(explain_pd), sum(explain_pos), sum(cross_term), sum(hedge_dv01), sum(slippage) FROM explain_terms WHERE measure = 'cva'")[0]
f = [r for d in D[1:] for b in st.parts[d] for r in st.read("explain_files", d, b) if r["measure"] == "cva"]
s = {k: sum(r[k] for r in f) for k in xd.FILES}
want = [s["standard"] - s["standard_prev"], s["theta"] - s["standard_prev"], s["market"] - s["theta"], s["pd"] - s["theta"], s["standard"] - s["pos"]]
want += [want[0] - sum(want[1:5]), s["hedge_dv01"], want[2] - s["hedge_dv01"] - s["hedge_spot"]]
check(all(abs(x - y) < 1e-3 for x, y in zip(q, want)) and all(q), "visao explain_terms = as contas da mesa sobre os arquivos")


# ---- dado ruim: recusa, e o banco fica como estava
def edit(table, d, fn, part="CARTEIRA_1"):
    f = store / table / f"date={d}" / f"{part}.csv"
    old = f.read_bytes()
    f.write_bytes(fn(old.decode()).encode())
    return lambda: f.write_bytes(old)


def shift(col, key, x):
    """Soma x na coluna `col` da primeira linha que comeca com `key`."""
    def fn(text):
        lines = text.split("\n")
        i = next(i for i, r in enumerate(lines) if r.startswith(key))
        c = lines[i].rstrip("\r").split(",")
        c[col] = repr(float(c[col]) + x)
        lines[i] = ",".join(c)
        return "\n".join(lines)
    return fn


def refused(what, word, *edits):
    undo = [edit(*e) for e in edits]
    err, _ = load()
    check(err is not None and word in err and dump() == before, what if err is None or word in err else f"{what} [{err}]")
    for u in undo:
        u()


ns = "C1-NS1"
prof = lambda d: ("xva_profile", d, shift(3, f"{ns},0,", 1000))  # acompanha o CVA, para testar as outras conferencias
leap = lambda d: ("default_jumps", d, shift(2, f"{ns},0,", 1000))  # idem
files = lambda col: ("explain_files", D[4], shift(col, f"{ns},cva,", 1000))
refused("standard de D-1 diferente do oficial recusado", "standard de D-1", files(2))
refused("pos que nao bate com os degraus de posicao recusado", "standard - pos", files(5))
refused("theta que nao bate com o degrau do tempo recusado", "theta - standard", files(11))
refused("market que nao bate com os degraus de mercado recusado", "market - theta", files(3))
refused("rodada nova sem theta recusada", "sem theta", ("explain_files", D[4], lambda x: "\n".join(l.rstrip("\r").rsplit(",", 1)[0] for l in x.strip().split("\n")) + "\n"))
refused("hedge de DV01 que nao sai das sensibilidades recusado", "DV01", files(7))
refused("CVA adulterado recusado", "por periodo", ("measures", D[4], shift(2, f"{ns},cva,", 1000)))
refused("CVA adulterado nas duas tabelas recusado", "efeitos", ("measures", D[4], shift(2, f"{ns},cva,", 1000)), prof(D[4]), leap(D[4]))
refused("CVA da escada do salto adulterado recusado", "salto do dolar", leap(D[4]))
refused("KVA de CVA maior que o de quem esta sozinho recusado", "capital invalido", ("capital", D[4], shift(7, f"{ns},", 1e9)))
refused("sensibilidade adulterada recusada", "previsto", ("sensitivities", D[1], shift(5, f"{ns},curve,DI,3,", 1e4)))
pair = lambda d: (("measures", d, shift(2, f"{ns},cva,", 1000)), ("explain", d, shift(5, f"{ns},0,time,,cva,", 1000)), prof(d), leap(d),
                  ("explain_files", d, lambda x: shift(3, f"{ns},cva,", 1000)(shift(4, f"{ns},cva,", 1000)(shift(11, f"{ns},cva,", 1000)(shift(5, f"{ns},cva,", 1000)(shift(6, f"{ns},cva,", 1000)(x)))))))
refused("refazer D sem refazer D+1 e recusado, com a dica", "foi refeita", *pair(D[2]))
refused("fluxo adulterado recusado", "fluxos somam", ("cashflows", D[4], shift(7, f"{ns},", 1000)))
refused("XVA por periodo adulterado recusado", "por periodo", prof(D[4]))
refused("perfil de funding adulterado recusado", "perfil de funding", ("funding_profile", D[4], shift(3, f"{ns},0,", 1e7)))
refused("NaN recusado", "finito", ("measures", D[4], lambda t: re.sub(rf"({ns},cva,)[^,]*", r"\1nan", t)))
refused("linha repetida recusada", "repetida", ("positions", D[4], lambda t: t.rstrip("\r\n") + "\n" + t.splitlines()[1] + "\n"))
refused("coluna trocada recusada", "colunas", ("market", D[4], lambda t: t.replace("kind,factor", "factor,kind", 1), "mercado"))
gone = store / "exposure" / f"date={D[4]}" / "CARTEIRA_2.csv"
gone.rename(tmp / "x.csv")
err, _ = load()
check(err is not None and "falta" in err and dump() == before, "tabela faltando recusada")
move(tmp / "x.csv", gone)

# ---- reprocessamento legitimo da ultima data
undo = [edit(*e) for e in pair(D[4])]
err, out = load()
check(err is None and " 1 datas carregadas" in out, "ultima data refeita: so ela e recarregada")
for u in undo:
    u()
load()
rest = lambda x: [r for r in x if '"loads"' not in r]
check(rest(dump()) == rest(before), "voltar os arquivos devolve o mesmo banco")

run = store / "runs" / f"date={D[4]}" / "CARTEIRA_2.csv"
run.rename(tmp / "run.csv")
err, out = load()
check(err is None and "sem CARTEIRA_2" in out, "carteira que ainda nao terminou: aviso de total incompleto")
move(tmp / "run.csv", run)
load()

def old_run(d, b, schema):
    """a rodada como era gravada antes do MVA: sem as linhas nem a coluna dele"""
    rows = lambda x: "".join(l + "\n" for l in x.replace("\r", "").strip().split("\n") if ",mva," not in l)
    column = lambda x: "".join(l.rsplit(",", 1)[0] + "\n" for l in x.replace("\r", "").strip().split("\n"))
    plan = {"measures": rows, "explain": rows, "explain_files": rows, "sensitivities": column, "xva_profile": column, "stress": column, "runs": lambda x: re.sub(r"\n9,", f"\n{schema},", x)}
    return [edit(t, d, fn, b) for t, fn in plan.items() if (store / t / f"date={d}" / f"{b}.csv").exists()]


# ---- rodadas de antes e de depois do MVA, juntas
undo = [u for d in D[:3] for b in st.parts[d] for u in old_run(d, b, 8)]
err, _ = load()
check(err is None, f"tres rodadas sem MVA e duas com: a carga aceita {err or ''}")
v = dict(ask("SELECT date, count(mva) FROM xva GROUP BY date"))
n = dict(ask("SELECT date, count(*) FROM xva GROUP BY date"))
check([v[d] for d in D] == [0, 0, 0, n[D[3]], n[D[4]]] and ask("SELECT count(mva) FROM sensitivities WHERE date = ?", D[0]) == [(0,)], "no banco, rodada antiga fica com o MVA vazio, e nao zero")
with contextlib.redirect_stdout(io.StringIO()):
    page, ex = xd.build_portfolio(xva_db.Store(store)), xd.build_explain(xva_db.Store(store), check=True)["data"]
mva = lambda d: [s["v"].get("mva") for s in page["data"][d]["CARTEIRA_1"]]
check(set(mva(D[2])) == {None} and max(mva(D[3])) > 0, "nas telas tambem")
b = ex[D[3]]["books"]["CARTEIRA_1"]
gap = lambda s: abs(b["prev"][s][4] + sum(r[3][4] for r in b["rows"] if r[0] == s) - b["now"][s][4])
check(all(gap(s) < 1 for s in b["prev"]) and ex[D[2]]["books"]["CARTEIRA_1"]["rows"][0][3][4] is None, "no dia da mudanca, o explain do MVA fecha com o D-1 que ele mesmo refez")
for u in undo:
    u()
load()
check(rest(dump()) == rest(before), "e as rodadas com MVA voltam")
undo = [edit("measures", D[4], lambda x: "".join(l + "\n" for l in x.replace("\r", "").strip().split("\n") if ",mva," not in l))]
err, _ = load()
check(err is not None and "medida mva falta" in err, "rodada nova sem o MVA recusada")
undo[0]()

# ---- rodada do schema 5: sem theta, com market, pd e hedges na data e no prazo de D-1
undo = [u for d in D for b in st.parts[d] for u in old_run(d, b, 5)]
for a, d in zip(D, D[1:]):
    m0, m1 = xva_db.market_levels(st, a), xva_db.market_levels(st, d)
    for b in st.parts[d]:
        h = {}
        for (s, kind, f, k), (_, v) in xva_db.load_sens(st, a, b).items():
            if kind in ("curve", "spot", "future"):
                x, z = m0[kind, f, k], m1[kind, f, k]
                for m, y in zip(xva_db.VA, v):
                    h[s, m, kind == "curve"] = h.get((s, m, kind == "curve"), 0.0) + y * (z - x) * (100 / x if kind == "spot" else 1e4)

        def strip(x, h=h):
            head, *rows = [l.rstrip("\r").split(",") for l in x.strip().split("\n")]
            return "\n".join(",".join(r) for r in [head[:-1], *([*r[:7], repr(h.get((r[0], r[1], True), 0.0)), repr(h.get((r[0], r[1], False), 0.0)), *r[9:11]] for r in rows)]) + "\n"
        undo.append(edit("explain_files", d, strip, b))
err, _ = load()
o = ask("SELECT count(*), count(explain_theta), max(abs(explain_market - (market - f.standard_prev))) FROM explain_terms JOIN explain_files f USING (date, portfolio, netting_set, measure)")[0]
with contextlib.redirect_stdout(io.StringIO()):
    page = xd.build_explain(xva_db.Store(store), check=True)["data"][D[4]]["books"]["CARTEIRA_1"]["files"]
check(err is None and o[0] > 0 and o[1:] == (0, 0.0) and all(r[-1] is None for r in page), f"rodada do schema 5: continua valendo, sem theta e com a regra antiga {err or ''}")
for u in reversed(undo):
    u()
load()
check(rest(dump()) == rest(before), "rodadas novas de volta: o mesmo banco de antes")

# ---- rodada do schema 6: sem a escada do salto do dolar no default nem o capital
for k in ("default_jumps", "capital"):
    move(store / k, tmp / k)
undo = [u for d in D for b in st.parts[d] for u in old_run(d, b, 6)]
err, _ = load()
check(err is None and xd.details(xva_db.Store(store), D[4], "CARTEIRA_1")[ns]["jumps"] == [] and xd.build_portfolio(xva_db.Store(store), full=False)["data"][D[4]]["CARTEIRA_1"][0]["cap"] is None, f"rodada do schema 6: continua valendo, sem a escada do salto nem o capital {err or ''}")
for u in reversed(undo):
    u()
for k in ("default_jumps", "capital"):
    move(tmp / k, store / k)
load()
check(rest(dump()) == rest(before), "e a escada volta com as rodadas novas")

# ---- rodada antiga (schema 1), gravada antes de fluxos, estresse, periodo e limite
for t in xva_db.VIEW_TABLES:
    move(store / t, tmp / t)
err, _ = load()
check(err is not None and "falta" in err, "rodada nova sem os fluxos recusada")
undo = [u for d in D for b in st.parts[d] for u in old_run(d, b, 1)]
undo += [edit("runs", d, lambda x: re.sub(r"\n1,(.*),\w*,\w*\n", r"\n1,\1\n", x.replace(",va_vols,pfe_vols", "")), b) for d in D for b in st.parts[d]]
err, out = load()
x = xd.details(xva_db.Store(store), D[4], "CARTEIRA_1")[ns]
check(err is None and x["vols"] == ["", ""] and ask("SELECT count(*) FROM cashflows")[0][0] == 0 and x["flows"] == [] and x["limit"] is None, "rodada antiga continua valendo, sem as visoes novas")
for u in reversed(undo):
    u()
for t in xva_db.VIEW_TABLES:
    move(tmp / t, store / t)
load()
check(ask("SELECT DISTINCT va_vols, pfe_vols FROM runs") == [("sintetica", "sintetica")] and ask("SELECT count(DISTINCT date) FROM stress")[0][0] == 5, "recarregar as rodadas novas traz as visoes")
# ---- FVA para outras curvas de FTP
curves = tmp / "ftp.csv"
curves.write_text("curve,until,borrow_bp,lend_bp\nA,1,80,80\nA,5,120,120\nZ,1,100,0\nZ,3,200,0\n", encoding="utf-8")
k = ftp.read_curves(curves, "zero")["Z"]["borrow"]
check(k[0] == [1.0] and max(abs(a - b) for a, b in zip(k[1], (0.01, 0.025))) < 1e-15, "spread medio ate 1 e 3 anos (100 e 200 bp) = 100 bp no 1o ano e 250 bp depois")
argv = sys.argv[:]
with contextlib.redirect_stdout(io.StringIO()):
    for src in (path, store):
        sys.argv[1:] = [str(src), str(curves), "-o", str(tmp / f"{src.name}.csv")]
        ftp.main()
sys.argv = argv
a, b = ((tmp / f"{x.name}.csv").read_text(encoding="utf-8") for x in (path, store))
got = {tuple(r.split(",")[1:3]): float(r.split(",")[5]) for r in a.splitlines()[1:]}
want = {s: v["fva"] for b2 in st.parts[D[4]] for s, v in xva_db.levels(xva_db.Store(store), D[4], b2).items()}
check(a == b and all(abs(got[s, "hoje"] - v) < 1e-6 * abs(v) + 1e-2 for s, v in want.items()), "ftp.py: banco = CSVs, e a curva de hoje refaz o FVA oficial de cada netting set")
page = xd.details(xva_db.Store(store), D[4], "CARTEIRA_1")[ns]
check(len(page["fund"]) > 10 and page["ftp"]["borrow"][1][0] > 0, "perfil de funding e curvas de hoje chegam a tela")
bad = tmp / "bad.csv"
for text, word in (("curve,until,borrow_bp,lend_bp\nA,2,1,1\nA,1,1,1\n", "crescentes"), ("curve,until,borrow_bp,lend_bp\nhoje,1,1,1\n", "hoje"), ("a,b\n", "colunas"), ("curve,until,borrow_bp,lend_bp\nA,1,x,1\n", "linha 2")):
    bad.write_text(text, encoding="utf-8")
    try:
        ftp.read_curves(bad)
        check(False, f"curva invalida aceita: {word}")
    except SystemExit as e:
        if word not in str(e):
            check(False, f"mensagem errada: {e}")
jump = xd.details(xva_db.Store(store), D[4], "CARTEIRA_1")[ns]["stress"]
check(len(jump) == 9 and any("default do cliente" in k for k in jump), "nove cenarios de estresse chegam a tela, com o salto do dolar no default")
cap = {s["id"]: s["cap"] for s in xd.build_portfolio(xva_db.Store(store), full=False)["data"][D[4]]["CARTEIRA_1"]}
check(len(cap) == 5 and all(c[0] == "addon" and c[1] == "" and c[2] > 0 and 0 < c[6] < c[7] for c in cap.values()), "o capital de cada netting set chega a tela, com a diversificacao no CVA")
steps = xd.details(xva_db.Store(store), D[4], "CARTEIRA_1")[ns]["jumps"]
check([r[0] for r in steps] == [-0.2, -0.1, 0, 0.1, 0.2, 0.3] and [r[3] for r in steps] == [0, 0, 1, 0, 0, 0] and abs(steps[4][1] - next(v for k, v in jump.items() if "default do cliente" in k)[1]) < 1e-6 * steps[4][1],
      "a escada do salto chega a tela, e +20% e o cenario de estresse")

part = tmp / "recente"
for t in store.iterdir():
    for d in D[3:]:
        if (t / f"date={d}").exists():
            shutil.copytree(t / f"date={d}", part / t.name / f"date={d}")
err, _ = load(part)
check(err is None and len(ask("SELECT DISTINCT date FROM runs")) == 5, "data que saiu da pasta continua no banco")

# ---- cotacoes
desk = xq.Desk(sys.argv[2], store, 3, 200, None)
q = desk.submit({"user": "Vendas 1", "set": desk.universe["sets"][0]["id"],
                 "trades": [{"product": "pre_cdi", "side": 1, "notional": 3e7, "maturity_days": 504, "level": None}]})["id"]
while desk.state(q)["stress"] not in ("done", "error"):  # o evento dos cenarios chega depois do preco
    time.sleep(0.02)
desk.approve(q, {"user": "Trader 1", "version": 1, "basis": "p75", "valid_minutes": 15})
with open(desk.dir / q / "events.jsonl", "a", encoding="utf-8") as f:
    f.write('{"at": "2026')  # linha pela metade
err, _ = load()
r = desk.result(q, 1)["fva"]
p75 = r["values"][r["levels"].index(75)]
check(err is None and ask("SELECT quote, trader, basis, approved_fva, model_mean FROM approvals") == [(q, "Trader 1", "p75", p75, r["mean"])],
      "cotacao aprovada no banco, ignorando a linha ainda em gravacao")
check(ask("SELECT count(*) FROM quote_percentiles")[0][0] == len(r["levels"]) and ask("SELECT cva FROM quote_versions")[0][0] == desk.result(q, 1)["incremental"][0],
      "percentis e VAs incrementais da versao")
log = desk.dir / q / "events.jsonl"
log.write_bytes(log.read_bytes()[:log.read_bytes().rfind(b"\n") + 1])
item, tables = {"user": "Admin 1", "reason": "teste", "items": [{"date": desk.universe["date"], "id": q}]}, ("quotes", "quote_trades", "quote_versions", "quote_percentiles", "quote_events")
full = [ask(f"SELECT count(*) FROM {t}")[0][0] for t in tables]
desk.erase(item)
gone = load()[0], [ask(f"SELECT count(*) FROM {t}")[0][0] for t in tables]
desk.erase(item, back=True)
back = load()[0], [ask(f"SELECT count(*) FROM {t}")[0][0] for t in tables]
check(min(full) > 0 and gone == (None, [0] * 5) and back == (None, [*full[:4], full[4] + 2]), "cotacao excluida sai do banco na carga seguinte, e volta se restaurada")

# ---- telas ao vivo
server = ThreadingHTTPServer(("127.0.0.1", 0), xd.handler(path))
threading.Thread(target=server.serve_forever, daemon=True).start()


def get(url, host=None):
    c = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=60)
    c.request("GET", url, headers={"Host": host} if host else {})
    r = c.getresponse()
    out = r.status, r.read().decode("utf-8")
    c.close()
    return out


def data(url):
    s, html = get(url)
    return s, json.loads(re.search(r"const DATA = (.*);\n", html)[1])


full = xd.build_portfolio(st)["data"]
s, x = data("/carteira.html?last=3")
light = x["data"][D[4]]["CARTEIRA_1"]
check(s == 200 and x["dates"] == D[2:] and "sens" not in light[0], "carteira ao vivo: so o periodo pedido, sem a parte pesada")
extra = json.loads(get(f"/api/details?date={D[4]}&book=CARTEIRA_1")[1])
check([{**n, **extra[n["id"]]} for n in light] == json.loads(json.dumps(full[D[4]]["CARTEIRA_1"])), "resumo + detalhe = pagina completa")
s, x = data("/explain.html?last=2")
check([d for d in x["dates"] if x["data"][d]["books"]] == D[3:], "explain ao vivo traz o D-1 da primeira data")
check([get(u)[0] for u in ("/carteira.html?last=x", "/api/details?date=1999-01-01&book=CARTEIRA_1", "/api/details", "/../xva.db")] == [400, 404, 404, 404],
      "enderecos invalidos recusados")
check(get("/explain.html", host="site.externo")[0] == 403, "host desconhecido recusado")
with closing(xva_db.connect(path)) as con:
    try:
        con.execute("DELETE FROM runs")
        ok = False
    except sqlite3.OperationalError:
        ok = True
check(ok, "o servidor abre o banco so para leitura")
server.shutdown()
server.server_close()

# banco da versao 1 (sem quote_trades.tenor nem as tabelas das visoes): a leitura pede a carga, e a carga atualiza sem perder nada
with closing(sqlite3.connect(path)) as con:
    count = lambda: [con.execute(f"SELECT count(*) FROM {t}").fetchone()[0] for t in ("runs", "sensitivities", "quotes", "quote_trades")]
    before = count()
    con.execute("ALTER TABLE quote_trades DROP COLUMN tenor")
    for col in ("average_days", "reference", "joint", "recovery", "fx_jump", "pair"):
        con.execute(f"ALTER TABLE quote_trades DROP COLUMN {col}")
    con.execute("ALTER TABLE quote_trades DROP COLUMN quantity")
    con.execute("ALTER TABLE quote_trades DROP COLUMN fixed_fx")
    con.execute("ALTER TABLE quote_trades DROP COLUMN level2")
    con.execute("ALTER TABLE quote_trades DROP COLUMN barrier")
    con.execute("ALTER TABLE quote_trades DROP COLUMN monitoring")
    con.execute("ALTER TABLE quote_events DROP COLUMN premise")
    con.execute("ALTER TABLE quotes DROP COLUMN client_fx_jump")
    for col in xva_db.VOLS:
        con.execute(f"ALTER TABLE runs DROP COLUMN {col}")
    con.execute("DROP VIEW xva")
    con.execute("ALTER TABLE sensitivities DROP COLUMN mva")
    for t in xva_db.VIEW_TABLES:
        con.execute(f"DROP TABLE {t}")
    con.execute("PRAGMA user_version = 1")
    con.commit()
    try:
        xva_db.connect(path).close()
        ok = False
    except SystemExit:
        ok = True
    with closing(xva_db.connect(path, write=True)) as w:
        w.execute("COMMIT")
    check(ok and count() == before and con.execute("PRAGMA user_version").fetchone()[0] == xva_db.VERSION
          and con.execute("SELECT count(tenor) FROM quote_trades").fetchone()[0] == 0, "banco da versao 1 atualizado sem perder linhas")
    for col in xva_db.VOLS:  # versao 7: so falta a origem da vol
        con.execute(f"ALTER TABLE runs DROP COLUMN {col}")
    con.execute("DROP VIEW explain_terms")
    con.execute("DROP TABLE explain_files")
    con.execute("DROP TABLE default_jumps")
    con.execute("DROP TABLE capital")
    con.execute("ALTER TABLE quote_trades DROP COLUMN pair")
    con.execute("ALTER TABLE quote_trades DROP COLUMN quantity")
    con.execute("ALTER TABLE quote_trades DROP COLUMN fixed_fx")
    con.execute("ALTER TABLE quote_trades DROP COLUMN level2")
    con.execute("ALTER TABLE quote_trades DROP COLUMN barrier")
    con.execute("ALTER TABLE quote_trades DROP COLUMN monitoring")
    con.execute("ALTER TABLE quote_events DROP COLUMN premise")
    con.execute("PRAGMA user_version = 7")
    con.commit()
    with closing(xva_db.connect(path, write=True)) as w:
        w.execute("COMMIT")
    check(count() == before and con.execute("SELECT DISTINCT va_vols, pfe_vols FROM runs").fetchall() == [("", "")], "banco da versao 7 atualizado: origem da vol vazia nas rodadas antigas")
    con.execute("DROP VIEW explain_terms")
    con.execute("DROP TABLE explain_files")
    con.execute("DROP TABLE default_jumps")
    con.execute("DROP TABLE capital")
    con.execute("ALTER TABLE quote_trades DROP COLUMN pair")
    con.execute("ALTER TABLE quote_trades DROP COLUMN quantity")
    con.execute("ALTER TABLE quote_trades DROP COLUMN fixed_fx")
    con.execute("ALTER TABLE quote_trades DROP COLUMN level2")
    con.execute("ALTER TABLE quote_trades DROP COLUMN barrier")
    con.execute("ALTER TABLE quote_trades DROP COLUMN monitoring")
    con.execute("ALTER TABLE quote_events DROP COLUMN premise")
    con.execute("PRAGMA user_version = 8")
    con.commit()
    with closing(xva_db.connect(path, write=True)) as w:
        w.execute("COMMIT")
    check(count() == before and con.execute("SELECT count(*) FROM explain_terms").fetchone()[0] == 0, "banco da versao 8 atualizado: ganha explain_files e explain_terms")
    con.execute("DROP VIEW explain_terms")
    con.execute("ALTER TABLE explain_files DROP COLUMN theta")
    con.execute("DROP TABLE default_jumps")
    con.execute("DROP TABLE capital")
    con.execute("CREATE VIEW explain_terms AS SELECT date, market - standard_prev - hedge_dv01 AS slippage FROM explain_files")
    con.execute("ALTER TABLE quote_trades DROP COLUMN pair")
    con.execute("ALTER TABLE quote_trades DROP COLUMN quantity")
    con.execute("ALTER TABLE quote_trades DROP COLUMN fixed_fx")
    con.execute("ALTER TABLE quote_trades DROP COLUMN level2")
    con.execute("ALTER TABLE quote_trades DROP COLUMN barrier")
    con.execute("ALTER TABLE quote_trades DROP COLUMN monitoring")
    con.execute("ALTER TABLE quote_events DROP COLUMN premise")
    con.execute("PRAGMA user_version = 9")
    con.commit()
    with closing(xva_db.connect(path, write=True)) as w:
        w.execute("COMMIT")
    check("theta" in con.execute("SELECT sql FROM sqlite_master WHERE name = 'explain_files'").fetchone()[0], "e explain_files ganha a coluna theta")
    check(count() == before and "hedge_spot AS slippage" in con.execute("SELECT sql FROM sqlite_master WHERE name = 'explain_terms'").fetchone()[0], "banco da versao 9 atualizado: slippage com o hedge de cambio")

    con.execute("DROP VIEW xva")
    for t in ("sensitivities", "xva_profile", "stress"):
        con.execute(f"ALTER TABLE {t} DROP COLUMN mva")
    con.execute("CREATE VIEW xva AS SELECT date, 0 AS total FROM measures")
    con.execute("PRAGMA user_version = 18")
    con.commit()
    with closing(xva_db.connect(path, write=True)) as w:
        w.execute("COMMIT")
    check(count() == before and con.execute("SELECT count(*), count(mva) FROM sensitivities").fetchone()[1] == 0 and "mva" in con.execute("SELECT sql FROM sqlite_master WHERE name = 'xva'").fetchone()[0], "banco da versao 18 atualizado: MVA vazio nas rodadas que ja estavam la")

print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
