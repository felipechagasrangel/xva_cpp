"""Commodity na cotacao: tela, servidor, motor e banco.

    py tests/test_commodity.py build/Release/demo_quote.exe pasta_temporaria [node.exe]
"""
import json
import subprocess
import sys
import tempfile
import time
from contextlib import closing
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import xva_db  # noqa: E402
import xva_quotes as xq  # noqa: E402
from plot_xva import compose  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


exe, node = str(Path(sys.argv[1]).resolve()), sys.argv[3] if len(sys.argv) > 3 else None
Path(sys.argv[2]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[2]))
CSV = ROOT / "data" / "commodities_ilustrativo.csv"
desk = xq.Desk(exe, tmp / "store", 3, 1000, None, commodities=CSV)
plain = xq.Desk(exe, tmp / "plain", 3, 1000, None)
U = desk.commodities


def wait(d, q):
    for _ in range(1200):
        s = d.trader_view(q)
        if s["status"] != "pricing" and s.get("stress", {}).get("state") != "waiting":  # os cenarios chegam depois
            return s
        time.sleep(0.05)
    raise SystemExit("o calculo nao terminou")


def deal(product="ndf_cmdus", pair="BRENTBRL", quantity=5e4, side=1, days=252, **k):
    return {"product": product, "side": side, "quantity": quantity, "maturity_days": days, "level": None, "pair": pair, **k}


FX = {"product": "ndf_usd", "side": 1, "notional": 2e7, "maturity_days": 252, "level": None}


def ask(*trades, d=desk, **k):
    return d.submit({"user": "Vendas 1", "set": None, "rating": "A", "csa": "none", "trades": list(trades), **k})["id"]


def refused(f, part):
    try:
        f()
    except xq.Refused as e:
        return e.status == 400 and part in str(e)
    return False


check(sorted(U) == ["BRENTBRL", "COBREBRL", "SOJABRL"] and U["BRENTBRL"]["unit"] == "barril" and abs(U["BRENTBRL"]["spot"] / desk.universe["spot"] - 80) < 1e-6 and plain.commodities == {}
      and [p["pair"] for p in desk.universe["pairs"]] == ["USDBRL"], "servidor: lista as commodities do arquivo, e nao as confunde com moedas")

ids = {p: ask(deal(p)) for p in xq.COMMODITY}
ids |= {"usd": ask(FX), "jump": ask(deal(), client_fx_jump=25), "far": ask(deal("ndf_cmd", days=1008)), "swapped": ask(deal(side=-1))}
other = ask(FX, d=plain)
R = {k: wait(desk, q) for k, q in ids.items()}
check(all(s["status"] == "pending" for s in R.values()), f"os {len(xq.COMMODITY)} produtos sao calculados" + "".join(f"; {k}: {s['error']}" for k, s in R.items() if s["error"]))
T = {k: R[k]["result"]["trades"][0] for k in ids}
fut = 78 * (76 / 78) ** ((1 - 2 / 252 - 0.5) / 0.5)  # log-linear entre 0,5 e 1 ano
spot = U["BRENTBRL"]["spot"]
check(abs(T["ndf_cmdus"]["level"] / fut - 1) < 1e-4 and abs(R["ndf_cmdus"]["result"]["mtm_new"]) < 1, f"termo com strike em US$, ao par = o futuro na data do fixing ({T['ndf_cmdus']['level']:.4f})")
usd = R["usd"]["result"]["trades"][0]["level"]
check(abs(T["ndf_cmd"]["level"] / (T["ndf_cmdus"]["level"] * usd) - 1) < 1e-6, f"termo em R$, ao par = futuro x NDF de dolar ({T['ndf_cmd']['level']:.2f} = {T['ndf_cmdus']['level']:.2f} x {usd:.4f})")
check(all(abs(T[p]["level"] / (80 if "_cmdus" in p or "_cmdq" in p else spot) - 1) < 1e-8 for p in xq.COMMODITY if p[0] != "n") and all(abs(t["notional"] / (5e4 * spot) - 1) < 1e-8 for k, t in T.items() if k != "usd"), "opcao sem strike: o preco de hoje, na moeda do strike; notional = quantidade x preco de hoje")
check(T["ndf_cmdus_asian"]["product"] == "NDF asiático de Petróleo Brent, strike em US$, média de 21 dias" and T["put_cmd"]["product"] == "Put de Petróleo Brent, strike em R$", "o nome do produto diz a commodity, a moeda do strike e a media")
names = {"call_cmdq": "Call quanto de Petróleo Brent, strike em US$, câmbio fixo " + f"{desk.universe['spot']:.4f}".replace(".", ","), "put_cmdus_asian_last": "Put asiática de Petróleo Brent, strike em US$, média de 21 dias, PTAX final"}
check(all(T[k]["product"] == v for k, v in names.items()), "o nome tambem diz o cambio fixo e a PTAX final")

