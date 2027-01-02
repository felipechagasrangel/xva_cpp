"""Fluxo de cotacao de ponta a ponta: servidor de verdade, motor de verdade, HTTP.

    py tests/test_xva_quotes.py build/Release/demo_quote.exe pasta_temporaria
"""
import copy
import datetime as dt
import http.client
import json
import shutil
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import anbima_curvas  # noqa: E402
import calendario as cal  # noqa: E402
import mercado_b3  # noqa: E402
import swaps  # noqa: E402
import xva_quotes as xq  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


exe = sys.argv[1]
Path(sys.argv[2]).mkdir(parents=True, exist_ok=True)
store = tempfile.mkdtemp(dir=sys.argv[2])  # pasta nova a cada rodada
KEYS = {"sales": "chave-s", "trader": "chave-t", "admin": "chave-a"}
desk = xq.Desk(exe, store, 3, 400, None)
server = ThreadingHTTPServer(("127.0.0.1", 0), xq.handler(desk, KEYS))
threading.Thread(target=server.serve_forever, daemon=True).start()


def call(role, path, body=None, key=None, host=None):
    c = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=60)
    h = {"X-Key": KEYS[role] if key is None else key}
    if host:
        h["Host"] = host
    c.request("GET" if body is None else "POST", f"/api/{role}/{path}", None if body is None else json.dumps(body), h)
    r = c.getresponse()
    out = r.status, json.loads(r.read())
    c.close()
    return out


def wait(q):
    for _ in range(600):
        s = call("trader", f"quotes/{q}")[1]
        if s["status"] != "pricing" and s.get("stress", {}).get("state") != "waiting":  # os cenarios chegam depois
            return s
        time.sleep(0.05)
    raise SystemExit("o calculo nao terminou")


ns = desk.universe["sets"][0]["id"]
TRADE = {"product": "pre_cdi", "side": 1, "notional": 3e7, "maturity_days": 504, "level": None}
ASK = {"user": "Vendas 1", "set": ns, "trades": [TRADE, {**TRADE, "product": "ndf_usd", "side": -1, "maturity_days": 252}]}
SECRET = ("exposure", "pfe_limit", "fva", "total", "result", "adjust", "events", "approval")

status, r = call("sales", "quotes", ASK)
q = r["id"]
t = wait(q)
f, inc = t["result"]["fva"], t["result"]["incremental"]
E, lim = t["result"]["exposure"], t["result"]["pfe_limit"]
check(lim > 0 and all(len(E[k]) == len(E["t"]) and max(E[k]) > 0 for k in ("pfe_before", "pfe_after", "pfe_alone")), "PFE antes, depois e isolado, com o limite do netting set")
seen = desk.sales_view(q)
check(seen["pfe_peak"] == max(E["pfe_alone"]) != max(E["pfe_after"]) and E["pfe_alone"][E["t"].index(seen["pfe_when"])] == seen["pfe_peak"] and seen["pfe_profile"] == [E["t"], E["pfe_alone"]] and seen["pfe_quantile"] == 0.95 and seen["mtm_new"] == t["result"]["mtm_new"] and not set(SECRET) & set(seen),
      "Sales ve o MtM e o pico do PFE so dos trades pedidos, nao o do netting set nem o limite")
tm, el = t["result"]["timing"], t["timing"]
parts, late = [tm[k] for k in ("load", "setup", "pfe", "va", "greeks")], t["stress"]
check(min(parts) > 0 and 0.9 * el["took"] - 0.5 < sum(parts) <= el["took"] and el["wait"] >= 0 and tm["split"] and 0 < tm["stress"] < late["took"] and tm["stress_runs"] > 0, f"tempo por etapa: todas medidas, e a soma cabe no total ({sum(parts):.2f} de {el['took']:.2f} s)")
check(seen["timing"] == {k: el[k] for k in ("wait", "took", "n_paths")} and el["by"] and el["engine"], "Sales ve o tempo total, sem as etapas nem quem calculou")
vertex = {k: {x["tenor"] for x in t["result"]["sensitivities"] if x["kind"] == k} for k in ("curve", "curve_vol")}
check(all({0.0, 0.25, 0.5, 1.0} <= v for v in vertex.values()), "delta e vega dos juros por vertice: 3 e 6 meses, 1 ano e os anos seguintes")
V, bands = t["result"]["vertices"], t["result"]["sensitivities"]
di = [x for x in V if x["factor"] == "DI"]
ratio = sum(x["value"][0] for x in di) / sum(x["value"][0] for x in bands if (x["kind"], x["factor"]) == ("curve", "DI"))
check(di[0]["name"].startswith("DI1") and [x["date"] for x in di] == sorted({x["date"] for x in di}) and any(x["name"].startswith("DDI") for x in V) and 0.8 < ratio < 1.0 and "curve_buckets" not in t["result"],
      f"DV01 por vertice: vencimentos de cada curva; a soma no DI e {ratio:.3f} da soma das faixas (taxa 252 contra continua)")
check(status == 201 and t["status"] == "pending" and abs(f["mean"] - inc[2]) < 1e-6 * max(1, abs(inc[2])), "pedido calculado e na fila do trader")
_, s = call("sales", f"quotes/{q}")
raw = json.dumps(s) + json.dumps(call("sales", "quotes")[1])
check(s["cva"] == inc[0] and not any(k in s for k in SECRET) and str(f["mean"]) not in raw and not any(str(v) in raw for v in f["values"]),
      "antes da aprovacao o Sales ve o CVA, e nada do FVA")

check(call("trader", "quotes", key=KEYS["sales"])[0] == 403 and call("trader", f"quotes/{q}", key="")[0] == 403, "chave do Sales nao abre a tela do trader")
check(call("sales", f"quotes/{q}/approve", {"user": "x", "version": 1, "basis": "mean", "valid_minutes": 5})[0] == 404, "Sales nao aprova")
check(call("sales", "quotes", host="site.externo")[0] == 403, "host desconhecido recusado")

