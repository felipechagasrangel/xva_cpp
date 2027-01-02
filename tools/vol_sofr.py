"""Da a SOFR uma vol propria num arquivo de mercado, medida em curvas diarias.

    py tools/vol_sofr.py MERCADO.txt PASTA_DIARIA SAIDA.txt

PASTA_DIARIA: um CSV por dia util (curva,dias_corridos,dias_uteis,valor), como o de mercado_b3.py --vertices.

  1. SOFR: PCA das variacoes diarias da forward, por trecho entre os TENORS. Os FACTORS maiores viram os fatores dela.
  2. Correlacao: regressao de cada fator da SOFR nos fatores que o arquivo ja tem, medidos nos mesmos dias. A regressao
     guarda as correlacoes do arquivo entre os outros fatores, e a matriz continua positiva definida.
  3. SAIDA = o mercado de entrada com `curve SOFR`, `vol SOFR`, `projection SOFR USD` e a correlacao aumentada.

Curvas, spots e as vols e correlacoes dos outros fatores nao mudam. A vol e historica, e nao a dos caps de SOFR.
"""
import argparse
import csv
import datetime as dt
import math
from pathlib import Path

import mercado_b3 as b3

TENORS = (.25, .5, 1, 2, 3, 5, 7, 10)
FACTORS = 3
MARKET = {"DI": (.25, .5, 1, 2, 3, 5, 10), "DAP": (3, 5, 10), "USD": (.25, .5, 1, 2, 3, 5)}  # trechos em que se medem os outros
MIN_DAYS = 60
MAX_GAP = 7  # dias corridos entre dois arquivos: mais que isso e buraco, e nao feriado
dot = lambda a, b: sum(x * y for x, y in zip(a, b))


def table(path):
    out = {}
    with open(path, encoding="utf-8") as f:
        for r in csv.DictReader(f):
            out.setdefault(r["curva"], []).append((int(r["dias_corridos"]), int(r["dias_uteis"]), float(r["valor"])))
    return out


def forwards(curve, tenors, year):
    y = [0.0] + [-curve.ln(t * year) for t in tenors]
    return [(b - a) / (v - u) for a, b, u, v in zip(y, y[1:], (0.0, *tenors), tenors)]


def solve(a, b):
    """Gauss com pivo; b e uma lista de colunas."""
    n = len(a)
    m = [r[:] + [c[i] for c in b] for i, r in enumerate(a)]
    for i in range(n):
        p = max(range(i, n), key=lambda k: abs(m[k][i]))
        if abs(m[p][i]) < 1e-12 * max(abs(a[k][k]) for k in range(n)):
            raise ValueError("dois fatores do arquivo de mercado andam iguais nestes dias: a regressao nao tem solucao")
        m[i], m[p] = m[p], m[i]
        for k in range(n):
            if k != i:
                w = m[k][i] / m[i][i]
                m[k] = [x - w * y for x, y in zip(m[k], m[i])]
    return [[m[i][n + j] / m[i][i] for i in range(n)] for j in range(len(b))]


def center(x):
    m = sum(x) / len(x)
    return [v - m for v in x]


def read(path):
    """Linhas do arquivo de mercado, vols por curva, nomes e correlacao."""
    lines = Path(path).read_text(encoding="utf-8").splitlines()
    vol, names, corr, curve, spread = {}, [], [], {}, None
    for l in lines:
        k, *v = l.split() or [""]
        if k == "vol":
            vol.setdefault(v[0], []).append([float(x) for x in v[1:]])
        elif k == "curve":
            curve[v[0]] = [float(x) for x in v[1:]]
        elif k == "spread" and v[:2] == ["SOFR", "USD"]:
            spread = [float(x) for x in v[2:]]
        elif k == "names":
            names = v
        elif k == "corr":
            corr.append([float(x) for x in v])
    if spread is None:
        raise ValueError(f"{path}: sem a linha 'spread SOFR USD' (a SOFR ja tem vol propria?)")
    return lines, vol, names, corr, [a + b for a, b in zip(curve["USD"], spread)]


def on_buckets(load, n):
    """Do meio de cada trecho para os baldes mensais: reta no meio, constante fora."""
    mid = [(a + b) / 2 for a, b in zip((0.0, *TENORS), TENORS)]
    out = []
    for b in range(n):
        t = (b + .5) / 12
        i = next((i for i in range(1, len(mid)) if t <= mid[i]), len(mid) - 1)
        w = min(max((t - mid[i - 1]) / (mid[i] - mid[i - 1]), 0.0), 1.0)
        out.append(load[i - 1] + w * (load[i] - load[i - 1]))
    return out


