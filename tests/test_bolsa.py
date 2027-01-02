"""Exposicao indireta a IBOV e S&P: conta refeita por outro caminho, arquivo de betas, estimador e servidor.

    py tests/test_bolsa.py build/Release/demo_carteiras.exe pasta_temporaria
"""
import contextlib
import csv
import http.client
import io
import json
import random
import subprocess
import sys
import tempfile
import threading
from collections import defaultdict
from datetime import date, timedelta
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import bolsa  # noqa: E402
import xva_dashboards as xd  # noqa: E402
import xva_db  # noqa: E402
import xva_http  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


def close(a, b, tol):
    return abs(a - b) <= tol * max(1.0, abs(a), abs(b))


Path(sys.argv[2]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[2]))
subprocess.run([str(Path(sys.argv[1]).resolve()), "--store", str(tmp / "store"), "--days", "3", "--paths", "64"], check=True, stdout=subprocess.DEVNULL)
with contextlib.redirect_stdout(io.StringIO()):
    xva_db.load(tmp / "store", tmp / "xva.db")
EXAMPLE = ROOT / "data" / "betas_ilustrativo.csv"
betas, st = bolsa.read_betas(EXAMPLE), xva_db.Store(tmp / "store")
last = st.dates[-1]


# ---- a mesma conta, balde a balde, direto dos CSVs --------------------------------------
def rows(table, part):
    with open(tmp / "store" / table / f"date={last}" / f"{part}.csv", encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f))


with open(EXAMPLE, encoding="utf-8", newline="") as f:
    raw = {(r["tipo"], r["fator"]): r for r in csv.DictReader(x for x in f if not x.startswith("#"))}
vol = {(r["factor"], r["bucket"]): float(r["value"]) for r in rows("market", "mercado") if r["kind"] == "curve_vol"}
NAME = {"borrow": "funding", "lend": "funding", "col_rec": "col_spread", "col_post": "col_spread"}
worst, seen, joint, both = 0.0, 0, 0.0, 0.0
for b in st.parts[last]:
    rating, want = {r["netting_set"]: r["rating"] for r in rows("netting_sets", b)}, defaultdict(float)
    for r in rows("sensitivities", b):
        kind = NAME.get(r["kind"], r["kind"])
        key = kind, rating[r["netting_set"]] if kind == "credit" else r["factor"]
        unit = vol[r["factor"], r["bucket"]] * 1e4 / 100 if kind == "curve_vol" else 1.0  # 1% da vol, em bp de vol
        for c in bolsa.BETAS:
            want[r["netting_set"], c] -= float(raw[key][c]) * unit * (float(r["cva"]) - float(r["dva"]) + float(r["fva"]) + float(r["colva"]) + float(r["mva"]))
    page = xd.details(st, last, b, betas=betas)
    for (s, c), x in want.items():
        got = bolsa.total(bolsa.fall(page[s]["idx"]["rows"], betas)[c])
        worst, seen = max(worst, abs(got - x) / max(1.0, abs(x))), seen + 1
check(seen >= 40 and worst < 1e-4, f"{seen} exposicoes iguais as refeitas dos CSVs (maior diferenca relativa {worst:.0e})")

b = st.parts[last][0]
hist = xd.index_history(st, b, betas)
page = xd.details(st, last, b, betas=betas)
check(list(hist) == st.dates and all(close(hist[last][s]["ibov"][i], bolsa.fall(p["idx"]["rows"], betas)["ibov"][i], 1e-4) for s, p in page.items() for i in range(5)), "o historico termina no numero do dia")
toy = {("spot", "X"): dict.fromkeys(bolsa.BETAS, -0.3), ("credit", "BB"): dict.fromkeys(bolsa.BETAS, -6.0), ("curve", "Y"): dict.fromkeys(bolsa.BETAS, -3.0)}
r = bolsa.exposure({"spot|X|0": [8000, 0, 0, 0, 0], "credit|cp|0": [1500, 0, 0, 0, 0], "credit|cp|1": [500, 0, 0, 0, 0], "curve|Y|2": [-1000, 0, 0, 0, 0]}, "BB", toy)["rows"]
check(close(bolsa.fall(r, toy)["ibov"][0], 11400, 1e-12), "exemplo do documento: 12.000 + 2.400 - 3.000 = 11.400")

# ---- o que falta ou esta errado nao vira zero -------------------------------------------
few = {k: v for k, v in betas.items() if k[1] != "USDBRL"}
bad = [p["idx"] for p in xd.details(st, last, b, betas=few).values()]
check(any("spot|USDBRL" in x.get("error", "") for x in bad) and not any("error" in x and "rows" in x for x in bad), "fator sem beta: erro com o nome dele, sem numero")
check("idx" not in next(iter(xd.details(st, last, b).values())), "sem arquivo de betas, a pagina nao recebe nada")
HEAD = ",".join(bolsa.HEAD)
good = "spot,X,1,1,1,1,,,,,,,teste"
for body, part in ((HEAD + "\n" + good + "\n" + good, "repetido"), (HEAD + "\n" + good.replace("1,1,1,1", "1,,1,1"), "linha 2: spx"), (HEAD + "\n" + good.replace("spot", "cambio"), "tipo desconhecido"),
                   (HEAD + "\n" + good.replace("teste", ""), "origem"), (HEAD + "\n" + good.replace("1,1,1,1", "1,nan,1,1"), "spx"), ("a,b\n1,2", "esperava as colunas"), (HEAD, "nenhum beta"), (HEAD + "\nspot,X,1", "3 colunas")):
    (tmp / "b.csv").write_text(body, encoding="utf-8")
    try:
        bolsa.read_betas(tmp / "b.csv")
        msg = ""
    except bolsa.BetaError as e:
        msg = str(e)
    check(part in msg and "b.csv" in msg, f"betas recusados: {part}")

