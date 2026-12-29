"""Europeia, collar, spread e digital de cambio na cotacao: tela, servidor, motor e banco.

    py tests/test_fx_options.py build/Release/demo_quote.exe pasta_temporaria [node.exe]
"""
import json
import math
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
desk = xq.Desk(exe, tmp / "store", 3, 1000, None, currencies=ROOT / "data" / "moedas_ilustrativo.csv")
bent = xq.Desk(exe, tmp / "smile", 3, 1000, None, smile=ROOT / "data" / "smile_ilustrativo.csv", commodities=ROOT / "data" / "commodities_ilustrativo.csv")


def wait(q, d=None):
    d = d or desk
    for _ in range(1200):
        s = d.trader_view(q)
        if s["status"] != "pricing" and s.get("stress", {}).get("state") != "waiting":  # os cenarios chegam depois
            return s
        time.sleep(0.05)
    raise SystemExit("o calculo nao terminou")


def deal(product, level=None, level2=None, side=1, days=504, **k):
    return {"product": product, "side": side, "notional": 2e7, "maturity_days": days, "level": level, **({} if level2 is None else {"level2": level2}), **k}


def ask(*trades, d=None, **k):
    return (d or desk).submit({"user": "Vendas 1", "set": None, "rating": "A", "csa": "none", "trades": list(trades), **k})["id"]


def refused(t, part):
    try:
        ask(t)
    except xq.Refused as e:
        return e.status == 400 and part in str(e)
    return False


S = desk.universe["spot"]
lo, hi = round(0.95 * S, 4), round(1.3 * S, 4)
asks = {"call": deal("call_usd", hi), "put": deal("put_usd", hi), "ndf": deal("ndf_usd", hi), "put_lo": deal("put_usd", lo), "call_lo": deal("call_usd", lo), "atm": deal("call_usd"),
        "collar": deal("collar_usd", lo, hi), "sold": deal("collar_usd", lo, hi, side=-1), "zero_call": deal("collar_usd", lo), "zero_put": deal("collar_usd", None, hi),
        "cs": deal("call_spread_usd", lo, hi), "ps": deal("put_spread_usd", lo, hi), "up": deal("digital_call_usd", hi), "dn": deal("digital_put_usd", hi), "mxn": deal("collar_usd", 0.2, 0.5, pair="MXNBRL")}
ids = {k: ask(t) for k, t in asks.items()}
R = {k: wait(q) for k, q in ids.items()}
check(all(s["status"] == "pending" for s in R.values()), "os produtos sao calculados" + "".join(f"; {k}: {s['error']}" for k, s in R.items() if s["error"]))
v = {k: s["result"]["mtm_new"] for k, s in R.items()}
t = {k: s["result"]["trades"][0] for k, s in R.items()}
inc = {k: s["result"]["incremental"] for k, s in R.items()}
check(abs(v["call"] - v["put"] - v["ndf"]) < 1, f"call - put = NDF no mesmo strike ({v['call']:.0f} - {v['put']:.0f} = {v['ndf']:.0f})")
check(abs(v["collar"] - (v["call"] - v["put_lo"])) < 1 and v["sold"] == -v["collar"], "collar = call do strike maior - put do menor; vendido e o oposto")
check(abs(v["cs"] - (v["call_lo"] - v["call"])) < 1 and abs(v["ps"] - (v["put"] - v["put_lo"])) < 1, "spreads = diferenca das duas opcoes")
check(abs(v["zero_call"]) < 1 and abs(v["zero_put"]) < 1 and t["zero_call"]["level"] == lo and t["zero_call"]["level2"] > lo and t["zero_put"]["level"] < hi and abs(t["zero_put"]["level2"] - hi) < 1e-9,
      f"collar de custo zero: put a {lo:.4f} pede call a {t['zero_call']['level2']:.4f}")
