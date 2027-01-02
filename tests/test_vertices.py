"""DV01 por vertice: datas de cada curva, e a conta refeita subindo a taxa cotada e remontando a curva dia a dia.

    py tests/test_vertices.py build/Release/demo_carteiras.exe pasta_temporaria
"""
import datetime as dt
import math
import random
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import vertices  # noqa: E402
import xva_dashboards as xd  # noqa: E402
import xva_db  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


REF = "2026-12-23"
rnd = random.Random(7)
N = 90
fwd = [0.09 + 0.03 * math.sin(j / 9) + 0.004 * rnd.random() for j in range(N)]
W = {f: vertices.weights(REF, k, f, fwd) for k, f in (("curve", "DI"), ("curve", "USD"), ("curve", "DAP"), ("curve", "SOFR"), ("future", "BRENT curva"))}
date = {f: {n: d for n, d, _ in w} for f, w in W.items()}
check([n for n, *_ in W["DI"]] == ["DI1F27", "DI1G27", "DI1H27", "DI1J27", "DI1N27", "DI1V27", "DI1F28", "DI1J28", "DI1N28", "DI1V28", "DI1F29", "DI1F30", "DI1F31", "DI1F32", "DI1F33", "DI1F34"],
      "DI: 3 meses, trimestres ate 2 anos e depois janeiros")
check(date["DI"]["DI1F28"] == "2028-01-03" and date["DI"]["DI1F27"] == "2027-01-04", "DI: primeiro dia util do mes (1/jan e fim de semana nao contam)")
check(list(date["DAP"].items())[:4] == [("mai/27", "2027-05-17"), ("ago/28", "2028-08-15"), ("mai/29", "2029-05-15"), ("ago/30", "2030-08-15")],
      "DAP: 15 de maio nos anos impares e 15 de agosto nos pares, ou o dia util seguinte")
check(list(date["SOFR"]) == ["1m", "3m", "6m", "1a", "2a", "3a", "4a", "5a", "7a"] and date["SOFR"]["1a"] == "2027-12-23", "SOFR e as outras: prazos padrao ate onde a curva vai")


# ---- por fora: le a taxa cotada de cada vertice, sobe uma, remonta a curva por dia util e mede as forwards dos baldes ----
def curve(points, quotes, name):
    """Forward media de cada balde, da curva montada com as taxas cotadas dos vertices (forward constante entre eles)."""
    total = [(0, 0.0)]
    for (days, cal), r in zip(points, quotes):
        t = days / 252
        total.append((days, t * math.log1p(r) if name == "exp252" else math.log1p(r * cal / 360) if name == "lin360" else r * t))
    day, k = [], 0
    for d in range(N * 21):
        while k + 2 < len(total) and d >= total[k + 1][0]:
            k += 1
        (a, x), (b, y) = total[k], total[k + 1]
        day.append((y - x) / (b - a))
    return [12 * sum(day[21 * j:21 * j + 21]) for j in range(N)]


ref = dt.date.fromisoformat(REF)


def gap(kind, factor, quotes, pts, name):
    """Maior diferenca, relativa a maior sensibilidade por vertice."""
    w = vertices.weights(REF, kind, factor, curve(pts, quotes, name))
    sens = {j: [rnd.gauss(0, 100), rnd.gauss(0, 5)] for j in range(N)}  # R$ por +1 bp em cada balde
    got, worst = vertices.ladder(w, sens), [0.0, 0.0]
    for i in range(len(pts)):
        up, dn = ([q + s * (k == i) for k, q in enumerate(quotes)] for s in (1e-6, -1e-6))
        d = [(a - b) / 2e-6 for a, b in zip(curve(pts, up, name), curve(pts, dn, name))]
        for q in (0, 1):
            worst[q] = max(worst[q], abs(sum(d[j] * sens[j][q] for j in range(N)) - got[i][2][q]))
    return max(worst[q] / max(abs(v[q]) for *_, v in got) for q in (0, 1))


