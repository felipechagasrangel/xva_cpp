"""CSA bilateral e unilateral no fluxo de cotacao: tela, servidor, motor e banco.

    py tests/test_csa.py build/Release/demo_quote.exe pasta_temporaria [node.exe]

Sem o Node, os testes da tela sao pulados (e avisados); o resto roda.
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
desk = xq.Desk(exe, tmp / "store", 3, 400, None)
NEW = {"user": "Vendas 1", "set": None, "rating": "A"}


def trade(product="pre_cdi", side=1, days=1260, notional=3e7):
    return {"product": product, "side": side, "notional": notional, "maturity_days": days, "level": None}


def wait(q):
    for _ in range(1200):
        s = desk.trader_view(q)
        if s["status"] != "pricing":
            return s
        time.sleep(0.05)
    raise SystemExit("o calculo nao terminou")


def ask(csa, *trades):
    return desk.submit({**NEW, "csa": csa, "trades": list(trades) or [trade()]})["id"]


def refused(f, part=""):
    try:
        f()
    except xq.Refused as e:
        return e.status == 400 and part in str(e)
    return False


# ---- o que o servidor aceita, e como completa
C = {"posts": "client", "threshold_cpty": 1e6, "mta_cpty": 2e5, "mpor_days": 5}
O = {"posts": "own", "threshold_own": 1e6, "mta_cpty": 2e5, "mta_own": 3e5, "mpor_days": 5}
B = {"threshold_cpty": 1e6, "mta_cpty": 2e5, "mpor_days": 5}
check(desk.csa(C) == {**C, "mta_own": 2e5, "reuse": True} and desk.csa(O) == {**O, "reuse": True}, "servidor: unilateral completa o MTA que falta e nao inventa threshold")
check(desk.csa(B) == {**B, "posts": "both", "threshold_own": 1e6, "mta_own": 2e5, "reuse": True}, "servidor: sem dizer quem entrega = bilateral, com o nosso lado igual ao do cliente")
check(all(desk.csa(desk.csa(x)) == desk.csa(x) for x in (B, C, O)) and desk.csa({**C, "threshold_own": None}) == desk.csa(C), "servidor: conferir de novo o que ja conferiu nao muda nada")
bad = {
    "threshold de quem nao entrega (cliente)": ({**O, "threshold_cpty": 0}, "so quem entrega"), "threshold de quem nao entrega (nos)": ({**C, "threshold_own": 0}, "so quem entrega"),
    "falta o threshold do cliente": ({k: v for k, v in C.items() if k != "threshold_cpty"}, "threshold do cliente"), "falta o MTA": ({k: v for k, v in C.items() if k != "mta_cpty"}, "MTA do cliente"),
    "falta o MPOR": ({k: v for k, v in O.items() if k != "mpor_days"}, "MPOR"), "so nos, sem threshold": ({k: v for k, v in O.items() if k != "threshold_own"}, "threshold nosso"),
    "MPOR zero": ({**C, "mpor_days": 0}, "MPOR"), "MPOR quebrado": ({**C, "mpor_days": 2.5}, "MPOR"), "MPOR longo demais": ({**C, "mpor_days": 61}, "MPOR"),
    "threshold negativo": ({**C, "threshold_cpty": -1}, "threshold"), "threshold em texto": ({**C, "threshold_cpty": "1000"}, "threshold"), "threshold NaN": ({**C, "threshold_cpty": math.nan}, "threshold"),
    "threshold infinito": ({**C, "threshold_cpty": math.inf}, "threshold"), "threshold que marca quem nao entrega": ({**C, "threshold_cpty": 1e18}, "threshold"), "threshold verdadeiro": ({**C, "threshold_cpty": True}, "threshold"),
    "quem entrega desconhecido": ({**C, "posts": "nobody"}, "CSA"), "quem entrega vazio": ({**C, "posts": None}, "CSA"), "quem entrega em lista": ({**C, "posts": ["client"]}, "CSA"),
    "campo desconhecido": ({**C, "independent_amount": 1}, "CSA"), "reuso em numero": ({**C, "reuse": 1}, "CSA"), "lista": ([], "CSA"), "vazio": ({}, ""), "nulo": (None, "CSA"), "texto": ("client", "CSA")}
wrong = [k for k, (c, part) in bad.items() if not refused(lambda: desk.csa(c), part)]
check(not wrong, f"servidor: {len(bad)} pedidos invalidos recusados, cada um com o motivo" + (f". Passaram: {wrong}" if wrong else ""))
n = len(desk.quotes)
check(all(refused(lambda: ask(c)) for c in (bad["quem entrega desconhecido"][0], bad["MPOR zero"][0])) and len(desk.quotes) == n and not list(desk.dir.glob("Q*")), "servidor: pedido recusado nao deixa cotacao nem pasta")

# ---- a calculadora recusa sozinha o que o servidor nunca deveria mandar
req = tmp / "req.csv"
deals = [trade(), trade(side=-1), trade("ndf_usd", 1, 252), trade("ndf_usd", -1, 252), trade("usd_cdi", 1, 756), trade("call_eq", 1, 252, 2e6), trade("call_eq", -1, 252, 2e6)]
modes = {"none": "none", "both": {"threshold_cpty": 0, "mta_cpty": 0, "mpor_days": 10}, "client": {"posts": "client", "threshold_cpty": 0, "mta_cpty": 0, "mpor_days": 10},
         "own": {"posts": "own", "threshold_own": 0, "mta_cpty": 0, "mpor_days": 10}}
ids = {(k, i): ask(c, d) for i, d in enumerate(deals) for k, c in modes.items()}
R = {k: wait(q) for k, q in ids.items()}
check(all(s["status"] == "pending" for s in R.values()), f"{len(R)} cotacoes calculadas: {len(deals)} operacoes x sem CSA, bilateral e as duas unilaterais")
req.write_text((desk.dir / ids["client", 0] / "request.csv").read_text(encoding="utf-8"), encoding="utf-8")


def cli(csa):
    p = subprocess.run([exe, "--request", str(req), "--day", "3", "--paths", "50", "--new-rating", "A", "--csa", csa, "--out", str(tmp / "o.json")], capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


good = cli("0,1e18,0,0,10,1")
lines = {c: cli(c) for c in ("1e18,1e18,0,0,10,1", "0,0,0,0,10", "0,0,0,0,10,1,1", "-1,0,0,0,10,1", "0,0,0,0,0,1", "nan,0,0,0,10,1", "x,0,0,0,10,1", "client", "")}
check(good[0] == 0 and all(c != 0 for c, _ in lines.values()), f"calculadora: aceita o unilateral e recusa {len(lines)} CSAs invalidos" + ("" if good[0] == 0 else ": " + good[1][-200:]))

# ---- a frase da tela ("reduz um, o outro sobe um pouco") vale para cada operacao
V = {k: s["result"]["incremental"] for k, s in R.items()}
worst = []
for i, d in enumerate(deals):
    a, b, c, o = (V[k, i] for k in modes)
    tol = 1e-6 * max(1, a[0], a[1])
    if not (c[0] <= b[0] + tol <= o[0] + 2 * tol and c[0] <= a[0] + tol and a[0] <= o[0] + tol and o[1] <= b[1] + tol <= c[1] + 2 * tol and o[1] <= a[1] + tol and a[1] <= c[1] + tol):
        worst.append((d["product"], d["side"]))
    if not (abs(b[3] - c[3] - o[3]) < 1e-6 * max(1, abs(c[3]))):
        worst.append((d["product"], d["side"], "colva"))
check(not worst, "em cada operacao: CVA e DVA na ordem esperada, e ColVA bilateral = soma dos dois unilaterais" + (f". Fora: {worst}" if worst else ""))
check(V["none", 5][1] == V["own", 5][1] == 0 and V["own", 5] == V["none", 5] and 0 < V["client", 5][0] < 0.5 * V["none", 5][0] and V["none", 6][0] == 0 and V["client", 6] == V["none", 6] and 0 < V["own", 6][1] < 0.5 * V["none", 6][1],
      "opcao comprada nunca vale contra nos: o CSA em que so nos entregamos nao faz nada; na vendida, o espelho")

# ---- ciclo da cotacao: o CSA acompanha recalculo, aprovacao, vencimento, recotacao e reinicio
OKAY = {"user": "Trader 1", "basis": "mean", "valid_minutes": 15}
for who in ("client", "own"):
    q = ids[who, 0]
    want = desk.csa(modes[who])
    seen = desk.sales_view(q)
    desk.reprice(q, {"user": "Trader 1", "rates_bp": 20})
    t2 = wait(q)
    desk.approve(q, {**OKAY, "version": 2})
    s = desk.sales_view(q)
    real, xq.now = xq.now, lambda: real() + xq.timedelta(minutes=16)
    late = desk.sales_view(q)["status"]
    desk.requote(q, {"user": "Vendas 1"})
    xq.now = real
    t3 = wait(q)
    again = xq.Desk(exe, tmp / "store", 3, 400, None)
    check(seen["csa"] == s["csa"] == want and "fva" not in seen and t2["result"]["csa_terms"] == t3["result"]["csa_terms"] == want and late == "expired" and t3["version"] == 3
          and t2["result"]["incremental"] != R[who, 0]["result"]["incremental"] and t3["result"]["incremental"] == R[who, 0]["result"]["incremental"] and again.state(q) == desk.state(q),
          f"unilateral ({who}): os termos seguem no recalculo, na aprovacao, na recotacao e ao reiniciar; o Sales ve o CSA e nao o FVA")

# ---- banco
db = tmp / "x.db"
with closing(xva_db.connect(db, write=True)) as con:
    xva_db.load_quotes(con, tmp / "store")
    rows = dict(con.execute("SELECT quote, csa FROM quotes"))
check(all((rows[q] if modes[k] == "none" else json.loads(rows[q])) == (modes[k] if modes[k] == "none" else desk.csa(modes[k])) for (k, _), q in ids.items()), "banco: os termos do CSA de cada cotacao, inclusive quem entrega")

# ---- tela
if node:
    (tmp / "p.html").write_text(compose(xq.WEB / "quote_sales.html", {}), encoding="utf-8")
    (tmp / "u.json").write_text(json.dumps(desk.universe), encoding="utf-8")
    p = subprocess.run([node, str(ROOT / "tests/csa_form.js"), str(tmp / "p.html"), str(tmp / "u.json")], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        check(False, "tela: " + p.stderr[-600:])
    else:
        out = json.loads(p.stdout)
        for ok, what in out["checks"]:
            check(ok, what)
        got = {k: wait(desk.submit(b)["id"]) for k, b in out["sent"].items()}
        check(len(got) == 5 and all(s["status"] == "pending" for s in got.values()) and [s["result"].get("csa_terms", {}).get("posts") for s in got.values()] == [None, "both", "both", "client", "own"],
              "da tela ao motor: os cinco pedidos montados na tela sao aceitos e calculados com o CSA escolhido")
else:
    print("[PULADO] testes da tela: Node nao encontrado")
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