OK = {"user": "Trader 1", "version": 1, "basis": "p75", "valid_minutes": 15}
check(call("trader", f"quotes/{q}/approve", {**OK, "basis": "manual", "value": 1.0})[0] == 400, "FVA manual sem justificativa recusado")
check(call("trader", f"quotes/{q}/approve", {**OK, "basis": "p42"})[0] == 400, "percentil inexistente recusado")

status, r = call("trader", f"quotes/{q}/reprice", {"user": "Trader 1", "funding_bp": 25, "rating": "BB"})
check(status == 200 and r["version"] == 2, "trader recota com ajustes")
t2 = wait(q)
f2 = t2["result"]["fva"]
check(t2["result"]["rating"] == "BB" and f2["mean"] != f["mean"] and t2["result"]["trades"] == t["result"]["trades"], "ajuste muda os VAs, nao a taxa dos trades")
check(call("trader", f"quotes/{q}/approve", OK)[0] == 409, "aprovar a versao antiga e recusado")
status, _ = call("trader", f"quotes/{q}/approve", {**OK, "version": 2, "value": 999.0})
_, s = call("sales", f"quotes/{q}")
p75 = f2["values"][f2["levels"].index(75)]
check(status == 200 and s["fva"] == p75 and abs(s["total"] - (s["cva"] - s["dva"] + p75 + s["colva"])) < 1e-9, "aprovada pelo P75 gravado; o Sales ve FVA e total")
check(str(f2["mean"]) not in json.dumps(s) and "adjust" not in s, "mesmo aprovada, a media e os ajustes ficam com o trader")
check(call("trader", f"quotes/{q}/approve", {**OK, "version": 2})[0] == 409, "nao se aprova duas vezes")

real, xq.now = xq.now, lambda: real() + xq.timedelta(minutes=16)
_, s = call("sales", f"quotes/{q}")
check(s["status"] == "expired" and not any(k in s for k in SECRET), "vencida a validade, o FVA some da tela do Sales")
lost = call("sales", f"quotes/{q}/close", {"user": "Vendas 1", "outcome": "lost", "reason": "preco"})[0]
s = call("sales", f"quotes/{q}")[1]
check(lost == 200 and s["status"] == "lost" and not any(k in s for k in SECRET), "vencida pode ser registrada como perdida, e o FVA continua escondido")
xq.now = real
check(call("sales", f"quotes/{q}/requote", {"user": "V"})[0] == 409 and call("sales", f"quotes/{q}/close", {"user": "V", "outcome": "won"})[0] == 409
      and call("trader", f"quotes/{q}/reprice", {"user": "T", "rates_bp": 10})[0] == 409, "o desfecho e final: nem recotar, nem trocar")
again = xq.Desk(exe, store, 3, 400, None)
check(again.state(q) == desk.state(q) and again.sales_view(q) == desk.sales_view(q), "reiniciar o servidor devolve o mesmo estado")

_, r = call("sales", "quotes", {**ASK, "set": None, "rating": "A", "csa": "none", "trades": [TRADE]})
n = wait(r["id"])
check(n["result"]["before"] == [0, 0, 0, 0] and n["result"]["incremental"] == n["result"]["alone"], "cliente novo")
terms = {"threshold_cpty": 1e6, "mta_cpty": 2e5, "mpor_days": 10}
new = {**ASK, "set": None, "rating": "A", "trades": [{**TRADE, "maturity_days": 1260}]}
full = {"threshold_cpty": 0, "threshold_own": 0, "mta_cpty": 5e5, "mta_own": 5e5, "mpor_days": 10, "reuse": True}
C = {k: wait(call("sales", "quotes", {**new, "csa": c})[1]["id"]) for k, c in {"none": "none", "mta": "mta", "full": full, "terms": terms, "one": {**full, "mpor_days": 1}, "long": {**full, "mpor_days": 30},
     "wide": {**full, "threshold_cpty": 1e11, "threshold_own": 1e11}, "zero": {**full, "mta_cpty": 0}, "alone": {**full, "reuse": False},
     "client": {"posts": "client", "threshold_cpty": 0, "mta_cpty": 5e5, "mpor_days": 10}, "own": {"posts": "own", "threshold_own": 0, "mta_cpty": 5e5, "mpor_days": 10}}.items()}
X = {k: v["result"]["incremental"] for k, v in C.items()}
check(all(v["status"] == "pending" for v in C.values()) and X["full"] == X["mta"] and C["terms"]["result"]["csa_terms"] == {"posts": "both", "threshold_own": 1e6, "mta_own": 2e5, "reuse": True, "margin": "monthly", **terms},
      "CSA por termos: 500 mil de MTA = o atalho antigo; o que falta do nosso lado copia o do cliente")
check(X["one"][0] < X["full"][0] < X["long"][0] < X["none"][0] and X["full"][0] < X["terms"][0] and all(abs(a - b) < 1e-6 * max(1, abs(b)) for a, b in zip(X["wide"], X["none"])) and X["alone"][2] > X["full"][2] and X["alone"][0] == X["full"][0],
      "CVA cresce com MPOR e threshold; threshold enorme = sem CSA; sem reuso, o FVA sobe")
# Quem so recebe nunca fica com colateral preso no cliente: CVA abaixo do bilateral. E devolve com o atraso do MPOR: DVA acima do sem CSA
T = {k: C[k]["result"]["csa_terms"] for k in ("client", "own")}
check(0 < X["client"][0] < X["full"][0] and X["none"][1] < X["client"][1] < 1.4 * X["none"][1] and X["none"][0] < X["own"][0] < 1.4 * X["none"][0] and 0 < X["own"][1] < X["full"][1]
      and T["client"]["posts"] == "client" and "threshold_own" not in T["client"] and T["own"]["posts"] == "own" and "threshold_cpty" not in T["own"],
      f"CSA unilateral: so o cliente entrega: CVA abaixo do bilateral, DVA acima do sem CSA; so nos: o contrario ({[round(X[k][i]) for k in ('none', 'full', 'client', 'own') for i in (0, 1)]})")