check(0 < v["up"] < 2e7 and 0 < v["dn"] < 2e7 and v["up"] + v["dn"] < 2e7, f"digital: {v['up']:.0f} se subir, {v['dn']:.0f} se cair; a soma e o valor pago, descontado")
check(abs(t["atm"]["level"] - S) < 1e-9 and t["collar"]["product"] == "Collar USD" and t["mxn"]["product"] == "Collar MXN" and t["dn"]["product"] == "Digital USD, paga se cair", "strike vazio: a vista. O nome leva a moeda")
check(inc["call"][1] == 0 and inc["call"][0] > 0 and inc["collar"][0] > 0 and inc["collar"][1] > 0, "a call comprada so tem CVA; o collar tem CVA e DVA")

pairs = {k: (wait(ask(asks[k], d=bent), bent), s) for k, s in R.items() if k in ("collar", "zero_call", "dn", "call")}
b = {k: x[0]["result"] for k, x in pairs.items()}
legs = b["collar"]["trades"][0]["vol_legs"]
check(len(legs) == 2 and sorted(round(x[0], 4) for x in legs) == [lo, hi] and all(abs(x[2] - x[1]) > 1e-4 for x in legs) and "vol_legs" not in b["call"]["trades"][0], "smile: o trader ve a vol de cada ponta do collar")
check(abs(b["zero_call"]["mtm_new"]) < 1 and abs(b["zero_call"]["trades"][0]["level2"] - t["zero_call"]["level2"]) > 1e-3, "smile: o custo zero continua zero, com outro strike")
check("vol_" not in json.dumps(bent.sales_view("Q0001")), "smile: o Sales nao recebe as vols")

# barreira
H = round(0.93 * S, 4)
bars = {f"{o}_{k}_{w[0]}": deal(f"{o}_{k}_usd", hi, barrier=H, monitoring=w) for o in ("call", "put") for k in ("in", "out") for w in ("continuous", "daily")}
sent = {(k, d is bent): (ask(t, d=d), d) for k, t in {**bars, "e": deal("call_usd", hi)}.items() for d in (desk, bent)}
B = {k: wait(q, d) for k, (q, d) in sent.items()}
bad = [s["error"] for s in B.values() if s["status"] != "pending"]
check(not bad, "barreira: as 8 combinacoes sao calculadas, com e sem smile" + "".join(f"; {e}" for e in bad))
m = {k: s["result"]["mtm_new"] for k, s in B.items()}
vb = {k: s["result"]["trades"][0].get("vol_barrier") for k, s in B.items()}
check(all(abs(m[f"call_in_{w}", x] + m[f"call_out_{w}", x] - m["e", x]) < 1 for w in "cd" for x in (False, True)), f"knock-in + knock-out = europeia ({m['call_in_c', True]:.0f} + {m['call_out_c', True]:.0f} = {m['e', True]:.0f})")
check(m["call_out_d", False] > m["call_out_c", False] > 0 and m["put_out_c", False] > 0, "so o fixing de cada dia: o knock-out morre menos e vale mais")
gap = max(abs(vb[k]["one_vol"] - m[k]) / vb[k]["european"] for k in vb if vb[k])
check(gap < 1e-3, f"o preco com a vol do strike, na tela do trader, e o do motor (pior: {100 * gap:.3f}% da europeia)")
check(all(abs(vb[k]["smile"] - vb[k]["one_vol"]) < 1e-6 * vb[k]["european"] for k in vb if vb[k] and not k[1]) and all(abs(vb[k]["smile"] - vb[k]["one_vol"]) > 1e-4 * vb[k]["european"] for k in vb if vb[k] and k[1]),
      f"sem smile o vanna-volga nao muda nada; com smile, muda ({vb['put_out_c', True]['one_vol']:.0f} -> {vb['put_out_c', True]['smile']:.0f} no knock-out da put)")
