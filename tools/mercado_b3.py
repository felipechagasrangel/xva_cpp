"""Curvas publicas do dia num arquivo so, para o motor: DI, DAP, cupom cambial, SOFR e dolar.

    py tools/mercado_b3.py 2026-12-23                    baixa da B3 e grava data/mercado_2026-12-23.txt
    py tools/mercado_b3.py 2026-12-23 --file TS261223.ex_   usa um arquivo ja baixado

Fonte: "Mercado de Derivativos - Taxas de Mercado para Swaps" (TaxaSwap.txt), na Pesquisa por Pregao da B3. O arquivo
vem dentro de um autoextraivel, que este script NAO executa: so le o conteudo como zip.

  curva   codigo B3   fator de desconto (manual de curvas da B3)
  DI      PRE         (1 + r)^(-du/252)
  DAP     DPL         (1 + r)^(-du/252)     cupom limpo de IPCA: indice de hoje = 1. (A DIC, "cupom suja", tem outra base)
  USD     DOC         1 / (1 + r dc/360)    cupom cambial limpo
  SOFR    ZUS         1 / (1 + r dc/360)    zero dos swaps de SOFR; depois do ultimo vertice, forward constante
  USDBRL  PTX         o spot que, com DI e DOC, devolve a curva de PTAX futura da B3

Vols e correlacoes NAO sao de mercado: sao historicas, de data/market_history.csv (variacoes mensais, PCA).
"""
import argparse
import csv
import datetime as dt
import io
import math
import sys
import urllib.request
import zipfile
from pathlib import Path

from calendario import add_bd, bd, is_bd

ROOT = Path(__file__).resolve().parent.parent
URL = "https://www.b3.com.br/pesquisapregao/download?filelist=TS{:%y%m%d}.ex_"
BUCKETS = 400  # 21 dias uteis cada: 33 anos


def read(raw):
    """{codigo: [(dias corridos, dias uteis, valor)]}"""
    outer = zipfile.ZipFile(io.BytesIO(raw))
    if not outer.namelist():
        raise SystemExit("mercado_b3: a B3 nao tem arquivo para essa data (fim de semana, feriado ou ainda nao publicado)")
    inner = zipfile.ZipFile(io.BytesIO(outer.read(outer.namelist()[0])))
    out = {}
    for l in inner.read("TaxaSwap.txt").decode("latin1").splitlines():
        value = int(l[52:66]) / 1e7 * (-1 if l[51] == "-" else 1)
        out.setdefault(l[21:26].strip(), []).append((int(l[41:46]), int(l[46:51]), value))
    return out


class Curve:
    """ln P linear entre vertices (forward constante), no eixo da propria curva."""

    def __init__(self, points):
        self.p = [(0, 0.0)] + sorted(points)

    def ln(self, x):
        p = self.p
        for (a, u), (b, v) in zip(p, p[1:]):
            if x <= b:
                return u + (v - u) * (x - a) / (b - a)
        (a, u), (b, v) = p[-2:]
        return v + (v - u) * (x - b) / (b - a)


def curves(tab):
    exp252 = lambda k: Curve((du, -du / 252 * math.log1p(r / 100)) for _, du, r in tab[k])
    lin360 = lambda rows: Curve((dc, -math.log1p(r / 100 * dc / 360)) for dc, _, r in rows)
    z = tab["ZUS"]
    last = next(i for i, v in enumerate(z) if all(w[2] == v[2] for w in z[i:]))  # depois daqui a B3 repete a taxa
    sofr = lin360(z[:last + 1])
    far = sofr.p[-1]
    ref = next(v for v in reversed(sofr.p) if far[0] - v[0] >= 3 * 365)  # forward media dos 3 ultimos anos
    sofr.p.append((40 * 365, far[1] + (far[1] - ref[1]) / (far[0] - ref[0]) * (40 * 365 - far[0])))
    return {"DI": exp252("PRE"), "DAP": exp252("DPL"), "USD": lin360(tab["DOC"]), "SOFR": sofr}


