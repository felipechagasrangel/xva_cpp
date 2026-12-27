"""Swaps longos inventados, sobre as curvas reais do dia, com o preco calculado fora do motor.

    py tools/casos_swaps.py        grava data/casos_swaps.json (modelos da tela de cotacao) e data/casos_swaps.txt (teste C++)

Os contratos sao ficticios, com as estruturas comuns de um swap longo: muitos fluxos, carencia, SAC, amortizacao
irregular, inicio no passado ou no futuro. O preco usa os VERTICES da B3 (data/b3_vertices_*.csv), sem baldes e sem vol; o
motor usa baldes de 21 dias uteis. A diferenca entre os dois e o que tests/test_swaps.cpp mede.
"""
import csv
import datetime as dt
import json
import math
from pathlib import Path

import swaps
from calendario import add_months, amortization, bd, schedule
from mercado_b3 import curves, spot

DATA = Path(__file__).resolve().parent.parent / "data"
REF = dt.date(2026, 12, 23)
D = dt.date
# Acumulados ate 23/12/2026, das series publicas do BCB (12 e 433) e do Fed de NY (SOFR Averages and Index)
CDI_SEP16 = 1.0346136141972433 - 1  # 16/09/2026 a 22/12/2026
IPCA_2Y = 1.110220193694133 - 1     # IPCA de set/2024 a nov/2026
SOFR_SEP16 = 1.27253723 / 1.25896819 - 1


def leg(side, kind, rate, start, end, months, n, amort="bullet", grace=0, **k):
    dates = schedule(start, end, months)
    am = amort(dates) if callable(amort) else amortization(amort, n, start, dates, grace)
    return {"side": side, "kind": kind, "rate": rate, "leverage": 1.0, "tenor": "1D", "start": start.isoformat(),
            "accrued": None, "fixing": None, "flows": [[d.isoformat(), a] for d, a in zip(dates, am)], **k}


def irregular(n, weights):
    """Parcelas proporcionais a uma lista repetida, como em cronograma de projeto."""
    def f(dates):
        w = [0.0 if i < 4 else weights[i % len(weights)] * (1 + 0.03 * i) for i in range(len(dates))]
        out = [round(n * x / sum(w), 2) for x in w]
        out[-1] = round(n - sum(out[:-1]), 2)
        return out
    return f


def swap(n, a, b, **k):
    return {"product": "swap", "notional": n, "fx": None, "legs": [a, b], **k}


def cases():
    y = lambda k: add_months(REF, 12 * k)
    old = D(2024, 9, 16)
    fwd = D(2027, 12, 15)
    M = 1e6
    odd = irregular(150 * M, [1, 1, 2, 0, 1.5, 3])
    return [
        ("Pré x CDI, 10 anos, semestral", swap(100 * M, leg(1, "pre", 0.137, REF, y(10), 6, 100 * M), leg(-1, "cdi", 0.0, REF, y(10), 6, 100 * M))),
        ("Pré x CDI, 15 anos, SAC, 2 anos de carência",
         swap(200 * M, leg(-1, "pre", 0.1375, REF, y(15), 6, 200 * M, "sac", 24), leg(1, "cdi", 0.0, REF, y(15), 6, 200 * M, "sac", 24))),
        ("IPCA+ x CDI, 20 anos, SAC semestral", swap(300 * M, leg(1, "ipca", 0.074, REF, y(20), 6, 300 * M, "sac"), leg(-1, "cdi", 0.0, REF, y(20), 6, 300 * M, "sac"))),
        ("IPCA+ x CDI, 25 anos, projeto com 4 anos de carência",
         swap(500 * M, leg(1, "ipca", 0.0735, REF, y(25), 6, 500 * M, "sac", 48), leg(-1, "cdi", 0.0, REF, y(25), 6, 500 * M, "sac", 48))),
        ("IPCA+ x CDI+, 12 anos, amortização irregular",
         swap(150 * M, leg(1, "ipca", 0.082, REF, y(12), 3, 150 * M, odd), leg(-1, "cdi", 0.008, REF, y(12), 3, 150 * M, odd))),
        ("IPCA+ reset x 108% CDI, 8 anos, mensal",
         swap(80 * M, leg(1, "ipca_reset", 0.085, REF, y(8), 1, 80 * M, "sac"), leg(-1, "cdi", 0.0, REF, y(8), 1, 80 * M, "sac", leverage=1.08))),
        ("IPCA+ x Pré, 12 anos, semestral", swap(120 * M, leg(1, "ipca", 0.073, REF, y(12), 6, 120 * M), leg(-1, "pre", 0.137, REF, y(12), 6, 120 * M))),
        ("USD fixo x CDI+, 7 anos, SAC", swap(150 * M, leg(1, "usd", 0.066, REF, y(7), 6, 150 * M, "sac"), leg(-1, "cdi", 0.004, REF, y(7), 6, 150 * M, "sac"))),
        ("SOFR 1D+ x CDI, 10 anos, semestral", swap(200 * M, leg(1, "sofr", 0.017, REF, y(10), 6, 200 * M), leg(-1, "cdi", 0.0, REF, y(10), 6, 200 * M))),
        ("Term SOFR 3M+ x CDI, 5 anos, SAC trimestral",
         swap(100 * M, leg(1, "sofr", 0.018, REF, y(5), 3, 100 * M, "sac", tenor="3M"), leg(-1, "cdi", 0.0, REF, y(5), 3, 100 * M, "sac"))),
        ("Term SOFR 6M+ x Pré, 10 anos, pagamentos em datas diferentes",
         swap(100 * M, leg(1, "sofr", 0.017, REF, y(10), 6, 100 * M, tenor="6M"), leg(-1, "pre", 0.138, REF, y(10), 12, 100 * M))),
        ("USD fixo x IPCA+, 10 anos, SAC", swap(100 * M, leg(1, "usd", 0.064, REF, y(10), 6, 100 * M, "sac"), leg(-1, "ipca", 0.074, REF, y(10), 6, 100 * M, "sac"))),
        ("IPCA+ x CDI, em andamento desde 2024, até 2036",
         swap(250 * M, leg(1, "ipca", 0.066, old, D(2036, 9, 15), 6, 250 * M, "sac", accrued=IPCA_2Y),
              leg(-1, "cdi", 0.0, old, D(2036, 9, 15), 6, 250 * M, "sac", accrued=CDI_SEP16))),
        ("SOFR 1D+ x CDI, em andamento desde 2024, até 2031",
         swap(100 * M, leg(-1, "sofr", 0.02, old, D(2031, 9, 15), 6, 100 * M, "sac", accrued=SOFR_SEP16),
              leg(1, "cdi", 0.0, old, D(2031, 9, 15), 6, 100 * M, "sac", accrued=CDI_SEP16), fx=5.51)),
        ("IPCA+ x CDI, início daqui a 1 ano, 15 anos",
         swap(200 * M, leg(1, "ipca", 0.073, fwd, add_months(fwd, 180), 6, 200 * M, "sac", 24), leg(-1, "cdi", 0.0, fwd, add_months(fwd, 180), 6, 200 * M, "sac", 24))),
    ]