# Forward constante: exato. Curva com degraus: o motor so guarda a media do mes, e um degrau no meio do balde muda um pouco
# o desconto ate o vertice, que entra na conversao da taxa. Na taxa continua nao ha conversao, e e exato sempre.
for (kind, factor) in (("curve", "DI"), ("curve", "USD"), ("curve", "DAP"), ("curve", "SOFR"), ("future", "BRENT curva")):
    name = vertices.convention(kind, factor)[1]
    pts = [(vertices.bd(ref, dt.date.fromisoformat(d)), (dt.date.fromisoformat(d) - ref).days) for _, d, _ in W[factor]]
    f = 0.05
    same = [math.expm1(f) if name == "exp252" else math.expm1(f * days / 252) * 360 / cal if name == "lin360" else f for days, cal in pts]
    steps = [0.04 + 0.0004 * i for i in range(len(pts))] if name == "lin360" else [0.08 + 0.02 * rnd.random() for _ in pts]
    a, b = gap(kind, factor, same, pts, name), gap(kind, factor, steps, pts, name)
    check(a < 1e-7 and b < (1e-7 if name == "continuous" else 1e-3), f"{factor}: igual a subir a taxa de cada vertice e remontar a curva ({len(pts)} vertices, dif. relativa {a:.0e}; com degraus {b:.0e})")

flat = vertices.weights(REF, "future", "X curva", fwd)
one = [sum(w[j] for _, _, w in flat) for j in range(N)]
check(max(abs(x - 1) for x in one) < 1e-12, "taxa continua: todos os vertices +1 bp = todas as forwards +1 bp, balde a balde")
early = vertices.ladder(W["DI"], {j: [1.0] for j in range(3)})
check([n for n, *_ in early] == [n for n, *_ in W["DI"]][:len(early)] and len(early) < 7, "risco so no comeco nao aparece nos vertices longos")
try:
    vertices.weights(REF, "curve", "DAP", [0.05] * 2)
    check(False, "curva curta demais recusada")
except ValueError as e:
    check("nenhum vertice" in str(e), "curva curta demais recusada, sem inventar vertice")
m = {("curve", "USD", j): 0.03 for j in range(N)} | {("curve", "SOFR", j): 0.01 for j in range(N)}
check(vertices.store_weights(REF, m)["curve", "SOFR"] == vertices.weights(REF, "curve", "SOFR", [0.04] * N), "SOFR do armazenamento: soma a base ao spread")
m["curve_vol", "SOFR#0", 0] = 0.008
check(vertices.store_weights(REF, m)["curve", "SOFR"] == vertices.weights(REF, "curve", "SOFR", [0.01] * N), "SOFR com vol propria: o armazenamento ja guarda a forward inteira")

# ---- carteira: o que a tela recebe ----
Path(sys.argv[2]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[2]))
subprocess.run([str(Path(sys.argv[1]).resolve()), "--store", str(tmp / "store"), "--days", "2", "--paths", "64"], check=True, stdout=subprocess.DEVNULL)
st = xva_db.Store(tmp / "store")
day, book = st.dates[-1], st.parts[st.dates[-1]][0]
page, raw, market = xd.details(st, day, book), xva_db.load_sens(st, day, book), xva_db.market_levels(st, day)
ok = seen = 0
for s, x in page.items():
    for f in {k[2] for k in raw if k[0] == s and k[1] == "curve"}:
        w = vertices.weights(day, "curve", f, [market["curve", f, j] for j in range(sum(1 for k in market if k[:2] == ("curve", f)))])
        for n, d, p in w:
            want = [sum(p[k[3]] * v[1][q] for k, v in raw.items() if k[:3] == (s, "curve", f)) for q in range(4)]
            have = x["sens"].get(f"vertex|{f}|{d.replace('-', '')}|{n}", [0.0] * 4)
            seen += 1
            ok += all(abs(a - b) <= 1e-5 * abs(a) + 1e-9 for a, b in zip(want, have))
check(seen > 20 and ok == seen, f"carteira: {seen} vertices de {len(page)} netting sets iguais aos das sensibilidades gravadas")
check(all(any(k.startswith("curve|") for k in x["sens"]) for x in page.values()), "carteira: a visao por faixa continua la")
print("TUDO OK" if not failures else f"{failures} FALHAS")
sys.exit(1 if failures else 0)