check(all(call("sales", "quotes", {**new, "csa": c})[0] == 400 for c in ({**full, "posts": "client"}, {**full, "posts": "x"}, {"posts": "own", "threshold_cpty": 0, "mta_cpty": 1, "mpor_days": 10}, "x", None, {"mta_cpty": 1}, {**full, "mpor_days": -1}, {**full, "mpor_days": 2.5}, {**full, "mta_own": -1}, {**full, "outro": 1}, {**full, "reuse": "sim"}))
      and call("sales", "quotes", {**new, "rating": None, "csa": "none"})[0] == 400, "CSA invalido ou rating em branco: recusado")
sets = desk.universe["sets"]
check(any("csa_terms" in s for s in sets) and all(("csa_terms" in s) == s["csa"] for s in sets), "a busca recebe os termos do CSA de cada netting set")
check(call("trader", f"quotes/{r['id']}/reject", {"user": "Trader 1", "reason": ""})[0] == 400, "recusa pede motivo")
call("trader", f"quotes/{r['id']}/reject", {"user": "Trader 1", "reason": "limite"})
_, s = call("sales", f"quotes/{r['id']}")
check(s["status"] == "rejected" and s["reason"] == "limite" and not any(k in s for k in SECRET), "recusada: motivo sim, FVA nao")

term = {**TRADE, "product": "sofr_cdi", "tenor": "3M"}
_, r = call("sales", "quotes", {**ASK, "trades": [{**term, "tenor": None}, term]})
n = wait(r["id"])
a, b = n["result"]["trades"]
check([a["tenor"], b["tenor"]] == ["1D", "3M"] and "Term SOFR 3M" in b["product"] and abs(n["result"]["mtm_new"]) < 1, "SOFR 1D e Term SOFR 3M cotados ao par")
bad = [{**ASK, "trades": [{**term, "tenor": "2M"}]}, {**ASK, "trades": [{**TRADE, "tenor": "3M"}]}, {**ASK, "user": " "}, {**ASK, "set": "../x"}, {**ASK, "trades": []}, {**ASK, "trades": [{**TRADE, "notional": -1}]},
       {**ASK, "trades": [{**TRADE, "product": "x,1"}]}, {**ASK, "trades": [{**TRADE, "maturity_days": 10.5}]}, {**ASK, "trades": [{**TRADE, "level": "0,1"}]}]
check(all(call("sales", "quotes", b)[0] == 400 for b in bad), "pedidos invalidos recusados")
check(call("sales", "quotes/..%2F..%2Funiverse")[0] == 404, "so abre cotacao que existe")

api = json.dumps([{"data_referencia": "2026-01-05", "vertice_anos": v, "aaa": 0.5 + v / 10, "aa": 0.9 + v / 10, "a": 1.6 + v / 10} for v in (1, 3, 5)])
sheet = "Curvas\nvertice_anos;AAA;AA;A\n" + "".join(f"{v};{0.5 + v / 10:.4f};{0.9 + v / 10:.4f};{1.6 + v / 10:.4f}\n" for v in (1, 3, 5)).replace(".", ",")
(a, date), (b, _) = anbima_curvas.convert(api, "pct"), anbima_curvas.convert(sheet, "pct")
check(date == "2026-01-05" and len(a) == 9 and all(x[:2] == y[:2] and abs(x[2] - y[2]) < 1e-6 for x, y in zip(a, b)) and abs(a[0][2] - 170) < 1e-9,
      "curvas no formato da ANBIMA: JSON e CSV dao o mesmo")
curves = Path(store) / "curvas.csv"
curves.write_text("rating,tenor,spread_bp\n" + "".join(f"{r},{t},{s}\n" for r, t, s in a), encoding="utf-8")
u = xq.Desk(exe, Path(store) / "c", 0, 64, curves).universe
check(u["ratings"] == ["AAA", "AA", "A", "BBB", "BB"] and u["ratings_extrapolated"] == ["BBB", "BB"], "abaixo de A, a curva e marcada como extrapolada")

server.shutdown()

# ---- PFE com vol historica, VAs com vol implicita ----
import argparse
hist, pasta = max((xq.ROOT / "data").glob("mercado_*.txt")), Path(tempfile.mkdtemp(dir=sys.argv[2]))
files = lambda **k: xq.market_files(argparse.Namespace(**{"market": "auto", "market_pfe": None, **k}), pasta)
none = files() == (None, None)
(pasta / hist.name).write_bytes(hist.read_bytes())
alone = files() == (pasta / hist.name, None)
va = pasta / hist.name.replace("mercado_", "implicito_")
import subprocess
subprocess.run([str(Path(exe).with_name("calibrar_mercado" + Path(exe).suffix)), str(hist), str(xq.ROOT / "data" / "market_history.csv"), "--quotes",
                str(xq.ROOT / "data" / "implied_vols_ilustrativo.csv"), "-o", str(va)], check=True, capture_output=True)
check(none and alone and files() == (va, pasta / hist.name) and files(market="x", market_pfe="y") == ("x", "y") and files(market="sintetico") == (None, None),
      "escolha automatica: implicito_DATA nos VAs e mercado_DATA no PFE")
ask = ["--request", str(pasta / "r.csv"), "--new-rating", "A"]
(pasta / "r.csv").write_text("product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump\nusd_cdi,1,2e7,1260,,,,,,,\n", encoding="utf-8")
def price(k, *a, **m):
    xq.Desk(exe, pasta / k, 0, 1000, None, **m).calc([*ask, "--out", str((pasta / f"{k}.json").resolve())])
    return json.loads((pasta / f"{k}.json").read_text(encoding="utf-8"))
H, I, B, Z = price("h", market=hist), price("i", market=va), price("b", market=va, market_pfe=hist), price("z", market=va, market_pfe=hist, pfe_fx_drift="zero")
top = lambda r: max(r["exposure"]["pfe_after"])
check(B["after"] == I["after"] and B["after"][0] > 1.03 * H["after"][0] and abs(top(B) / top(H) - 1) < 1e-9 and top(I) > 1.1 * top(B), "com os dois arquivos: CVA do implicito e PFE do historico")
check(top(Z) < top(B) and Z["after"] == B["after"], "drift zero do cambio: so o PFE muda")
check([(r["vols"]["va"], r["vols"]["pfe"]) for r in (H, I, B)] == [("historica", "historica"), ("implicita", "implicita"), ("implicita", "historica")] and "USD" in B["vols"]["va_kept"].split(), "a origem das vols chega ao trader")
def bad(**m):
    try:
        xq.Desk(exe, pasta / "x", 0, 64, None, **m)
    except RuntimeError as e:
        return str(e)
