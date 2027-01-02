"""tools/vol_sofr.py: mede uma vol e uma correlacao que nos mesmos sorteamos. Numeros inventados.
Uso: py tests/test_vol_sofr.py PASTA_TEMPORARIA"""
import csv
import datetime as dt
import math
import random
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import vol_sofr as v  # noqa: E402

fails = 0


def check(ok, what):
    global fails
    fails += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


Path(sys.argv[1]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[1]))

# mercado: um fator paralelo e um curto por curva, independentes entre si, menos o DI com o dolar
N = 144
NAMES = ["DI#0", "DI#1", "DAP#0", "DAP#1", "USD#0", "USD#1", "USDBRL", "IPCA"]
num = lambda x: " ".join(f"{a:.10g}" for a in x)
rows = ["# INVENTADO", "date 2023-01-02", "vols historica", "scalar USDBRL 5 0.12 USD", "scalar IPCA 1 0.012 DAP"]
for name, level, sd in (("DI", .12, .015), ("USD", .05, .010), ("DAP", .06, .009)):
    rows += [f"curve {name} {num([level] * N)}", f"vol {name} {num([sd] * N)}", f"vol {name} {num([.004 * math.exp(-(b + .5) / 12) for b in range(N)])}"]
rows += [f"spread SOFR USD {num([-.01] * N)}", "names " + " ".join(NAMES)]
rows += ["corr " + num([1.0 if a == b else .4 if {a, b} == {"DI#0", "USDBRL"} else 0.0 for b in NAMES]) for a in NAMES]
market = tmp / "mercado.txt"
market.write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")

