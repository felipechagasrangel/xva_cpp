"""Cap e floor de juros na cotacao: tela, servidor, motor e banco.

    py tests/test_cap_floor.py build/Release/demo_quote.exe pasta_temporaria [node.exe]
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
desk = xq.Desk(exe, tmp / "store", 3, 1000, None)


def wait(q):
    for _ in range(1200):
        s = desk.trader_view(q)
        if s["status"] != "pricing" and s.get("stress", {}).get("state") != "waiting":  # os cenarios chegam depois
            return s
        time.sleep(0.05)
    raise SystemExit("o calculo nao terminou")


def deal(product, tenor=None, level=None, side=1, days=504):
    return {"product": product, "side": side, "notional": 1e7, "maturity_days": days, "level": level, "tenor": tenor}


def ask(*trades, **k):
    return desk.submit({"user": "Vendas 1", "set": None, "rating": "A", "csa": "none", "trades": list(trades), **k})["id"]


def refused(t, part):
    try:
        ask(t)
    except xq.Refused as e:
        return e.status == 400 and part in str(e)
    return False


RATE = ("cap_cdi", "floor_cdi", "cap_sofr", "floor_sofr")
ids = {(p, t): ask(deal(p, t)) for p in RATE for t in (xq.PAYMENTS if p.endswith("cdi") else xq.TENORS)}
ids |= {"cap": ask(deal("cap_cdi", level=0.13)), "floor": ask(deal("floor_cdi", level=0.13)), "swap": ask(deal("pre_cdi", level=0.13, side=-1)),
        "sold": ask(deal("cap_cdi", level=0.13, side=-1)), "default": ask(deal("cap_sofr"))}
R = {k: wait(q) for k, q in ids.items()}
check(all(s["status"] == "pending" for s in R.values()), "cap e floor de CDI, SOFR 1D e Term em todos os prazos de pagamento sao calculados" + "".join(f"; {k}: {s['error']}" for k, s in R.items() if s["error"]))
mtm = {k: s["result"]["mtm_new"] for k, s in R.items()}
trade = {k: s["result"]["trades"][0] for k, s in R.items()}
check(all(mtm["cap_cdi", t] > 0 and math.isclose(mtm["cap_cdi", t], mtm["floor_cdi", t], abs_tol=0.01) for t in xq.PAYMENTS)
      and all(mtm["cap_sofr", t] > 0 and math.isclose(mtm["cap_sofr", t], mtm["floor_sofr", t], abs_tol=0.01) for t in xq.TENORS), "strike vazio: no dinheiro, cap e floor valem o mesmo")
check(abs(mtm["cap"] - mtm["floor"] - mtm["swap"]) < 0.01, f"cap - floor = swap que recebe CDI e paga pre ({mtm['cap']:.2f} - {mtm['floor']:.2f} = {mtm['swap']:.2f})")
inc = {k: s["result"]["incremental"] for k, s in R.items()}
check(inc["cap"][0] > 1 and inc["cap"][1] == 0 and inc["sold"][0] == 0 and inc["sold"][1] > 1 and mtm["sold"] == -mtm["cap"],
      f"comprada so tem CVA ({inc['cap'][0]:.0f}); vendida so tem DVA ({inc['sold'][1]:.0f})")
names = [trade[k]["product"] for k in (("cap_cdi", "6M"), ("floor_cdi", "end"), ("cap_sofr", "3M"), ("floor_sofr", "1D"), "default")]
check(names == ["Cap de CDI, semestral", "Floor de CDI, um pagamento no fim", "Cap de Term SOFR 3M", "Floor de SOFR 1D, trimestral", "Cap de Term SOFR 3M"], "o nome diz o indexador e o pagamento")

q = ids["cap_cdi", "6M"]
sens = R["cap_cdi", "6M"]["result"]["sensitivities"]
desk.reprice(q, {"user": "T", "vol_pct": 20})
up = wait(q)["result"]
desk.reprice(q, {"user": "T", "rates_bp": 100})
hi = wait(q)["result"]
check(up["mtm_new"] > 1.1 * mtm["cap_cdi", "6M"] and up["incremental"][0] > inc["cap_cdi", "6M"][0], f"vol +20% encarece o cap e o CVA ({mtm['cap_cdi', '6M']:.0f} -> {up['mtm_new']:.0f})")
check(hi["trades"][0]["level"] == trade["cap_cdi", "6M"]["level"] and hi["mtm_new"] > 1.3 * mtm["cap_cdi", "6M"], f"juro +100 bp: o strike pedido fica, e o cap vale mais ({hi['mtm_new']:.0f})")
check(any(x["kind"] == "curve" and x["factor"] == "DI" and any(abs(v) > 0 for v in x["value"]) for x in sens), "o trader recebe o DV01 do cap")

check(refused(deal("cap_cdi", "2M"), "pagamento") and refused(deal("cap_cdi", "1D"), "pagamento") and refused(deal("cap_sofr", "end"), "tenor") and refused(deal("cap_cdi", level=14), "entre 0 e 100%")
      and refused(deal("cap_cdi", level=0), "entre 0 e 100%") and refused(deal("floor_sofr", "6M", days=126), "passar do tenor") and refused({**deal("cap_sofr"), "pair": "MXNBRL"}, "par")
      and refused(deal("pre_cdi", "6M"), "tenor") and refused({**deal("cap_cdi"), "average_days": 5}, "media"), "recusas do servidor: pagamento, tenor, strike em pontos, prazo curto, moeda e media")
csv = tmp / "bad.csv"
csv.write_text("product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx\ncap_cdi,1,1e7,504,14,,,,,,,,\n", encoding="utf-8")
p = subprocess.run([exe, "--request", str(csv), "--new-rating", "A", "--out", str(tmp / "bad.json")], capture_output=True, text=True, encoding="utf-8", errors="replace")
check(p.returncode != 0 and "strike de cap ou floor" in p.stderr, "sem o servidor, o motor tambem recusa strike de 1400%")

with closing(xva_db.connect(tmp / "x.db", write=True)) as con:
    xva_db.load_quotes(con, tmp / "store")
    got = {tuple(r) for r in con.execute("SELECT product, tenor FROM quote_trades WHERE product LIKE 'cap%' OR product LIKE 'floor%'")}
check(got == {(p, t) for p in RATE for t in (xq.PAYMENTS if p.endswith("cdi") else xq.TENORS)}, "banco: guarda o produto e o pagamento de cada cap e floor")
if node:
    (tmp / "p.html").write_text(compose(xq.WEB / "quote_sales.html", {}), encoding="utf-8")
    (tmp / "u.json").write_text(json.dumps(desk.universe), encoding="utf-8")
    p = subprocess.run([node, str(ROOT / "tests/cap_floor_form.js"), str(tmp / "p.html"), str(tmp / "u.json")], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        check(False, "tela: " + p.stderr[-600:])
    else:
        out = json.loads(p.stdout)
        for ok, what in out["checks"]:
            check(ok, what)
        got = [wait(desk.submit(b)["id"]) for b in out["sent"].values() if b]
        check(len(got) == 2 and all(s["status"] == "pending" for s in got) and abs(got[0]["result"]["trades"][0]["level"] - 0.1375) < 1e-12, "da tela ao motor: os pedidos montados na tela sao calculados")
else:
    print("[PULADO] testes da tela: Node nao encontrado")
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