old = pasta / "velho.txt"
old.write_text(hist.read_text(encoding="utf-8").replace("date " + hist.stem[-10:], "date 2020-01-02"), encoding="utf-8")
check("implicitas" in bad(market=hist, market_pfe=va) and "2020-01-02" in bad(market=va, market_pfe=old), "recusa vol implicita no PFE e mercado de outra data")

# ---- moedas sem curva propria (arquivo INVENTADO) ----
CSV = xq.ROOT / "data" / "moedas_ilustrativo.csv"
HEAD = "product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump"
def ask_for(k, rows, *a, head=HEAD + ",pair", who=("--new-rating", "A"), **m):
    (pasta / f"{k}.csv").write_text("\n".join([head, *rows]) + "\n", encoding="utf-8")
    xq.Desk(exe, pasta / k, 0, 1000, None, **{"market": va, "market_pfe": hist, **m}).calc(["--request", str(pasta / f"{k}.csv"), "--out", str((pasta / f"{k}.json").resolve()), *who, *a])
    return json.loads((pasta / f"{k}.json").read_text(encoding="utf-8"))
usd = [f"{p},1,2e7,504,,,{'21' if 'asian' in p else ''},,,," for p in ("usd_cdi", "ndf_usd", "call_usd_asian", "ndf_usd_asian_float")]
a, b = ask_for("u1", usd, head=HEAD), ask_for("u2", [x + ",USDBRL" for x in usd])
for x in (a, b):
    x.pop("seconds"), x.pop("timing")
for t in b["trades"]:
    t["pair"] = ""
check(a == b, "pedido antigo, sem a coluna do par = pedido em USDBRL, digito a digito")
c = ask_for("u3", usd, head=HEAD, currencies=CSV)
check(all(abs(x - y) < 1e-6 * max(1, abs(y)) for k in ("incremental", "alone") for x, y in zip(c[k], a[k])) and abs(top(c) / top(a) - 1) < 1e-9, "ter outras moedas no mercado nao muda a cotacao em dolar")
def ndf(pair, level=""):
    return f"ndf_usd,1,2e7,252,{level},,,,,,,{pair}"
F = ask_for("f", [ndf("MXNBRL"), ndf("USDBRL"), "usd_cdi,1,2e7,504,,,,,,,,CLPBRL", "call_usd_asian,1,2e7,504,,,21,,,,,EURBRL"], currencies=CSV)
K, U1 = F["trades"][0]["level"], F["trades"][1]["level"]
fwd = 18.58 * (19.10 / 18.58) ** ((1 - 2 / 252 - 0.25) / 0.75)  # MXN por USD na data de fixing
check(abs(K / (U1 / fwd) - 1) < 2e-5 and [t["product"] for t in F["trades"]][:3] == ["NDF MXN", "NDF USD", "CLP x CDI"] and "EUR" in F["trades"][3]["product"], f"NDF de MXN ao par = termo de USDBRL / termo de MXN por USD ({K:.5f})")
zero = ask_for("k", [ndf("MXNBRL", repr(K))], currencies=CSV)
check(abs(zero["mtm_new"]) < 1 and [(c["pair"], c["source"], c["last_quote"]) for c in F["currencies"]] == [("CLPBRL", "premissa", 0), ("EURBRL", "termo_brl", 2), ("MXNBRL", "termo_usd", 5)],
      "NDF no termo implicito vale zero hoje; a origem de cada taxa vai no resultado")
# risco da taxa: +1 bp na premissa do CLP, refeito por fora, contra a derivada do motor
def clp(name, old, new):
    x = CSV.read_text(encoding="utf-8")
    assert x.count(old) == 1
    (pasta / name).write_text(x.replace(old, new), encoding="utf-8")
    return pasta / name
one_clp = ["usd_cdi,1,2e7,1008,0.05,,,,,,,CLPBRL"]
up, dn, base = (ask_for(k, one_clp, currencies=f) for k, f in (("up", clp("up_.csv", "CLP,over_usd,,0.010", "CLP,over_usd,,0.0101")), ("dn", clp("dn_.csv", "CLP,over_usd,,0.010", "CLP,over_usd,,0.0099")), ("bs", CSV)))
fd = [100 * (x - y) / 2 for x, y in zip(up["incremental"], dn["incremental"])]
gap = [abs(x / y - 1) for x, y in zip(base["currencies"][0]["drift"][:3], fd)]
check(max(gap) < 0.02, f"risco de +1 ponto na taxa = bump de 1 bp x 100 (CVA {base['currencies'][0]['drift'][0]:,.0f}; maior diferenca {100 * max(gap):.2f}%)")
# netting com a correlacao do par: comprar MXN num netting set vendido em dolar
S = xq.Desk(exe, pasta / "n", 3, 64, None, currencies=CSV).universe["sets"][0]["id"]
hedge = ["ndf_usd,-1,8e7,504,,,,,,,,USDBRL", "ndf_usd,1,8e7,504,,,,,,,,MXNBRL"]
lo, hi = (ask_for(k, hedge, currencies=f) for k, f in (("lo", clp("lo_.csv", "MXN,corr,USDBRL,0.45", "MXN,corr,USDBRL,0.10")), ("hi", clp("hi_.csv", "MXN,corr,USDBRL,0.45", "MXN,corr,USDBRL,0.90"))))
ex = ask_for("ex", [ndf("MXNBRL")], who=("--set", S), currencies=CSV)
check(hi["incremental"][0] < 0.8 * lo["incremental"][0] and all(abs(i - (y - x)) < 1e-6 * max(1, abs(y)) for i, x, y in zip(ex["incremental"], ex["before"], ex["after"])) and ex["incremental"] != ex["alone"],
      "MXN contra dolar: quanto maior a correlacao, menor o CVA; em netting set que ja existe, incremental = depois - antes")
