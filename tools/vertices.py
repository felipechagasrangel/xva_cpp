"""DV01 por vertice: quanto o XVA muda se a taxa cotada de UM vencimento da curva sobe 1 bp, com as dos outros paradas.

O motor da o risco de cada forward mensal (balde de 21 dias uteis). Entre dois vertices a forward e constante, entao subir a
taxa zero do vertice i sobe as forwards entre i-1 e i e desce as entre i e i+1. Depois do ultimo vertice a ultima forward se
repete. Nada e recalculado: e a mesma sensibilidade, somada com outros pesos.

    curva        vertices                                                     taxa cotada
    DI, USD      1o dia util do mes: 3 meses, trimestres ate 2 anos, janeiros   DI: 252 composta. USD: linear/360
    DAP, NTNB    15/mai dos anos impares e 15/ago dos pares (NTN-B)           252 composta
    as outras    1, 3, 6 meses, 1 a 5, 7, 10, 15, 20 e 30 anos                linear/360 (commodity: inclinacao ao ano, continua)

As taxas sao zero, e nao par. Para trocar os vertices, mude RULES.
"""
import datetime as dt
import math

from calendario import LAST, add_months, adjust, bd

BUCKET = 21  # dias uteis de um balde do motor, que vale 1/12 de ano
MONTH_CODE = "FGHJKMNQUVXZ"
TENORS = (1, 3, 6, 12, 24, 36, 48, 60, 84, 120, 180, 240, 360)
YEARS = 40


def futures(code):
    def rule(ref):
        first = ref.replace(day=1)
        for k in range(1, 12 * YEARS):
            m = add_months(first, k)
            if k <= 3 or k <= 24 and m.month in (1, 4, 7, 10) or m.month == 1:
                yield f"{code}{MONTH_CODE[m.month - 1]}{m:%y}", m
    return rule


def ntnb(ref):
    for y in range(ref.year, ref.year + YEARS):
        d = dt.date(y, 5 if y % 2 else 8, 15)
        yield f"{'mai' if y % 2 else 'ago'}/{d:%y}", d


def tenors(ref):
    for m in TENORS:
        yield f"{m // 12}a" if m % 12 == 0 else f"{m}m", add_months(ref, m)


RULES = {"DI": (futures("DI1"), "exp252"), "USD": (futures("DDI"), "lin360"), "DAP": (ntnb, "exp252"), "NTNB": (ntnb, "exp252")}
BASE = {"SOFR": "USD"}  # sem vol propria, o armazenamento guarda destas curvas so o spread sobre a base


def convention(kind, factor):
    return (tenors, "continuous") if kind == "future" else RULES.get(factor, (tenors, "lin360"))


def rate_step(name, total, t, days):
    """Quanto a taxa continua acumulada ate o vertice (`total`) anda quando a taxa cotada anda 1."""
    if name == "exp252":
        return t * math.exp(-total / t)
    if name == "lin360":
        return days / 360 * math.exp(-total)
    return t


def weights(date, kind, factor, forward):
    """[(nome, vencimento, [peso de cada balde])]. `forward`: a taxa continua de cada balde da curva."""
    ref, n = dt.date.fromisoformat(date), len(forward)
    rule, name = convention(kind, factor)
    points, last = [], 0
    for label, d in rule(ref):
        if d > LAST:
            break
        d = adjust(d)
        days = bd(ref, d)
        if days > n * BUCKET:
            break
        if days > last:
            points.append((label, d, days))
            last = days
    if not points:
        raise ValueError(f"curva {factor}: nenhum vertice dentro dos {n} meses que o motor guarda")
    inside = lambda a, b, j: max(0.0, min(b / BUCKET, j + 1) - max(a / BUCKET, j))  # parte do balde j entre os dias a e b
    edges = [0] + [p[2] for p in points]
    mean = []  # forwards de cada trecho por unidade da taxa acumulada
    for i, (a, b) in enumerate(zip(edges, edges[1:])):
        stop = n * BUCKET if i == len(points) - 1 else b
        mean.append([inside(a, stop, j) / ((b - a) / BUCKET / 12) for j in range(n)])
    out = []
    for i, (label, d, days) in enumerate(points):
        total = sum(f / 12 * inside(0, days, j) for j, f in enumerate(forward))
        k = rate_step(name, total, days / BUCKET / 12, (d - ref).days)
        after = mean[i + 1] if i + 1 < len(points) else [0.0] * n
        out.append((label, d.isoformat(), [k * (x - y) for x, y in zip(mean[i], after)]))
    return out


def ladder(points, rows):
    """[(nome, vencimento, valores)] sem os vertices zerados. `rows`: {balde: [valores por +1 bp na forward]}."""
    out = []
    size = len(next(iter(rows.values()), []))
    for label, date, w in points:
        v = [sum(w[b] * x[q] for b, x in rows.items()) for q in range(size)]
        if any(v):
            out.append((label, date, v))
    return out


def from_quote(date, curves):
    """O que o demo_quote grava em `curve_buckets`, em vertices."""
    return [{"kind": c["kind"], "factor": c["factor"], "name": n, "date": d, "value": v}
            for c in curves for n, d, v in ladder(weights(date, c["kind"], c["factor"], c["forward"]), {int(r[0]): r[1:] for r in c["rows"]})]


def store_weights(date, market):
    """{(tipo, fator): weights} de todas as curvas de um dia do armazenamento. `market`: {(tipo, fator, balde): valor}."""
    curves = {}
    for (kind, factor, b), v in sorted(market.items()):
        if kind in ("curve", "future"):
            curves.setdefault((kind, factor), []).append(v)
    full = lambda k, f: [a + b for a, b in zip(f, curves["curve", BASE[k[1]]])] if k[0] == "curve" and k[1] in BASE and ("curve_vol", k[1] + "#0", 0) not in market else f
    return {k: weights(date, *k, full(k, f)) for k, f in curves.items()}


def from_store(points, sens):
    """{netting set: {'vertex|DI|20280103|DI1F28': [cva, dva, fva, colva, mva]}}, das sensibilidades de xva_db.load_sens."""
    rows = {}
    for (s, kind, f, b), (_, v) in sens.items():
        if kind in ("curve", "future"):
            rows.setdefault((s, kind, f), {})[b] = v
    out = {}
    for (s, kind, f), r in rows.items():
        for n, d, v in ladder(points[kind, f], r):
            out.setdefault(s, {})[f"{'vertex' if kind == 'curve' else 'vertex_future'}|{f}|{d.replace('-', '')}|{n}"] = v
    return out