# ---- estimador ----------------------------------------------------------------------------
rng, N = random.Random(7), 1501
TRUE = {"credit|BB": (-5.0, -7.0, 4.0), "spot|USDBRL": (-0.25, -0.2, 0.3), "curve|DI": (-3.0, -1.0, 3.0), "spot_vol|USDBRL": (-0.15, -0.25, 0.2), "curve_vol|DI#0": (-1.0, -0.8, 1.0)}
level = {"ibov": 120000.0, "spx": 5900.0, "credit|BB": 0.05, "spot|USDBRL": 5.5, "curve|DI": 0.5, "spot_vol|USDBRL": 5.0, "curve_vol|DI#0": 0.01}
lines, day = [["data", *level]], date(2021, 1, 4)
for _ in range(N):
    lines.append([day, *(repr(x) for x in level.values())])
    day += timedelta(1)
    z = rng.gauss(0, 1)
    mi, ms = 1.2 * z, 1.0 * (0.55 * z + (1 - 0.55 ** 2) ** 0.5 * rng.gauss(0, 1))
    level["ibov"] *= 1 + mi / 100
    level["spx"] *= 1 + ms / 100
    for k, (i, s, noise) in TRUE.items():
        m = i * mi + s * ms + rng.gauss(0, noise)
        level[k] = level[k] * (1 + m / 100) if k.split("|")[0] in ("spot", "curve_vol") else level[k] + m / (100 if k.startswith("spot_vol") else 1e4)


def run(data, *more):
    with open(tmp / "h.csv", "w", encoding="utf-8", newline="") as f:
        csv.writer(f).writerows(data)
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "estimar_betas.py"), str(tmp / "h.csv"), str(tmp / "est.csv"), *more], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


code, text = run(lines, "--passo", "1", "--zero", "col_spread|collateral")
est = bolsa.read_betas(tmp / "est.csv") if code == 0 else {}
ok = all(abs(est[tuple(k.split("|"))][c] - v) < 5 * n / 1500 ** 0.5 / 0.8 for k, (i, s, n) in TRUE.items() for c, v in (("ibov_junto", i), ("spx_junto", s))) if est else False
check(ok, "o estimador recupera os betas conjuntos com que o historico foi gerado")
check(bool(est) and all(abs(est[tuple(k.split("|"))]["ibov"] - (i + s * 0.55 / 1.2)) < 6 * (n + abs(s)) / 1500 ** 0.5 for k, (i, s, n) in TRUE.items()), "sozinho, o IBOV carrega a parte do S&P que anda com ele")
check(bool(est) and est["credit", "BB"]["observacoes"] == N - 1 and est["col_spread", "collateral"]["origem"] == "zero por decisao", "observacoes contadas, e o zero escolhido fica registrado")
c5, _ = run(lines)
check(c5 == 0 and bolsa.read_betas(tmp / "est.csv")["credit", "BB"]["observacoes"] == 300, "passo 5: 300 variacoes sem sobreposicao")
for data, part in ((lines[:20], "o minimo e 30"), ([*lines[:50], [lines[50][0], "", *lines[50][2:]], *lines[51:200]], "linha 51: ibov"), ([lines[0], *lines[2:100], lines[1]], "fora de ordem"),
                   ([[*r[:2], r[1], *r[3:]] if n else r for n, r in enumerate(lines[:300])], "identicos"), ([["data", "ibov", "spx", "dolar"], *([*r[:3], 1] for r in lines[1:100])], "tipo|fator")):
    code, text = run(data, "--passo", "1")
    check(code != 0 and part in text and "Traceback" not in text, f"historico recusado: {part}")

# ---- servidor --------------------------------------------------------------------------------
servers = [xva_http.serve(0, xd.handler(tmp / "xva.db", p)) for p in (str(EXAMPLE), None, str(tmp / "nao_existe.csv"))]
for s in servers:
    threading.Thread(target=s.serve_forever, daemon=True).start()


def get(s, path):
    c = http.client.HTTPConnection("127.0.0.1", s.server_port, timeout=60)
    c.request("GET", path)
    r = c.getresponse()
    out = r.status, r.read().decode("utf-8")
    c.close()
    return out


status, text = get(servers[0], f"/api/bolsa?book={b}&last=2")
check(status == 200 and json.loads(text) == {d: hist[d] for d in st.dates[-2:]}, "servidor: o historico das ultimas datas, igual ao da pasta")
check([get(servers[0], p)[0] for p in ("/api/bolsa?book=nada", f"/api/bolsa?book={b}&last=x")] == [404, 400] and get(servers[1], f"/api/bolsa?book={b}")[0] == 400, "servidor: carteira inexistente, last invalido e sem betas sao recusados")
pages = [get(s, "/carteira.html") for s in servers]
check(all(p[0] == 200 for p in pages) and '"betas":null' in pages[1][1].replace(" ", "") and "nao_existe.csv" in pages[2][1], "sem betas ou com arquivo errado, a carteira abre assim mesmo e a aba diz o motivo")
for s in servers:
    s.shutdown()
    s.server_close()
print(f"\n{failures} FALHA(S)" if failures else "\nTUDO OK")
sys.exit(failures != 0)