hw = ask_for("hw", [ndf("MXNBRL")], "--rates-vol", "hw1", currencies=CSV)
check(hw["incremental"][0] > 0, "Hull-White com moeda sem curva propria")
wide = clp("hist_.csv", "MXN,vol,,0.14", "MXN,vol,,0.14\nMXN,vol_hist,,0.07")
v0, v1 = ask_for("v0", [ndf("MXNBRL")], currencies=CSV), ask_for("v1", [ndf("MXNBRL")], currencies=wide)
check(v0["after"] == v1["after"] and top(v1) < 0.6 * top(v0), "vol_hist da moeda: so o PFE muda")
two = clp("two_.csv", "CLP,over_usd,,0.010", "CLP,over_usd,,0.010\nCLP,forward,1,0.007")
check("exatamente uma fonte" in bad(market=va, market_pfe=hist, currencies=two), "duas fontes para a mesma moeda: erro claro")

desk = xq.Desk(exe, tempfile.mkdtemp(dir=sys.argv[2]), 3, 200, None, va, hist, currencies=CSV)
server = ThreadingHTTPServer(("127.0.0.1", 0), xq.handler(desk, KEYS))
threading.Thread(target=server.serve_forever, daemon=True).start()
check([p["pair"] for p in desk.universe["pairs"]] == ["USDBRL", "EURBRL", "MXNBRL", "CLPBRL"], "a lista de pares vem do mercado carregado")
one = {"user": "Vendas 1", "set": None, "rating": "A", "csa": "none"}
fx = {**TRADE, "product": "ndf_usd", "maturity_days": 252, "pair": "CLPBRL"}
leg = {"rate": None, "leverage": 1, "tenor": "1D", "start": desk.universe["date"], "accrued": None, "fixing": None, "flows": [["2028-12-22", 1e7]]}
swap = {"product": "swap", "notional": 1e7, "fx": None, "pair": "MXNBRL", "legs": [{**leg, "side": 1, "kind": "usd"}, {**leg, "side": -1, "kind": "cdi", "rate": 0.0}]}
refused = [call("sales", "quotes", {**one, "trades": [t]}) for t in ({**fx, "pair": "XXXBRL"}, {**TRADE, "pair": "MXNBRL"}, {**TRADE, "product": "sofr_cdi", "pair": "MXNBRL"}, {**fx, "pair": 3},
           {**swap, "legs": [{**swap["legs"][0], "kind": "sofr"}, swap["legs"][1]]}, {**swap, "legs": [{**swap["legs"][0], "kind": "pre"}, swap["legs"][1]]})]
check(all(c == 400 for c, _ in refused) and "XXXBRL nao esta no mercado" in refused[0][1]["error"] and "SOFR" in refused[4][1]["error"], "par fora do mercado, moeda em produto sem cambio e SOFR em outra moeda: recusados")
n = wait(call("sales", "quotes", {**one, "trades": [fx, swap]})[1]["id"])
q, sw = n["id"], n["result"]["trades"][1]
check(n["status"] == "pending" and sw["product"] == "MXN x CDI" and 0.05 < sw["level"] < 0.12 and abs(n["result"]["mtm_new"]) < 1, f"swap com perna em MXN, ao par ({sw['level'] * 100:.2f}%)")
yes = {"user": "Trader 1", "version": 1, "basis": "mean", "valid_minutes": 15}
code, r = call("trader", f"quotes/{q}/approve", yes)
ok = call("trader", f"quotes/{q}/approve", {**yes, "reason": "juro basico do pais, conferido hoje"})[0]
e = call("trader", f"quotes/{q}")[1]["approval"]
check(code == 400 and "CLP" in r["error"] and "MXN" not in r["error"] and ok == 200 and e["premise"] == ["CLPBRL"] and e["reason"].startswith("juro"), "taxa por premissa: aprovar sem justificativa e recusado, e a premissa fica no registro")
s = json.dumps(call("sales", f"quotes/{q}")[1])
check("drift" not in s and "currencies" not in s, "o risco da taxa fica com o trader")
server.shutdown()

# ---- swaps com fluxos, sobre as curvas reais da B3 ----
market = max((xq.ROOT / "data").glob("mercado_*.txt"))
desk = xq.Desk(exe, tempfile.mkdtemp(dir=sys.argv[2]), 3, 200, None, market)
server = ThreadingHTTPServer(("127.0.0.1", 0), xq.handler(desk, KEYS))
threading.Thread(target=server.serve_forever, daemon=True).start()
U = desk.universe
check(U["market"] == "B3" and U["date"] == market.stem[-10:] and U["max_days"] > 30 * 252 and len(U["models"]) == 15, "curvas reais, ate 33 anos, com 15 modelos")
one = {"user": "Vendas 1", "set": None, "rating": "A", "csa": "none"}
ids = [call("sales", "quotes", {**one, "trades": [m["trade"]]})[1].get("id") for m in U["models"]]
done = [wait(i) for i in ids]
check(all(d["status"] == "pending" for d in done), "os 15 modelos cotados de ponta a ponta")
known = {}
for line in (xq.ROOT / "data" / "casos_swaps.txt").read_text(encoding="utf-8").splitlines():
    if line.startswith("mtm"):
        known[len(known)] = float(line.split()[1])
gap = max(abs(d["result"]["mtm_new"] - known[k]) / U["models"][k]["trade"]["notional"] * 1e4 for k, d in enumerate(done))
check(gap < 8, f"MtM pela tela = conta exata, fora a convexidade ({gap:.1f} bp)")
cva = lambda d: [abs(x["value"][0] - d["result"]["incremental"][0]) for x in d["result"]["scenarios"] if x["name"].startswith("C\u00e2mbio")]
move = cva(done[3]), cva(done[8])
check(len(move[0]) == 2 and max(move[0]) < 1 and min(move[1]) > 1e5, "choque de cambio: nada muda no IPCA x CDI, muda no SOFR x CDI")

