"""CDS na cotacao: tela, servidor, motor e banco.

    py tests/test_cds.py build/Release/demo_quote.exe pasta_temporaria [node.exe]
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
CSV = ROOT / "data" / "cds_ilustrativo.csv"
desk = xq.Desk(exe, tmp / "store", 3, 1000, None, cds=CSV)
plain = xq.Desk(exe, tmp / "plain", 3, 1000, None)


def wait(d, q):
    for _ in range(1200):
        s = d.trader_view(q)
        if s["status"] != "pricing" and s.get("stress", {}).get("state") != "waiting":  # os cenarios chegam depois
            return s
        time.sleep(0.05)
    raise SystemExit("o calculo nao terminou")


def cds(ref="EMISSOR_A", side=1, days=1260, level=None, joint=0.1, **k):
    return {"product": "cds", "side": side, "notional": 5e7, "maturity_days": days, "level": level, "pair": ref, "joint": joint, **k}


FX = {"product": "ndf_usd", "side": 1, "notional": 2e7, "maturity_days": 252, "level": None}


def ask(*trades, d=desk, **k):
    return d.submit({"user": "Vendas 1", "set": None, "rating": "A", "csa": "none", "trades": list(trades), **k})["id"]


def refused(f, part):
    try:
        f()
    except xq.Refused as e:
        return e.status == 400 and part in str(e)
    return False


check(sorted(desk.credits) == ["EMISSOR_A", "EMISSOR_B"] and desk.credits["EMISSOR_B"]["currency"] == "R$" and plain.credits == {}, "servidor: lista as referencias do arquivo")
first = desk.universe["sets"][0]["id"]
ids = {"buy": ask(cds()), "alone": ask(cds(joint=0)), "sell": ask(cds(side=-1)), "brl": ask(cds("EMISSOR_B")), "csa": ask(cds(), csa="mta"), "usd": ask(FX), "far": ask(cds(days=1500)), "rich": ask(cds(level=0.03)),
       "old": ask(cds(), FX, set=first), "jump": ask(cds(), client_fx_jump=30)}
R = {k: wait(desk, q) for k, q in ids.items()}
check(all(s["status"] == "pending" for s in R.values()), "todos os pedidos sao calculados" + "".join(f"; {k}: {s['error']}" for k, s in R.items() if s["error"]))
r = R["buy"]["result"]
c, t = r["credits"][0], r["trades"][0]
check(abs(c["par"] - 0.022) < 1e-9 and abs(t["level"] - 0.022) < 1e-9 and abs(r["mtm_new"]) < 1 and t["product"] == "CDS de EMISSOR_A, em USD", f"a mercado: spread de 5 anos do arquivo, MtM zero (R$ {r['mtm_new']:.2f})")
check(abs(c["payoff"] / 3e7 - 1) < 1e-9 and R["sell"]["result"]["credits"][0]["payoff"] == -c["payoff"] and abs(R["brl"]["result"]["credits"][0]["payoff"] / 3.5e7 - 1) < 1e-9, "se a referencia quebrar hoje: (1 - recuperacao) x notional, com sinal")
sc = {x["name"]: x["value"] for x in r["scenarios"]}
none, more, wide = sc["Referência nunca quebra junto com o cliente"], sc["Quebra conjunta +10 pontos"], sc["Spread das referências +50%"]
check(none == R["alone"]["result"]["incremental"] or max(abs(a - b) for a, b in zip(none, R["alone"]["result"]["incremental"])) < 1e-6 * abs(none[0]), "cenario sem quebra conjunta = cotacao com 0%")
check(more[0] > r["incremental"][0] > 2 * none[0] > 0 and wide[0] > r["incremental"][0], f"wrong-way risk: CVA de R$ {none[0] / 1e3:.0f} mil sem quebra conjunta, {r['incremental'][0] / 1e3:.0f} mil com 10%, {more[0] / 1e3:.0f} mil com 20%")
check(abs((more[0] - r["incremental"][0]) / (r["incremental"][0] - none[0]) - 1) < 0.02, "o CVA e quase linear na chance de quebrar junto")
check(R["csa"]["result"]["incremental"][0] > 0.8 * (r["incremental"][0] - none[0]), "o CSA quase nao segura a quebra conjunta: o salto vem depois da ultima chamada")
check(R["sell"]["result"]["incremental"][0] < none[0] and R["far"]["result"]["credits"][0]["maturity"] > R["far"]["result"]["credits"][0]["last_quote"] and R["rich"]["result"]["mtm_new"] < -1e5, "venda de protecao e direcao certa; prazo alem da cotacao avisado; comprar caro custa")
check({"hazard|EMISSOR_A", "spot|USDBRL"} <= {f"{x['kind']}|{x['factor']}" for x in r["sensitivities"]}, "risco: hazard da referencia e dolar")
check(R["usd"]["result"]["incremental"] == wait(plain, ask(FX, d=plain))["result"]["incremental"] and R["usd"]["result"]["credits"] == [], "ter CDS no mercado nao muda a cotacao de um NDF")
check(R["jump"]["result"]["incremental"][0] > r["incremental"][0], "dolar que sobe no default do cliente encarece a protecao em dolar")
q = ids["buy"]
v = desk.trader_view(q)["version"]
desk.reprice(q, {"user": "Trader 1", "rates_vol": "hw2"})
hw = wait(desk, q)
check(hw["status"] == "pending" and hw["version"] == v + 1 and abs(hw["result"]["incremental"][0] / r["incremental"][0] - 1) < 0.05, "Hull-White: refaz os juros e deixa a hazard como esta")
bad = [(cds("OUTRO"), "escolha a referencia"), (cds(joint=1.5), "quebrar junto"), (cds(level=0), "spread"), (cds(level=2), "spread"), (cds(extinguisher={"reference": "client"}), "extinguisher"), ({**FX, "joint": 0.1}, "quebrar junto"), ({**FX, "pair": "EMISSOR_A"}, "nao esta no mercado")]
wrong = [p for b, p in bad if not refused(lambda: ask(b), p)]
check(not wrong and refused(lambda: ask(cds(), d=plain), "--cds"), f"{len(bad) + 1} pedidos invalidos recusados com o motivo" + (f". Passaram: {wrong}" if wrong else ""))
s = wait(desk, ask(cds(joint=0.1), cds(side=-1, joint=0.2)))
check(s["status"] == "error" and "joint" in s["error"], "a mesma referencia com duas chances de quebrar junto: recusado com o motivo")
s = desk.sales_view(ids["buy"])
check("credits" not in s and "sensitivities" not in s and s["trades"][0]["joint"] == 0.1, "o Sales ve o que pediu, e nao o risco")
with closing(xva_db.connect(tmp / "x.db", write=True)) as con:
    xva_db.load_quotes(con, tmp / "store")
    row = tuple(con.execute("SELECT product, pair, level, joint, reference FROM quote_trades WHERE quote=?", (ids["brl"],)).fetchone())
check(row == ("cds", "EMISSOR_B", None, 0.1, None), "banco: referencia e quebra conjunta gravadas")

if node:
    (tmp / "p.html").write_text(compose(xq.WEB / "quote_sales.html", {}), encoding="utf-8")
    (tmp / "u.json").write_text(json.dumps(desk.universe), encoding="utf-8")
    p = subprocess.run([node, str(ROOT / "tests/cds_form.js"), str(tmp / "p.html"), str(tmp / "u.json")], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        check(False, "tela: " + p.stderr[-600:])
    else:
        out = json.loads(p.stdout)
        for ok, what in out["checks"]:
            check(ok, what)
        got = [wait(desk, desk.submit(b)["id"]) for b in out["sent"].values() if b]
        check(len(got) == 3 and all(s["status"] == "pending" for s in got) and got[1]["result"]["trades"][0]["level"] == 0.02305, "da tela ao motor: os pedidos montados na tela sao calculados")
else:
    print("[PULADO] testes da tela: Node nao encontrado")
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