# ---- as tres formas de cambio
quanto = R["ndf_cmdq"]["result"]["commodities"][0]
check(quanto["quanto"] and abs(quanto["corr_usd"] + 0.30) < 1e-9 and abs(T["ndf_cmdq"]["level"] / quanto["quanto_future"] - 1) < 2e-3 and quanto["quanto_future_up"] < quanto["quanto_future"] < quanto["quanto_future_dn"] and quanto["quanto_future"] > quanto["future_usd"]
      and not R["ndf_cmdus"]["result"]["commodities"][0]["quanto"], f"quanto ao par: {T['ndf_cmdq']['level']:.2f}, acima do futuro ({quanto['future_usd']:.2f}) porque a correlacao com o dolar e negativa")
fx_risk = {k: next((x["value"] for x in R[k]["result"]["sensitivities"] if x["kind"] == "spot" and x["factor"] == "USDBRL"), [0, 0, 0]) for k in ("call_cmdq", "call_cmdus", "call_cmd")}
inc = {k: R[k]["result"]["incremental"][0] for k in fx_risk}
check(abs(fx_risk["call_cmdq"][0]) < 1e-6 * inc["call_cmdq"] and abs(fx_risk["call_cmdus"][0] / (0.01 * inc["call_cmdus"]) - 1) < 1e-6 and fx_risk["call_cmd"][0] > 0.02 * inc["call_cmd"], "dolar +1% com o preco em US$ parado: nada no quanto, 1% com strike em US$, mais que isso no composite")
check(T["ndf_cmdus_asian_last"]["level"] != T["ndf_cmdus_asian"]["level"] and abs(T["ndf_cmdus_asian_last"]["level"] / T["ndf_cmdus_asian"]["level"] - 1) < 2e-3, f"PTAX final x PTAX de cada dia, media de 21 dias: {T['ndf_cmdus_asian_last']['level']:.4f} x {T['ndf_cmdus_asian']['level']:.4f}")
one, last = (R["call_cmdus_asian" + x]["result"]["incremental"] for x in ("", "_last"))
check(one != last and all(abs(a / b - 1) < 0.02 for a, b in zip(one, last) if abs(b) > 1), f"opcao sobre a media com strike em US$, PTAX de cada dia x final: CVA {one[0]:.2f} x {last[0]:.2f}")
fixed = wait(desk, ask(deal("call_cmdq", fixed_fx=2 * desk.universe["spot"])))["result"]
check(abs(fixed["incremental"][0] / inc["call_cmdq"] - 2) < 1e-6 and abs(fixed["trades"][0]["fixed_fx"] / (2 * desk.universe["spot"]) - 1) < 1e-8, f"quanto: dobrar o cambio fixo dobra o CVA ({fixed['incremental'][0]:.4f} x {inc['call_cmdq']:.4f}; strikes {fixed['trades'][0]['level']} e {T['call_cmdq']['level']})")
corr = {x["name"][-10:]: x["value"] for x in R["ndf_cmdq"]["result"]["scenarios"] if "Correla" in x["name"]}
check(len(corr) == 2 and corr["+10 pontos"][0] < R["ndf_cmdq"]["result"]["incremental"][0] < corr["-10 pontos"][0], "cenarios de correlacao: mais correlacao, menos CVA num quanto comprado")
check(R["usd"]["result"]["incremental"] == wait(plain, other)["result"]["incremental"], "ter commodities no mercado nao muda a cotacao de um NDF de dolar")