par = copy.deepcopy(U["models"][3]["trade"])
par["legs"][0]["rate"] = None
_, r = call("sales", "quotes", {**one, "trades": [par, TRADE]})
d = wait(r["id"])
t = d["result"]["trades"]
check(d["status"] == "pending" and t[0]["solved_leg"] == 0 and 0.06 < t[0]["level"] < 0.08 and abs(d["result"]["mtm_new"]) < 1 and t[1]["product"] != t[0]["product"],
      f"IPCA+ de 25 anos ao par ({t[0]['level'] * 100:.2f}%), junto com um trade simples")
light = json.dumps(call("sales", "quotes")[1])
check('"flows"' not in light and '"flows"' in json.dumps(call("sales", f"quotes/{r['id']}")[1]), "a lista vai sem os fluxos; o detalhe, com")

status, s = call("sales", "schedule", {"notional": 1e6, "start": U["date"], "end": "2034-12-23", "months": 6, "amort": "sac", "grace": 24})
f = s["flows"]
check(status == 200 and len(f) == 16 and [x[1] > 0 for x in f] == [False] * 4 + [True] * 12 and round(sum(x[1] for x in f), 2) == 1e6 and all(cal.is_bd(dt.date.fromisoformat(x[0])) for x in f),
      "cronograma: 16 semestres, 2 anos de carencia, soma exata, so dias uteis")
ref = dt.date.fromisoformat(U["date"])
f = cal.schedule(ref, dt.date(2028, 2, 10), 6)
check(f[0] == dt.date(2027, 2, 10) and len(f) == 3, "periodo quebrado fica no comeco")
check(cal.bd(dt.date(2026, 2, 13), dt.date(2026, 2, 19)) == 2 and cal.bd(dt.date(2026, 12, 24), dt.date(2026, 12, 23)) == -1 and cal.adjust(dt.date(2026, 11, 20)) == dt.date(2026, 11, 23),
      "calendario: carnaval, contagem negativa e 20 de novembro")


def refuses(word, change):
    m = copy.deepcopy(U["models"][0]["trade"])
    change(m, m["legs"][0])
    code, r = call("sales", "quotes", {**one, "trades": [m]})
    return code == 400 and word in r["error"]


check(refuses("somam", lambda m, l: l["flows"][3].__setitem__(1, 5e6)) and refuses("depois da anterior", lambda m, l: l["flows"][3].__setitem__(0, l["flows"][2][0]))
      and refuses("data invalida", lambda m, l: l["flows"][0].__setitem__(0, "2027-02-30")) and refuses("uma perna ativa", lambda m, l: l.update(side=-1))
      and refuses("so uma perna", lambda m, l: [x.update(rate=None) for x in m["legs"]]) and refuses("tenor", lambda m, l: l.update(kind="sofr", tenor="3M"))
      and refuses("ja comecou", lambda m, l: m["legs"][1].update(start="2026-06-23")) and refuses("alem das curvas", lambda m, l: l["flows"][-1].__setitem__(0, "2070-01-02"))
      and refuses("fluxos", lambda m, l: l.update(flows=[])) and refuses("desconhecido", lambda m, l: l.update(kind="x\nleg")), "dez erros de cronograma, cada um com a sua mensagem")
check(call("sales", "schedule", {"notional": 1e6, "start": "2027-01-04", "end": "2026-01-04", "months": 6, "amort": "bullet"})[0] == 400, "vencimento antes do inicio recusado")
tab = {}
for r in (xq.ROOT / "data" / f"b3_vertices_{U['date']}.csv").read_text(encoding="utf-8").splitlines()[1:]:
    k, dc, du, v = r.split(",")
    tab.setdefault(k, []).append((int(dc), int(du), float(v)))
check(all(cal.bd(ref, ref + dt.timedelta(dc)) == du for dc, du, _ in tab["PRE"] if dc > 1), f"nosso calendario = o da B3 nos {len(tab['PRE'])} vertices")
check(mercado_b3.spot(tab, mercado_b3.curves(tab))[1] < 5e-4, "dolar a termo por DI e cupom = curva de PTAX da B3 (menos de 5 bp)")
# ---- asiaticos
AS = {"product": "ndf_usd_asian", "side": 1, "notional": 2e7, "maturity_days": 126, "level": None}
ask = lambda **k: call("sales", "quotes", {**one, "trades": [{**AS, **k}]})
r = wait(ask()[1]["id"])["result"]["trades"][0]
b = wait(ask(product="ndf_usd")[1]["id"])["result"]["trades"][0]
check(0.98 * b["level"] < r["level"] < b["level"] and "21 dias" in r["product"], f"NDF asiatico ao par abaixo do comum: {r['level']:.4f} x {b['level']:.4f}")
opts = {p: wait(ask(product=p, average_days=63)[1]["id"])["result"] for p in ("call_usd_asian", "put_usd_asian")}
check(all(o["mtm_new"] > 0 and o["trades"][0]["level"] == desk.universe["spot"] and o["trades"][0]["average_days"] == 63 for o in opts.values()), "opcoes sobre a media: premio positivo, strike a vista")
fl = {p: wait(ask(product=p + "_usd_asian_float")[1]["id"])["result"]["mtm_new"] for p in ("call", "put", "ndf")}
check(fl["call"] > 0 and fl["put"] > 0 and abs(fl["call"] - fl["put"] - fl["ndf"]) < 1e-3, "strike flutuante: call - put = NDF, de ponta a ponta")
check([ask(product="call_usd_asian_float", level=5.6)[0], ask(product="call_usd_asian_float", average_days=1)[0]] == [400] * 2, "strike flutuante com strike digitado recusado")
check([ask(average_days=125)[0], ask(average_days=2.5)[0], ask(product="ndf_usd", average_days=21)[0], ask(average_days=0)[0]] == [400] * 4, "janela da media invalida recusada")
old = call("sales", "quotes", {**one, "trades": [TRADE]})[1]["id"]
wait(old)
f = desk.dir / old / "request.csv"
f.write_text("\n".join(x.rsplit(",", 4)[0] for x in f.read_text(encoding="utf-8").splitlines()) + "\n", encoding="utf-8")
call("trader", f"quotes/{old}/reprice", {"user": "T", "rates_bp": 5})
check(f.read_text(encoding="utf-8").splitlines()[0].endswith(",pair") and wait(old)["status"] == "pending", "pedido gravado sem a coluna do cambio fixo ainda recota")
f.write_text("\n".join(x.rsplit(",", 5)[0] for x in f.read_text(encoding="utf-8").splitlines()) + "\n", encoding="utf-8")
call("trader", f"quotes/{old}/reprice", {"user": "T", "rates_bp": 10})
check(wait(old)["status"] == "pending", "pedido gravado sem a coluna da media ainda recota")