s = desk.sales_view(sent["call_out_c", False][0])
check("vol_" not in json.dumps(s) and s["priced"][0]["barrier"] == H and s["priced"][0]["product"] == "Call knock-out USD", "o Sales ve a barreira, e nao o ajuste do smile")
check(refused(deal("call_out_usd", hi), "barreira") and refused(deal("call_out_usd", hi, barrier=S), "diferente do cambio") and refused(deal("call_out_usd", hi, barrier=round(1.1 * S, 4)), "nunca paga") and refused(deal("put_out_usd", lo, barrier=round(0.97 * S, 4)), "nunca paga")
      and refused(deal("call_usd", hi, barrier=H), "so em knock") and refused(deal("call_in_usd", hi, barrier=H, monitoring="weekly"), "continuous ou daily"), "recusas da barreira: falta, no cambio de hoje, knock-out que nunca paga, em outro produto")

# lookback
looks = {f"{o}{f}_{w[0]}": deal(f"lookback_{o}_usd{f}", None if f else lo, monitoring=w) for o in ("call", "put") for f in ("", "_float") for w in ("continuous", "daily")}
sent = {(k, d is bent): (ask(t, d=d), d) for k, t in {**looks, "e": deal("call_usd", lo), "ndf": deal("ndf_usd", lo)}.items() for d in (desk, bent)}
B = {k: wait(q, d) for k, (q, d) in sent.items()}
bad = [s["error"] for s in B.values() if s["status"] != "pending"]
check(not bad, "lookback: as 8 combinacoes sao calculadas, com e sem smile" + "".join(f"; {e}" for e in bad))
m = {k: s["result"]["mtm_new"] for k, s in B.items()}
vb = {k: s["result"]["trades"][0].get("vol_barrier") for k, s in B.items()}
check(abs(m["call_c", False] - m["put_float_c", False] - m["ndf", False]) < 1 and m["call_c", True] > m["e", True] and m["call_c", False] > m["call_d", False], f"lookback: maximo - K = (maximo - final) + NDF; vale mais que a europeia ({m['call_c', False]:.0f} contra {m['e', False]:.0f}) e que a de fixing diario")
gap = max(abs(vb[k]["one_vol"] / m[k] - 1) for k in vb if vb[k])
check(gap < 2e-3 and all((abs(vb[k]["smile"] / vb[k]["one_vol"] - 1) > 1e-4) == k[1] for k in vb if vb[k]), f"lookback: o preco na tela do trader e o do motor (pior: {100 * gap:.2f}%), e o ajuste so muda algo com smile")
s = desk.sales_view(sent["put_float_d", False][0])
check("vol_" not in json.dumps(s) and s["priced"][0]["product"] == "Put lookback USD, strike = máximo" and s["priced"][0]["monitoring"] == "daily", "o Sales ve a lookback, e nao o ajuste do smile")
check(refused(deal("lookback_call_usd_float", lo), "maximo ou o minimo") and refused(deal("lookback_put_usd", lo, monitoring="weekly"), "continuous ou daily") and refused(deal("lookback_put_usd", lo, barrier=H), "so em knock"), "recusas da lookback: strike no flutuante, observacao invalida, com barreira")