def vertices(path):
    tab = {}
    for r in csv.DictReader(open(path, encoding="utf-8")):
        tab.setdefault(r["curva"], []).append((int(r["dias_corridos"]), int(r["dias_uteis"]), float(r["valor"])))
    return tab


def price(t, c, fx):
    """MtM sem vol, periodo a periodo, na curva exata."""
    di = lambda d: math.exp(c["DI"].ln(bd(REF, d)))
    dap = lambda d: math.exp(c["DAP"].ln(bd(REF, d)))
    usd, sofr = (lambda d: math.exp(c["USD"].ln((d - REF).days))), (lambda d: math.exp(c["SOFR"].ln((d - REF).days)))
    pv = 0.0
    for l in t["legs"]:
        S = dt.date.fromisoformat(l["start"])
        dollar, kind, i = l["kind"] in ("usd", "sofr"), l["kind"], l["rate"]
        N = t["notional"] / ((t["fx"] or fx) if dollar else 1)
        index0 = 1 / (1 + l["accrued"]) if S < REF and kind == "ipca" else dap(S) / di(S) if kind == "ipca" else None
        for day, am in l["flows"]:
            E, am = dt.date.fromisoformat(day), am / ((t["fx"] or fx) if dollar else 1)
            if E > REF:
                tau, alpha, past = bd(S, E) / 252, (E - S).days / 360, S < REF
                if kind == "pre":
                    v = (N * ((1 + i) ** tau - 1) + am) * di(E)
                elif kind == "cdi":
                    g = (1 + l["accrued"]) * di(E) ** -l["leverage"] if past else (di(S) / di(E)) ** l["leverage"]
                    v = (N * (g * (1 + i) ** tau - 1) + am) * di(E)
                elif kind == "ipca":
                    v = (N * ((1 + i) ** tau - 1) + am) * (dap(E) / di(E)) / index0 * di(E)
                elif kind == "ipca_reset":
                    infl = dap(E) / di(E) * (1 + l["accrued"] if past else di(S) / dap(S))
                    v = (N * ((1 + i) ** tau * infl - 1) + am) * di(E)
                elif kind == "usd":
                    v = (N * i * alpha + am) * fx * usd(E)
                else:
                    R = (1 + l["accrued"]) / sofr(E) if past else sofr(S) / sofr(E)
                    v = (N * (R - 1 + i * alpha) + am) * fx * usd(E)
                pv += l["side"] * v
            N -= am
            S = E
    return pv


def main():
    tab = vertices(DATA / f"b3_vertices_{REF}.csv")
    c = curves(tab)
    fx = round(spot(tab, c)[0], 6)  # como no arquivo de mercado
    models, L = [], [f"# Swaps ficticios sobre as curvas da B3 de {REF} (tools/casos_swaps.py). mtm: conta em Python, na curva exata."]
    for k, (name, t) in enumerate(cases(), 1):
        ok = swaps.clean(t, REF, 8379)
        pv = price(ok, c, fx)
        flows = [len(l["flows"]) for l in ok["legs"]]
        L.append(f"# {name}")
        L.append(swaps.text(f"S{k:02d}", ok, REF, fx) + f"mtm {pv!r}")
        models.append({"name": name, "trade": t})
        print(f"S{k:02d} {name}: {flows[0]} + {flows[1]} fluxos, MtM {pv / 1e6:+.3f} mi ({pv / t['notional'] * 1e4:+.0f} bp)")
    (DATA / "casos_swaps.txt").write_text("\n".join(L) + "\n", encoding="utf-8", newline="\n")
    (DATA / "casos_swaps.json").write_text(json.dumps({"date": REF.isoformat(), "models": models}, ensure_ascii=False), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