# ---- extinguisher
XT = {"product": "usd_cdi", "side": 1, "notional": 2e7, "maturity_days": 504, "level": None}
ext = lambda x, base=XT: call("sales", "quotes", {**one, "set": None, "rating": "BB", "trades": [{**base, "extinguisher": x}]})
got = {k: wait(ext(x)[1]["id"])["result"] for k, x in {"no": None, "client": {"reference": "client"}, "third": {"reference": "BBB", "joint": 0.5, "recovery": 0.2}}.items()}
check(abs(got["client"]["incremental"][0]) < 1e-6 < got["third"]["incremental"][0] < got["no"]["incremental"][0], "extinguisher: CVA zero com o cliente, menor com terceiro")
check(all(abs(g["mtm_new"]) < 1 for g in got.values()) and len({g["trades"][0]["level"] for g in got.values()}) == 3 and "extingue com o cliente" in got["client"]["trades"][0]["product"], "extinguisher ao par: MtM zero, cada um com a sua taxa")
sw = wait(ext({"reference": "client", "recovery": 0.4}, U["models"][0]["trade"])[1]["id"])
check(sw["status"] == "pending" and "extingue com o cliente" in sw["result"]["trades"][0]["product"], "swap com cronograma e extinguisher cotada")
check([ext(x)[0] for x in ({"reference": "ZZ"}, {"reference": "client", "joint": 0.1}, {"reference": "BB", "joint": 1.5}, {"reference": "BB", "recovery": -1}, "BB")] == [400] * 5, "extinguisher invalido recusado")

# ---- salto do dolar no default
NDF = {"product": "ndf_usd", "side": 1, "notional": 2e7, "maturity_days": 504, "level": None}
jump = lambda pct, x=None: wait(call("sales", "quotes", {**one, "set": None, "rating": "BB", "client_fx_jump": pct, "trades": [{**NDF, "extinguisher": x}]})[1]["id"])
a, b, c = jump(0), jump(20), jump(20, {"reference": "client"})
base, up20, own = (x["result"] for x in (a, b, c))
near = lambda x, y: abs(x - y) < 1e-6 * abs(y)
check(base["trades"][0]["level"] == up20["trades"][0]["level"] > own["trades"][0]["level"] and near(up20["incremental"][0], next(s["value"][0] for s in base["scenarios"] if "default" in s["name"]))
      and up20["incremental"][0] > 1.3 * base["incremental"][0], f"salto de 20%: mesmo NDF, CVA {base['incremental'][0]:.0f} vira {up20['incremental'][0]:.0f}, igual ao cenario")
K = base["capital"]
check(K["method"] == "addon" and K["before"] == [0, 0, 0, 0, 0] and min(K["after"]) > 0 and abs(K["after"][1] - 0.08 * K["after"][0]) < 1e-6 * K["after"][1], "capital do NDF novo: BB, 8% da exposicao")
check("capital" not in json.dumps(call("sales", f"quotes/{a['id']}")[1]), "o Sales nao ve o custo do capital")
ladder = {k: {r[0]: r for r in x["jumps"]["after"]} for k, x in (("base", base), ("up20", up20))}
check(base["jumps"]["before"] == [] and near(ladder["base"][0][1], base["incremental"][0]) and ladder["base"][0][3] == 1 and near(ladder["base"][0.2][1], up20["incremental"][0]) and ladder["up20"][0.2][3] == 1
      and ladder["up20"][0.2][2] > ladder["up20"][0][2] >= 0, "escada do salto: a mesma com e sem salto no preco, e cada linha e a cotacao com aquele salto")
call("trader", f"quotes/{a['id']}/reprice", {"user": "T", "default_fx_pct": 20})
check(near(wait(a["id"])["result"]["incremental"][0], up20["incremental"][0]), "o trader pode impor o salto na recotacao")
check([call("sales", "quotes", {**one, "client_fx_jump": 900, "trades": [NDF]})[0], ext({"reference": "client", "fx_jump": 0.1})[0], ext({"reference": "BB", "fx_jump": 5})[0]] == [400] * 3
      and wait(ext({"reference": "BB", "joint": 0.5, "fx_jump": 0.2})[1]["id"])["status"] == "pending", "salto do terceiro cotado; salto invalido recusado")

# ---- vol Hull-White
h = wait(call("sales", "quotes", {**one, "set": None, "rating": "BB", "trades": [NDF]})[1]["id"])
cva = {"pca": h["result"]["incremental"][0]}
for m in ("hw1", "hw3"):
    call("trader", f"quotes/{h['id']}/reprice", {"user": "T", "rates_vol": m})
    x = wait(h["id"])
    cva[m] = x["result"]["incremental"][0]
    check(x["result"]["rates_vol"] == m and x["adjust"] == {"rates_vol": m} and x["result"]["trades"] == h["result"]["trades"], f"recotado com {m}: a taxa nao muda")
check(all(0 < abs(cva[m] / cva["pca"] - 1) < 0.10 for m in ("hw1", "hw3")) and call("trader", f"quotes/{h['id']}/reprice", {"user": "T", "rates_vol": "cir"})[0] == 400,
      "CVA do NDF depende pouco da vol de juros (%.1f%% e %.1f%%); modelo desconhecido recusado" % tuple(100 * (cva[m] / cva["pca"] - 1) for m in ("hw1", "hw3")))