# 700 dias: a SOFR anda 80 bp ao ano em paralelo, com correlacao 0,6 com a USD (100 bp) e -0,3 com o dolar (12%)
rng = random.Random(5)
DAYS, day = 700, dt.date(2020, 1, 2)
rate, fx = {"DI": .12, "DAP": .06, "USD": .05, "SOFR": .04}, 5.0
step = 1 / math.sqrt(252)
grid = [(d, round(d * 252 / 365)) for d in (30, 91, 182, 365, 730, 1095, 1460, 1825, 2555, 3650, 5475)]
twist = {n: 0.0 for n in rate}
hist = tmp / "historico"
hist.mkdir()
for _ in range(DAYS + 1):
    with open(hist / f"b3_vertices_{day}.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(("curva", "dias_corridos", "dias_uteis", "valor"))
        P = {}
        for n, key in (("DI", "PRE"), ("DAP", "DPL"), ("USD", "DOC"), ("SOFR", "ZUS")):
            for dc, du in grid:
                t = du / 252 if n in ("DI", "DAP") else dc / 365
                y = rate[n] * t + twist[n] * (1 - math.exp(-t)) + 1e-9 * t * dc
                P[n, dc] = math.exp(-y)
                w.writerow((key, dc, du, 100 * math.expm1(y * 252 / du) if n in ("DI", "DAP") else 100 * math.expm1(y) * 360 / dc))
        for dc, du in grid:
            w.writerow(("PTX", dc, du, fx * P["USD", dc] / P["DI", dc]))
    a, b, c, d, e = (rng.gauss(0, 1) for _ in range(5))
    s = .6 * a - .3 * b + math.sqrt(1 - .36 - .09) * c
    rate["USD"] += .0100 * step * a
    rate["SOFR"] += .0080 * step * s
    rate["DI"] += .0150 * step * d
    rate["DAP"] += .0090 * step * e
    for n in twist:
        twist[n] += .0040 * step * rng.gauss(0, 1)
    fx *= math.exp(.12 * step * b)
    day += dt.timedelta(1)

out = tmp / "saida.txt"
r = subprocess.run([sys.executable, str(ROOT / "tools" / "vol_sofr.py"), str(market), str(hist), str(out)], capture_output=True, text=True)
check(r.returncode == 0 and "700 variacoes" in r.stdout, f"mede 700 dias {r.stderr.strip()}")

tables = [v.table(f) for f in sorted(hist.glob("*.csv"))]
lines, vol, names, corr, forward = v.read(market)
own, rows, info = v.fit(tables, vol, names, corr, len(forward))
n = len(names)
R = [q + [x[i] for x in rows] for i, q in enumerate(corr)] + rows
at = list(range(n, n + v.FACTORS))
got = 1e4 * v.zero_vol(own, R, at, 5)
check(abs(got - 80) < 6, f"vol da taxa de 5 anos: 80 bp sorteados, {got:.1f} medidos")

low = min(v.b3.eigen(R)[0])
check(low > 1e-6 and all(R[i][j] == R[j][i] for i in range(len(R)) for j in range(len(R))), f"correlacao aumentada: simetrica e positiva definida (menor autovalor {low:.4f})")
check([q[:n] for q in R[:n]] == corr, "as correlacoes que ja existiam nao mudam")
usd = [names.index(f"USD#{k}") for k in range(len(vol["USD"]))]
su, uu, bo = v.zero_vol(own, R, at, 5), v.zero_vol(vol["USD"], R, usd, 5), v.zero_vol(own + vol["USD"], R, at + usd, 5)
rho = (bo * bo - su * su - uu * uu) / (2 * su * uu)
check(abs(rho - .6) < .06, f"correlacao SOFR x USD de 5 anos: 0,60 sorteada, {rho:.2f} medida")
fxr = v.dot([sum(q[:60]) / 60 for q in own], [R[i][names.index("USDBRL")] for i in at]) / su
check(abs(fxr + .3) < .08, f"correlacao da SOFR com o dolar: -0,30 sorteada, {fxr:.2f} medida")
di = R[at[0]][names.index("DI#0")]
check(-.25 < di < 0, f"SOFR x DI: so a que vem da correlacao do DI com o dolar no arquivo (perto de -0,12: {di:.2f})")

old, new = market.read_text(encoding="utf-8").splitlines(), out.read_text(encoding="utf-8").splitlines()
same = lambda k: [l for l in old if l.startswith(k)] == [l for l in new if l.startswith(k)]
check(all(same(k) for k in ("curve DI", "curve USD", "curve DAP", "vol DI", "vol USD", "vol DAP", "scalar", "date")), "curvas, spots e vols dos outros fatores nao mudam")
base, spread = ([float(x) for x in next(l for l in old if l.startswith(k)).split()[len(k.split()):]] for k in ("curve USD", "spread SOFR USD"))
now = [float(x) for x in next(l for l in new if l.startswith("curve SOFR")).split()[2:]]
check(max(abs(a + b - c) for a, b, c in zip(base, spread, now)) < 1e-9 and "projection SOFR USD" in new, "a forward da SOFR de hoje e a mesma")


def refused(args, part):
    q = subprocess.run([sys.executable, str(ROOT / "tools" / "vol_sofr.py"), *map(str, args)], capture_output=True, text=True)
    return q.returncode != 0 and part in q.stderr


few, hole = tmp / "poucos", tmp / "buraco"
few.mkdir(), hole.mkdir()
files = sorted(hist.glob("*.csv"))
for f in files[:20]:
    (few / f.name).write_bytes(f.read_bytes())
for f in files[:5] + files[40:45]:
    (hole / f.name).write_bytes(f.read_bytes())
implied = tmp / "implicito.txt"
implied.write_text(market.read_text(encoding="utf-8").replace("vols historica", "vols implicita IPCA"), encoding="utf-8", newline="\n")
l, a, b, c, f = v.read(implied)
v.write(tmp / "implicito_sofr.txt", l, f, own, rows, b, c, [])
check("vols implicita IPCA SOFR" in (tmp / "implicito_sofr.txt").read_text(encoding="utf-8").splitlines(), "mercado implicito: o arquivo diz que a vol da SOFR ficou historica")
check(refused((out, hist, tmp / "x.txt"), "spread SOFR USD") and refused((market, few, tmp / "x.txt"), "pouco") and refused((market, hole, tmp / "x.txt"), "buraco") and refused((market, hist, market), "proprio"),
      "recusa SOFR que ja tem vol, poucos dias, buraco na historia e gravar por cima da entrada")
print("\nTUDO OK (0 falhas)" if not fails else f"\n{fails} FALHA(S)")
sys.exit(fails != 0)