# ---- risco
r = R["ndf_cmdus"]["result"]
g = r["commodities"][0]
check(len(r["commodities"]) == 1 and abs(g["future_usd"] - 76) < 1e-3 and g["vol_usd"] == 0.34 and g["vol_pfe"] > g["vol"] and R["usd"]["result"]["commodities"] == [], "o trader recebe futuro, vols e ultimo prazo cotado; o PFE usa a vol historica")
sens = {x["factor"]: x["value"] for x in r["sensitivities"] if x["kind"] == "spot"}
q = ids["ndf_cmdus"]


def bump(**a):
    desk.reprice(q, {"user": "T", **a})
    return wait(desk, q)["result"]["incremental"]


up, dn = bump(fx_pct=1), bump(fx_pct=-1)
gap = [abs(sens["USDBRL"][i] / ((up[i] - dn[i]) / 2) - 1) for i in range(3)]
check(max(gap) < 0.01, f"risco de dolar +1% = recalculo com o dolar em +1% e -1%, com a commodity junto (maior diferenca {100 * max(gap):.2f}%)")
dv = {f: sum(x["value"][0] for x in r["sensitivities"] if (x["kind"], x["factor"]) == (k, f)) for k, f in (("curve", "USD"), ("future", "BRENT curva"))}
want = -r["incremental"][0] * (1 - 2 / 252) * 1e-4  # tudo e proporcional ao dolar a termo: o CVA escala com exp(-taxa x prazo)
check(abs(dv["USD"] / want - 1) < 1e-3 and dv["BRENT curva"] > 0, f"risco de +1 bp na taxa do dolar, com o futuro parado = conta exata ({dv['USD']:.4f} x {want:.4f}); curva futura mais inclinada: CVA sobe")
sc = {x["name"]: x["value"] for x in r["scenarios"]}
check(sc["Commodity em US$ +20%"][0] > r["incremental"][0] > sc["Commodity em US$ -20%"][0] and not any("Commodity" in x["name"] for x in R["usd"]["result"]["scenarios"]), "cenarios de commodity, so quando ha uma no pedido")
check(R["jump"]["result"]["incremental"][0] > 1.2 * r["incremental"][0], f"dolar +25% no default do cliente: CVA {r['incremental'][0]:,.0f} -> {R['jump']['result']['incremental'][0]:,.0f}")
check(R["swapped"]["result"]["incremental"][0] != r["incremental"][0] and R["far"]["result"]["commodities"][0]["maturity"] > R["far"]["result"]["commodities"][0]["last_quote"], "vendido difere de comprado; prazo alem do ultimo futuro chega marcado ao trader")
hw = bump(rates_vol="hw1")
check(abs(hw[0] / r["incremental"][0] - 1) < 0.05, "Hull-White com commodity")

# ---- recusas
bad = [(deal(pair="OUROBRL"), "escolha a commodity"), (deal(pair=None), "escolha a commodity"), (deal(pair="USDBRL"), "escolha a commodity"), (deal(quantity=None), "quantidade"), (deal(quantity=-1), "quantidade"), (deal(quantity=1e-3), "notional"),
       (deal(notional=1e6), "informe a quantidade"), ({**FX, "quantity": 5}, "so em commodity"), ({**FX, "pair": "BRENTBRL"}, "nao esta no mercado"), (deal(average_days=5), "asiaticos"), (deal("ndf_cmd_asian", average_days=251), "media"), (deal("call_cmdx", pair=None), "produto"), (deal("call_cmdusd_asian", pair=None), "produto"), (deal("ndf_cmdq_asian_last", pair=None), "produto"), (deal(fixed_fx=5), "so no quanto"), (deal("ndf_cmdq", fixed_fx=0), "cambio fixo")]