# ---- desfecho e historico
w = call("sales", "quotes", {**one, "trades": [TRADE]})[1]["id"]
early = call("sales", f"quotes/{w}/close", {"user": "V", "outcome": "won"})[0]
m = wait(w)["result"]["fva"]["mean"]
call("trader", f"quotes/{w}/approve", {**OK, "version": 1, "basis": "mean"})
bad = [call("sales", f"quotes/{w}/close", {"user": "V", "outcome": "talvez"})[0], call("trader", f"quotes/{w}/close", {"user": "T", "outcome": "won"})[0]]
won = call("sales", f"quotes/{w}/close", {"user": "Vendas 1", "outcome": "won"})[0]
s = call("sales", f"quotes/{w}")[1]
check([early, *bad, won] == [409, 400, 404, 200] and s["status"] == "won" and s["fva"] == m, "so o Sales registra, so depois de aprovada; fechada mantem o preco visivel")
call("trader", f"quotes/{ids[0]}/approve", {**OK, "version": 1, "basis": "mean"})
call("sales", f"quotes/{ids[0]}/close", {"user": "Vendas 1", "outcome": "lost", "reason": "preco"})
shutil.copytree(desk.dir / w, desk.dir.parent / "date=2020-01-02" / w)
code, h = call("trader", "history")
row = {(r["date"], r["id"]): r for r in h}
a = row[desk.dir.name[5:], w]
check(code == 200 and len(h) == len(desk.quotes) + 1 and a["fva"] == a["mean"] == m and a["bp_value"] > 0 and row["2020-01-02", w] == {**a, "date": "2020-01-02"}
      and [row[desk.dir.name[5:], ids[0]][k] for k in ("status", "reason")] == ["lost", "preco"], "historico: todas as datas, com media, FVA aprovado e desfecho")
check([call("sales", "history")[0], call("trader", "history", key=KEYS["sales"])[0]] == [404, 403], "o historico e so do trader")

# ---- admin: excluir e restaurar
today, old = desk.dir.name[5:], {"date": "2020-01-02", "id": w}
code, rows = call("admin", "quotes")
check(code == 200 and len(rows) == len(h) and not any(r["deleted"] for r in rows) and not {"fva", "mean", "va"} & set(rows[0]), "admin ve todas as cotacoes, sem nenhum valor de FVA")
check([call("admin", "quotes", key=KEYS[k])[0] for k in ("sales", "trader")] == [403] * 2 and [call(r, "delete", {"user": "x", "items": [old]})[0] for r in ("sales", "trader")] == [404] * 2
      and [call("admin", p)[0] for p in ("universe", "history", "config", f"quotes/{w}")] == [404] * 4, "so o admin exclui, e ele so tem a lista")
DEL = {"user": "Admin 1", "reason": "duplicada", "items": [{"date": today, "id": w}, old]}
events = {k: (desk.dir.parent / f"date={k}" / w / "events.jsonl") for k in (today, "2020-01-02")}
was = {k: p.read_bytes() for k, p in events.items()}
bad = [{**DEL, "user": " "}, {**DEL, "reason": ""}, {**DEL, "items": []}, {**DEL, "items": [old, old]}, {**DEL, "items": [old, {"date": "../quotes", "id": w}]},
       {**DEL, "items": [old, {"date": today, "id": "Q9999"}]}, {**DEL, "items": [old, "Q0001"]}, {**DEL, "items": [{"date": [], "id": w}]}]
codes = [call("admin", "delete", b)[0] for b in bad]
check(codes == [400] * 8 and all(p.read_bytes() == was[k] for k, p in events.items()), "sem nome, sem motivo numa aprovada, ou com uma cotacao errada na lista: nada e excluido")
shown = len(call("sales", "quotes")[1])
code, rows = call("admin", "delete", DEL)
gone = {(r["date"], r["id"]) for r in rows if r["deleted"]}
check(code == 200 and gone == {(today, w), ("2020-01-02", w)} and call("admin", "delete", DEL)[0] == 409, "excluidas as duas, a de hoje e a de outra data; excluir de novo e recusado")
check([call(r, f"quotes/{w}")[0] for r in ("sales", "trader")] == [404] * 2 and len(call("sales", "quotes")[1]) == shown - 1 and w not in {r["id"] for r in call("trader", "quotes")[1]}
      and not gone & {(r["date"], r["id"]) for r in call("trader", "history")[1]}, "a excluida some do Sales, do trader e do historico")
check(call("trader", f"quotes/{w}/reprice", {"user": "T"})[0] == 404 and call("sales", f"quotes/{w}/requote", {"user": "V"})[0] == 404, "ninguem mexe numa excluida")
check(all(p.read_bytes().startswith(was[k]) and json.loads(p.read_text(encoding="utf-8").splitlines()[-1])["reason"] == "duplicada" for k, p in events.items()) and (desk.dir / w / "v1.json").is_file(), "os arquivos ficam, com quem excluiu e o motivo")
new = call("sales", "quotes", {**one, "trades": [TRADE]})[1]["id"]
check(new > w, "o numero de uma excluida nao volta a ser usado")
code, rows = call("admin", "delete", {"user": "Admin 1", "items": [{"date": today, "id": new}]})
for _ in range(400):
    if desk.state(new)["status"] != "pricing":
        break
    time.sleep(0.05)
check(code == 200 and desk.state(new)["status"] == "pending" and new not in {r["id"] for r in call("sales", "quotes")[1]}, "sem aprovacao, o motivo e opcional; excluida no meio do calculo, continua fora das telas")
code, rows = call("admin", "restore", {"user": "Admin 1", "items": DEL["items"]})
check(code == 200 and {r["id"] for r in rows if r["deleted"]} == {new} and call("trader", "history")[1] == h and call("sales", f"quotes/{w}")[1]["status"] == "won"
      and call("admin", "restore", {"user": "Admin 1", "items": DEL["items"]})[0] == 409, "restauradas, voltam como estavam, e o historico e o mesmo de antes")
server.shutdown()
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