# americana
mid = round(1.02 * S, 4)
amer = {"am_put": deal("american_put_usd", mid), "am_call": deal("american_call_usd", mid), "eu_put": deal("put_usd", mid), "eu_call": deal("call_usd", mid), "am_deep": deal("american_put_usd", round(1.5 * S, 4))}
sent = {(k, d is bent): (ask(t, d=d), d) for k, t in amer.items() for d in (desk, bent)}
B = {k: wait(q, d) for k, (q, d) in sent.items()}
bad = [s["error"] for s in B.values() if s["status"] != "pending"]
check(not bad, "americana: call e put sao calculadas, com e sem smile" + "".join(f"; {e}" for e in bad))
m = {k: s["result"]["mtm_new"] for k, s in B.items()}
va = {k: s["result"]["trades"][0].get("vol_american") for k, s in B.items()}
check(all(m["am_" + o, z] >= m["eu_" + o, z] - 1 for o in ("put", "call") for z in (False, True)) and m["am_put", False] > 1.05 * m["eu_put", False], f"americana: vale pelo menos a europeia (put: {m['am_put', False]:.0f} contra {m['eu_put', False]:.0f})")
gap = max(max(abs(va[k]["price"] / m[k] - 1), 0 if k[0] == "am_deep" else abs(va[k]["european"] / m["eu" + k[0][2:], k[1]] - 1)) for k in va if va[k])
check(gap < 2e-3, f"americana: os precos na tela do trader sao os do motor (pior: {100 * gap:.2f}%)")
check(va["am_deep", False]["now"] and not va["am_put", False]["now"] and 0 < va["am_put", False]["exercise"] < S < va["am_call", False]["exercise"] and va["eu_put", False] is None, "americana: o trader ve o nivel de exercicio de hoje, e o aviso quando ja vale exercer")
s = desk.sales_view(sent["am_put", False][0])
check("vol_" not in json.dumps(s) and s["priced"][0]["product"] == "Put americana USD", "o Sales ve a americana, e nao o nivel de exercicio")
check(refused(deal("american_put_usd", hi, barrier=H), "so em knock") and refused(deal("american_put_usd", hi, monitoring="daily"), "so em knock") and refused(deal("american_put_usd", lo, hi), "so em collar"), "recusas da americana: barreira, observacao e segundo strike")

check(refused(deal("collar_usd"), "pelo menos um") and refused(deal("call_spread_usd", lo), "dois strikes") and refused(deal("put_spread_usd", hi, lo), "maior que o primeiro") and refused(deal("call_usd", lo, hi), "so em collar")
      and refused(deal("collar_usd", lo, lo), "maior que o primeiro") and refused(deal("pre_cdi", 0.1, 0.2), "so em collar"), "recusas do servidor: strikes que faltam, sobram ou estao trocados")
err = wait(ask(deal("collar_usd", 5 * S)))
check(err["status"] == "error" and "custo zero" in err["error"], "put acima do termo nao tem collar de custo zero: o erro diz por que")
with closing(xva_db.connect(tmp / "x.db", write=True)) as con:
    xva_db.load_quotes(con, tmp / "store")
    kept = {tuple(r) for r in con.execute("SELECT product, barrier, monitoring FROM quote_trades")}
    got = {tuple(r) for r in con.execute("SELECT product, level, level2 FROM quote_trades WHERE product IN ('collar_usd', 'call_usd')")}
check(("put_in_usd", H, "daily") in kept, "banco: guarda a barreira e a observacao")
check(("lookback_put_usd_float", None, "daily") in kept, "banco: guarda a lookback")
check(("american_put_usd", None, None) in kept, "banco: guarda a americana")
check(("collar_usd", lo, hi) in got and ("collar_usd", lo, None) in got and ("call_usd", hi, None) in got, "banco: guarda os dois strikes pedidos")
if node:
    (tmp / "p.html").write_text(compose(xq.WEB / "quote_sales.html", {}), encoding="utf-8")
    (tmp / "u.json").write_text(json.dumps(desk.universe), encoding="utf-8")
    p = subprocess.run([node, str(ROOT / "tests/fx_option_form.js"), str(tmp / "p.html"), str(tmp / "u.json")], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        check(False, "tela: " + p.stderr[-600:])
    else:
        out = json.loads(p.stdout)
        for ok, what in out["checks"]:
            check(ok, what)
        got = [wait(desk.submit(b)["id"]) for b in out["sent"].values() if b]
        check(len(got) == 6 and all(s["status"] == "pending" for s in got) and abs(got[0]["result"]["mtm_new"]) < 1, "da tela ao motor: os pedidos montados na tela sao calculados")
else:
    print("[PULADO] testes da tela: Node nao encontrado")
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