def fit(tables, vol, names, corr, buckets):
    """(vol da SOFR por fator e balde, linhas novas da correlacao, resumo). `tables`: uma por dia, em ordem."""
    if len(tables) < MIN_DAYS + 1:
        raise ValueError(f"{len(tables)} dias: pouco para medir uma vol (minimo {MIN_DAYS + 1})")
    level, fx = {n: [] for n in (*MARKET, "SOFR")}, []
    for t in tables:
        c = b3.curves(t)
        for n, ts in (*MARKET.items(), ("SOFR", TENORS)):
            level[n].append(forwards(c[n], ts, 252 if n in ("DI", "DAP") else 365))
        fx.append(math.log(b3.spot(t, c)[0]))
    # por trecho, a serie de variacoes diarias
    move = {n: [center([b[j] - a[j] for a, b in zip(v, v[1:])]) for j in range(len(v[0]))] for n, v in level.items()}
    days, per_year = len(fx) - 1, 252 / (len(fx) - 2)

    s = move["SOFR"]
    cov = [[per_year * dot(a, b) for b in s] for a in s]
    lam, vec = b3.eigen(cov)
    out, y = [], []
    for k in range(FACTORS):
        sign = 1 if sum(r[k] for r in vec) >= 0 else -1
        w = [sign * r[k] for r in vec]
        out.append(on_buckets([x * math.sqrt(lam[k]) for x in w], buckets))
        z = [dot(w, d) for d in zip(*s)]
        size = math.sqrt(dot(z, z))
        y.append([v / size for v in z])

    # quanto cada fator do arquivo andou em cada dia: minimos quadrados nas cargas dele. IPCA nao tem dado diario
    x = {"USDBRL": center([b - a for a, b in zip(fx, fx[1:])])}
    for n, ts in MARKET.items():
        L = [[sum(v[round(12 * a):round(12 * b)]) / (round(12 * b) - round(12 * a)) for a, b in zip((0, *ts), ts)] for v in vol[n]]
        A = [[dot(a, b) for b in L] for a in L]
        scores = [solve(A, [[dot(l, d) for l in L]])[0] for d in zip(*move[n])]
        for k in range(len(L)):
            x[f"{n}#{k}"] = [r[k] for r in scores]
    used = [n for n in names if n in x]
    if missing := set(x) - set(used):
        raise ValueError(f"fatores sem correlacao no arquivo: {sorted(missing)}")
    X = [[v / math.sqrt(dot(x[n], x[n])) for v in x[n]] for n in used]
    beta = solve([[dot(a, b) for b in X] for a in X], [[dot(a, v) for a in X] for v in y])
    rest = [[v - sum(b * a[i] for b, a in zip(bs, X)) for i, v in enumerate(ys)] for bs, ys in zip(beta, y)]

    at = [names.index(n) for n in used]
    cross = [[sum(b * corr[i][j] for b, i in zip(bs, at)) for j in range(len(names))] for bs in beta]  # com cada fator do arquivo
    own = [[sum(b * cross[k][i] for b, i in zip(beta[l], at)) + dot(rest[k], rest[l]) for l in range(FACTORS)] for k in range(FACTORS)]
    size = [math.sqrt(own[k][k]) for k in range(FACTORS)]
    inner = lambda k, l: 1.0 if k == l else own[min(k, l)][max(k, l)] / (size[k] * size[l])  # simetrica ate o ultimo digito
    rows = [[v / size[k] for v in cross[k]] + [inner(k, l) for l in range(FACTORS)] for k in range(FACTORS)]
    return out, rows, {"days": days, "explained": sum(lam[:FACTORS]) / sum(lam), "r2": [1 - dot(r, r) for r in rest]}


def zero_vol(vol, corr, at, T):
    """Vol da taxa zero de T anos, dadas as linhas de vol e a posicao delas na correlacao."""
    load = [sum(v[:12 * T]) / (12 * T) for v in vol]
    return math.sqrt(sum(a * b * corr[i][j] for a, i in zip(load, at) for b, j in zip(load, at)))


def write(out, lines, forward, vol, rows, names, corr, note):
    num = lambda v: " ".join(f"{x + 0.0:.10g}" for x in v)
    new = [f"SOFR#{k}" for k in range(len(vol))]
    full = [r + [q[i] for q in rows] for i, r in enumerate(corr)] + rows
    keep = [l for l in lines if not l.startswith(("spread SOFR ", "names ", "corr "))]
    keep = [l + " SOFR" if l.startswith("vols implicita") else l for l in keep]  # a lista dos que ficaram com a historica
    head = next(i for i, l in enumerate(keep) if not l.startswith("#"))
    keep[head:head] = note
    keep += [f"curve SOFR {num(forward)}", *(f"vol SOFR {num(v)}" for v in vol), "projection SOFR USD", "names " + " ".join(names + new), *(f"corr {num(r)}" for r in full)]
    Path(out).write_text("\n".join(keep) + "\n", encoding="utf-8", newline="\n")
    return full


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("market"), p.add_argument("folder"), p.add_argument("out")
    a = p.parse_args()
    if Path(a.out).resolve() == Path(a.market).resolve():
        raise SystemExit("a saida nao pode ser o proprio arquivo de entrada")
    files = sorted(Path(a.folder).glob("*.csv"))
    dates = [dt.date.fromisoformat(f.stem[-10:]) for f in files]
    for u, v in zip(dates, dates[1:]):
        if (v - u).days > MAX_GAP:
            raise SystemExit(f"buraco na historia: nada entre {u} e {v}. Uma variacao de varios dias entraria como se fosse de um")
    try:
        lines, vol, names, corr, forward = read(a.market)
        v, rows, info = fit([table(f) for f in files], vol, names, corr, len(forward))
    except ValueError as e:
        raise SystemExit(str(e))
    full = write(a.out, lines, forward, v, rows, names, corr,
                 [f"# SOFR com vol propria, historica: {info['days']} variacoes diarias, de {dates[0]} a {dates[-1]} (tools/vol_sofr.py)."])
    n = len(names)
    at, usd = list(range(n, n + len(v))), [names.index(f"USD#{k}") for k in range(len(vol["USD"]))]
    print(f"{info['days']} variacoes diarias; {len(v)} fatores explicam {100 * info['explained']:.1f}% da SOFR")
    print("taxa zero    vol SOFR   vol USD   correlacao SOFR x USD")
    for T in (1, 2, 5, 10):
        s, u = zero_vol(v, full, at, T), zero_vol(vol["USD"], full, usd, T)
        both = zero_vol(v + vol["USD"], full, at + usd, T)  # vol da soma
        print(f"{T:4} anos  {1e4 * s:6.0f} bp {1e4 * u:6.0f} bp   {(both * both - s * s - u * u) / (2 * s * u):.2f}")


if __name__ == "__main__":
    main()