wrong = [str(t) for t, part in bad if not refused(lambda: ask(t), part)]
check(not wrong and refused(lambda: ask(deal(), d=plain), "--commodities"), f"{len(bad) + 1} pedidos invalidos recusados com o motivo" + (f". Passaram: {wrong}" if wrong else ""))

# ---- Sales e banco
s = desk.sales_view(ids["ndf_cmd"])
check(s["trades"][0]["quantity"] == 5e4 and "commodities" not in s and "fva" not in s and "sensitivities" not in s, "o Sales ve a quantidade, e nao o FVA nem o risco")
with closing(xva_db.connect(tmp / "x.db", write=True)) as con:
    xva_db.load_quotes(con, tmp / "store")
    rows = {x[0]: x[1:] for x in con.execute("SELECT quote, product, pair, quantity, fixed_fx FROM quote_trades")}
check(rows[ids["ndf_cmd"]] == ("ndf_cmd", "BRENTBRL", 5e4, None) and rows[ids["usd"]] == ("ndf_usd", None, None, None) and rows[ids["call_cmdq"]] == ("call_cmdq", "BRENTBRL", 5e4, desk.universe["spot"]), "banco: commodity, quantidade e cambio fixo gravados")

# ---- mercado com vols implicitas e historicas separadas, e moedas junto
both = xq.Desk(exe, tmp / "both", 3, 200, None, currencies=ROOT / "data" / "moedas_ilustrativo.csv", commodities=CSV)
x = wait(both, ask(deal(), {**FX, "pair": "MXNBRL"}, d=both))
check(x["status"] == "pending" and len(x["result"]["commodities"]) == len(x["result"]["currencies"]) == 1, "moedas e commodities no mesmo pedido")

# ---- smile: cada opcao com a vol do strike dela
SM = ROOT / "data" / "smile_ilustrativo.csv"
bent = xq.Desk(exe, tmp / "bent", 3, 1000, None, commodities=CSV, smile=SM)
deals = [deal("call_cmdus", level=100.0), deal("put_cmdus", level=55.0), deal("call_cmd", level=600.0), deal("ndf_cmdus", level=76.0)]
pair = [(wait(bent, ask(t, d=bent)), wait(desk, ask(t))) for t in deals]
v = [s["result"]["trades"][0] for s, _ in pair]
check(bent.universe["smile_file"] == SM.name and desk.universe["smile_file"] == "", "smile: a tela sabe de que arquivo ele veio")
check(all(s["status"] == p["status"] == "pending" for s, p in pair) and all(t["vol_strike"] > t["vol_atm"] + 0.005 for t in v[:3]) and "vol_atm" not in v[3] and all("vol_atm" not in p["result"]["trades"][0] for _, p in pair),
      "smile: o trader ve a vol no dinheiro e a do strike em cada opcao; no termo e sem o arquivo, nada")
cva = [(s["result"]["incremental"][0], p["result"]["incremental"][0]) for s, p in pair]
check(all(a > 1.02 * b for a, b in cva[:3]) and cva[3][0] == cva[3][1], "smile: o CVA das opcoes longe do dinheiro sobe, e o do termo nao muda nem o ultimo digito")
check("vol_" not in json.dumps(bent.sales_view(pair[0][0]["id"])), "smile: o Sales nao recebe as vols")

if node:
    (tmp / "p.html").write_text(compose(xq.WEB / "quote_sales.html", {}), encoding="utf-8")
    (tmp / "u.json").write_text(json.dumps(desk.universe), encoding="utf-8")
    p = subprocess.run([node, str(ROOT / "tests/commodity_form.js"), str(tmp / "p.html"), str(tmp / "u.json")], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        check(False, "tela: " + p.stderr[-600:])
    else:
        out = json.loads(p.stdout)
        for ok, what in out["checks"]:
            check(ok, what)
        got = [wait(desk, desk.submit(b)["id"]) for b in out["sent"].values() if b]
        check(len(got) == 4 and all(s["status"] == "pending" for s in got) and got[0]["result"]["trades"][0]["level"] == 9300.5, "da tela ao motor: os pedidos montados na tela sao calculados")
else:
    print("[PULADO] testes da tela: Node nao encontrado")
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
