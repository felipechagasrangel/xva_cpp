"""FVA de cada netting set para varias curvas de FTP, sem Monte Carlo. So biblioteca padrao.

    py tools/ftp.py out/xva.db curvas.csv                      ultima data, todas as carteiras
    py tools/ftp.py out/xva.db curvas.csv --date 2026-01-20 --book CARTEIRA_1 -o fva.csv

curvas.csv: curve,until,borrow_bp,lend_bp. Uma linha por faixa: o spread vale do `until` anterior ate este (anos); a ultima
faixa segue ate o fim. Com --kind zero, o numero e o spread medio de hoje ate o prazo, e aqui vira o de cada faixa.

A rodada oficial grava em funding_profile, por netting set e periodo:
    need    o que se espera captar   E[D max(F, 0)] x sobrevivencia x dt
    excess  o que se espera sobrar   E[D max(-F, 0)] x sobrevivencia x dt
e entao  FVA = soma(borrow(t0) x need - lend(t0) x excess).  A curva "hoje" refaz o FVA oficial.
O FVA da carteira e a soma dos netting sets. Ver docs/arquitetura/fva_por_ftp.md.
"""
import argparse
import csv
import math
import sys
from bisect import bisect_right
from collections import defaultdict
from contextlib import closing
from pathlib import Path

from plot_xva import fail
from xva_db import MARKET, Db, Store, connect

SIDES = ("borrow", "lend")


def forward(until, v):
    """Spread medio ate cada prazo -> spread de cada faixa."""
    out, a, acc = [], 0.0, 0.0
    for t, x in zip(until, v):
        out.append((x * t - acc) / (t - a))
        a, acc = t, x * t
    return out


def make(name, until, borrow, lend, kind="forward"):
    """{side: ([fim de cada faixa menos a ultima], [spread em decimal])}"""
    if not until or any(not (math.isfinite(t) and t > a) for a, t in zip([0.0, *until], until)):
        fail(f"curva {name}: prazos em anos, positivos e crescentes")
    out = {}
    for side, v in zip(SIDES, (borrow, lend)):
        if len(v) != len(until) or not all(math.isfinite(x) for x in v):
            fail(f"curva {name}: um spread por prazo")
        out[side] = (list(until[:-1]), [1e-4 * x for x in (forward(until, v) if kind == "zero" else v)])
    return out


def read_curves(path, kind="forward"):
    rows = defaultdict(list)
    with open(path, encoding="utf-8-sig", newline="") as f:
        r = csv.DictReader(f)
        if r.fieldnames != ["curve", "until", "borrow_bp", "lend_bp"]:
            fail(f"{path}: esperava as colunas curve,until,borrow_bp,lend_bp")
        for n, x in enumerate(r, 2):
            try:
                rows[x["curve"].strip()].append([float(x[k]) for k in ("until", "borrow_bp", "lend_bp")])
            except (TypeError, ValueError):
                fail(f"{path}, linha {n}: numero invalido")
    if not rows or "hoje" in rows or "" in rows:
        fail(f"{path}: pelo menos uma curva, com nome, e diferente de 'hoje'")
    return {name: make(name, *map(list, zip(*v)), kind) for name, v in rows.items()}


def today(st, d):
    out = {}
    for side in SIDES:
        q = sorted((r["bucket"], r["tenor"], r["value"]) for r in st.read("market", d, MARKET) if r["kind"] == side)
        out[side] = ([t for _, t, _ in q[1:]], [v for _, _, v in q])
    return out


def at(curve, t):
    return curve[1][bisect_right(curve[0], t + 1e-12)]


def fva(profile, curve):
    """(FCA, FBA) de uma lista de linhas de funding_profile"""
    return (sum(at(curve["borrow"], r["t0"]) * r["need"] for r in profile), sum(at(curve["lend"], r["t0"]) * r["excess"] for r in profile))


def profiles(st, d, b):
    out = defaultdict(list)
    for r in st.read("funding_profile", d, b):
        out[r["netting_set"]].append(r)
    if not out:
        fail(f"{d}/{b}: rodada sem o perfil de funding. Refaca-a com demo_carteiras e rode xva_db.py load")
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("source", help="banco .db ou pasta de CSVs")
    p.add_argument("curves")
    p.add_argument("--date", help="padrao: a ultima")
    p.add_argument("--book", help="padrao: todas")
    p.add_argument("--kind", choices=("forward", "zero"), default="forward")
    p.add_argument("-o", "--output", help="CSV com portfolio,netting_set,curve,fca,fba,fva")
    a = p.parse_args()
    if Path(a.source).is_dir():
        run(Store(a.source), a)
    else:
        with closing(connect(a.source)) as con:
            run(Db(con), a)


def run(st, a):
    d = a.date or st.dates[-1]
    if d not in st.parts or (a.book and a.book not in st.parts[d]):
        fail("sem rodada para essa data e carteira")
    curves = {"hoje": today(st, d), **read_curves(a.curves, a.kind)}
    rows, total = [], defaultdict(float)
    print(f"FVA em {d}, R$\n\n{'':<24}" + "".join(f"{c[:16]:>17}" for c in curves))
    for b in [a.book] if a.book else st.parts[d]:
        part = defaultdict(float)
        for s, prof in profiles(st, d, b).items():
            v = {}
            for c, curve in curves.items():
                fca, fba = fva(prof, curve)
                v[c] = fca - fba
                part[c] += v[c]
                rows.append((b, s, c, fca, fba, v[c]))
            print(f"  {s:<22}" + "".join(f"{x:>17,.0f}" for x in v.values()))
        print(f"{b:<24}" + "".join(f"{part[c]:>17,.0f}" for c in curves) + "\n")
        for c in curves:
            total[c] += part[c]
    print(f"{'Total':<24}" + "".join(f"{total[c]:>17,.0f}" for c in curves))
    if a.output:
        with open(a.output, "w", encoding="utf-8", newline="") as f:
            w = csv.writer(f)
            w.writerow(("portfolio", "netting_set", "curve", "fca", "fba", "fva"))
            w.writerows(rows)


if __name__ == "__main__":
    sys.exit(main())