def spot(tab, c):
    """O spot que casa cada vertice; devolve a mediana e o maior desvio relativo."""
    s = sorted(v * math.exp(c["DI"].ln(du) - c["USD"].ln(dc)) for dc, du, v in tab["PTX"] if 21 <= du <= 7 * 252)
    m = s[len(s) // 2]
    return m, max(abs(x / m - 1) for x in s)


# ---- vols e correlacoes historicas ------------------------------------------------------
def eigen(a):
    """Jacobi: autovalores e autovetores (colunas) de uma matriz simetrica, em ordem decrescente."""
    n, a, v = len(a), [r[:] for r in a], [[float(i == j) for j in range(len(a))] for i in range(len(a))]
    for _ in range(100):
        if sum(a[i][j] ** 2 for i in range(n) for j in range(i)) < 1e-30 * sum(a[i][i] ** 2 for i in range(n)):
            break
        for p in range(n):
            for q in range(p + 1, n):
                if a[p][q] == 0.0:
                    continue
                t = 0.5 * math.atan2(2 * a[p][q], a[p][p] - a[q][q])
                c, s = math.cos(t), math.sin(t)
                for k in range(n):
                    a[k][p], a[k][q] = c * a[k][p] + s * a[k][q], c * a[k][q] - s * a[k][p]
                for k in range(n):
                    a[p][k], a[q][k] = c * a[p][k] + s * a[q][k], c * a[q][k] - s * a[p][k]
                for k in range(n):
                    v[k][p], v[k][q] = c * v[k][p] + s * v[k][q], c * v[k][q] - s * v[k][p]
    order = sorted(range(n), key=lambda i: -a[i][i])
    return [a[i][i] for i in order], [[v[k][i] for i in order] for k in range(n)]


def history(path):
    """({curva: vol[fator][balde]}, {escalar: vol}, nomes, correlacao)"""
    rows = list(csv.DictReader(l for l in open(path, encoding="utf-8") if not l.startswith("#")))
    vol, series = {}, {}
    for name, prefix, factors in (("DI", "PRE_", 3), ("DAP", "REAL_", 2), ("USD", "USD_", 2)):
        tenors = sorted(float(k[len(prefix):]) for k in rows[0] if k.startswith(prefix))
        if name == "DAP":  # 1 e 2 anos: poucos titulos (em 11 de 61 meses um repete o outro), e a forward amplifica o ruido
            tenors = [t for t in tenors if t >= 3]
        ln = (lambda r, t: math.log1p(r * t * 365 / 360)) if name == "USD" else (lambda r, t: t * math.log1p(r))
        fwd = []
        for r in rows:
            y = [0.0] + [ln(float(r[f"{prefix}{t:g}"]), t) for t in tenors]
            fwd.append([(b - a) / (v - u) for a, b, u, v in zip(y, y[1:], [0.0] + tenors, tenors)])
        d = [[b - a for a, b in zip(x, y)] for x, y in zip(fwd, fwd[1:])]
        n, m = len(d), len(tenors)
        mean = [sum(x[j] for x in d) / n for j in range(m)]
        cov = [[12 * sum((x[i] - mean[i]) * (x[j] - mean[j]) for x in d) / (n - 1) for j in range(m)] for i in range(m)]
        lam, vec = eigen(cov)
        mid = [(a + b) / 2 for a, b in zip([0.0] + tenors, tenors)]
        vol[name] = []
        for k in range(factors):
            sign = 1 if sum(vec[j][k] for j in range(m)) >= 0 else -1
            load = [sign * vec[j][k] * math.sqrt(lam[k]) for j in range(m)]
            line = []
            for b in range(BUCKETS):
                t = (b + 0.5) / 12
                i = next((i for i in range(1, m) if t <= mid[i]), m - 1)
                w = min(max((t - mid[i - 1]) / (mid[i] - mid[i - 1]), 0.0), 1.0)
                line.append(load[i - 1] + w * (load[i] - load[i - 1]))
            vol[name].append(line)
            series[f"{name}#{k}"] = [sum((x[j] - mean[j]) * sign * vec[j][k] for j in range(m)) for x in d]
    scalar = {}
    for name, col in (("USDBRL", "PTAX"), ("IPCA", "IPCA_IDX")):
        x = [math.log(float(b[col]) / float(a[col])) for a, b in zip(rows, rows[1:])]
        m = sum(x) / len(x)
        series[name] = [v - m for v in x]
        scalar[name] = math.sqrt(12 * sum(v * v for v in series[name]) / (len(x) - 1))
    names = list(series)
    dot = lambda a, b: sum(x * y for x, y in zip(series[a], series[b]))
    corr = [[1.0 if a == b else round(dot(a, b) / math.sqrt(dot(a, a) * dot(b, b)), 4) for b in names] for a in names]
    return vol, scalar, names, corr


def write(date, tab, out):
    c, (fx, gap) = curves(tab), spot(tab, curves(tab))
    vol, scalar, names, corr = history(ROOT / "data" / "market_history.csv")
    days = [add_bd(date, 21 * k) for k in range(BUCKETS + 1)]
    f = {}
    for n in c:
        x = [21 * k if n in ("DI", "DAP") else (d - date).days for k, d in enumerate(days)]
        y = [c[n].ln(v) for v in x]
        f[n] = [12 * (a - b) for a, b in zip(y, y[1:])]
    num = lambda v: " ".join(f"{x + 0.0:.10g}" for x in v)  # + 0.0: sem "-0"
    L = [f"# Curvas: B3, Taxas de Mercado para Swaps de {date} (tools/mercado_b3.py). Forwards continuas por balde de 21 dias uteis.",
         "# Vols e correlacoes: historicas (data/market_history.csv), NAO sao de mercado. IPCA: hoje = 1.",
         f"date {date}", "vols historica", f"scalar USDBRL {fx:.6f} {scalar['USDBRL']:.6f} USD", f"scalar IPCA 1 {scalar['IPCA']:.6f} DAP"]
    for n in ("DI", "USD", "DAP"):
        L.append(f"curve {n} {num(f[n])}")
        L += [f"vol {n} {num(v)}" for v in vol[n]]
    L.append(f"spread SOFR USD {num(a - b for a, b in zip(f['SOFR'], f['USD']))}")
    L.append("names " + " ".join(names))
    L += ["corr " + num(r) for r in corr]
    out.write_text("\n".join(L) + "\n", encoding="utf-8", newline="\n")
    print(f"{out}: {BUCKETS} baldes; USDBRL {fx:.4f} (repete a curva de PTAX da B3 com erro de ate {gap * 1e4:.1f} bp)")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("date", type=dt.date.fromisoformat)
    p.add_argument("--file", help="arquivo TSaammdd.ex_ ja baixado")
    p.add_argument("--vertices", help="grava tambem os vertices originais (casos_swaps.py usa)")
    p.add_argument("-o", "--output")
    a = p.parse_args()
    if not is_bd(a.date):
        raise SystemExit("mercado_b3: a data nao e dia util")
    if a.file:
        raw = Path(a.file).read_bytes()
    else:
        with urllib.request.urlopen(URL.format(a.date), timeout=60) as r:
            raw = r.read()
    tab = read(raw)
    need = {"PRE": tab["PRE"], "DPL": tab["DPL"], "DOC": tab["DOC"], "ZUS": tab["ZUS"], "PTX": tab["PTX"]}
    assert all(bd(a.date, a.date + dt.timedelta(dc)) == du for dc, du, _ in need["PRE"] if dc > 1), "calendario diferente do da B3"
    write(a.date, tab, Path(a.output) if a.output else ROOT / "data" / f"mercado_{a.date}.txt")
    v = ROOT / "data" / f"b3_vertices_{a.date}.csv" if not a.vertices else Path(a.vertices)
    rows = ["curva,dias_corridos,dias_uteis,valor"] + [f"{k},{dc},{du},{x:g}" for k, t in need.items() for dc, du, x in t]
    v.write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    sys.exit(main())
