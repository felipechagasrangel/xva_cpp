"""Estima os betas de tools/bolsa.py por regressao, a partir de um historico diario. So biblioteca padrao.

    py tools/estimar_betas.py trabalho/historico.csv trabalho/betas.csv --passo 5 --zero "col_spread|collateral"

Historico: uma linha por data, em ordem, com NIVEIS, e uma coluna "tipo|fator" para cada fator da carteira:

    data,ibov,spx,credit|BB,spot|USDBRL,curve|DI,...
    2025-01-02,120125.4,5868.55,0.0312,6.1625,0.1489,...

Juros, spreads e vols em fracao (0.0312 = 312 bp). S&P em dolar: o efeito do cambio fica na linha do dolar.
--passo N usa variacoes de N datas, sem sobreposicao. Padrao 5: a B3 e Nova York fecham em horas diferentes, e a variacao
de um dia desencontrada reduz o beta. Dado em branco e erro: use so as datas em que todos tem preco.
--zero marca os fatores que se decidiu nao mover com a bolsa; saem com beta 0 e essa origem.
"""
import argparse
import csv
import math
import sys
from datetime import date

import bolsa

MIN_OBS = 30


def change(kind, a, b):
    """Variacao na unidade da sensibilidade (bolsa.UNITS)"""
    return 100 * (b / a - 1) if kind in ("index", "spot", "curve_vol") else 100 * (b - a) if kind == "spot_vol" else 1e4 * (b - a)


def read(path):
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.reader(f))
    head = [h.strip() for h in rows[0]] if rows else []
    if head[:3] != ["data", "ibov", "spx"] or len(head) < 4:
        raise SystemExit(f"{path}: as colunas comecam por data,ibov,spx e seguem com tipo|fator")
    if len(set(head)) != len(head):
        raise SystemExit(f"{path}: coluna repetida")
    for h in head[3:]:
        if h.split("|")[0] not in bolsa.UNITS or h.count("|") != 1 or not h.split("|")[1]:
            raise SystemExit(f"{path}: coluna {h!r}. Esperava tipo|fator, com tipo em {', '.join(bolsa.UNITS)}")
    days, data = [], []
    for n, row in enumerate(rows[1:], 2):
        try:
            if len(row) != len(head):
                raise ValueError(f"{len(row)} colunas, esperava {len(head)}")
            d, v = date.fromisoformat(row[0].strip()), []
            for h, x in zip(head[1:], row[1:]):
                x = float(x) if x.strip() else math.nan
                if not math.isfinite(x) or (x <= 0 and h.split("|")[0] in ("ibov", "spx", "spot", "curve_vol", "spot_vol")):
                    raise ValueError(f"{h}: valor vazio ou invalido")
                v.append(x)
            if days and d <= days[-1]:
                raise ValueError("datas fora de ordem ou repetidas")
        except ValueError as e:
            raise SystemExit(f"{path}, linha {n}: {e}")
        days.append(d)
        data.append(v)
    return head[1:], days, data


def ols(y, *xs):
    """(betas, erros padrao, R2), com intercepto. Um ou dois regressores."""
    n = len(y)
    my, mx = sum(y) / n, [sum(x) / n for x in xs]
    yy = [a - my for a in y]
    xx = [[a - m for a in x] for x, m in zip(xs, mx)]
    S = [[sum(a * b for a, b in zip(p, q)) for q in xx] for p in xx]
    c = [sum(a * b for a, b in zip(p, yy)) for p in xx]
    if len(xs) == 1:
        inv = [[1 / S[0][0]]] if S[0][0] > 0 else None
    else:
        det = S[0][0] * S[1][1] - S[0][1] ** 2
        inv = [[S[1][1] / det, -S[0][1] / det], [-S[0][1] / det, S[0][0] / det]] if det > 1e-9 * S[0][0] * S[1][1] else None
    if inv is None:
        raise SystemExit("indice parado, ou IBOV e S&P identicos: nao da para separar os dois")
    b = [sum(p * q for p, q in zip(r, c)) for r in inv]
    sst, sse = sum(a * a for a in yy), sum((a - sum(k * x[i] for k, x in zip(b, xx))) ** 2 for i, a in enumerate(yy))
    s2 = sse / (n - len(xs) - 1)
    return b, [math.sqrt(s2 * inv[i][i]) for i in range(len(xs))], 1 - sse / sst if sst > 0 else 0.0


def estimate(path, step, zeros):
    head, days, data = read(path)
    pick = list(range(len(days) - 1, -1, -step))[::-1]  # termina na ultima data
    if len(pick) - 1 < MIN_OBS:
        raise SystemExit(f"{path}: {max(len(pick) - 1, 0)} variacoes de {step} datas; o minimo e {MIN_OBS}")
    moves = [[change("index" if j < 2 else h.split("|")[0], data[a][j], data[b][j]) for a, b in zip(pick, pick[1:])] for j, h in enumerate(head)]
    out, shown = [], []
    for h, y in zip(head[2:], moves[2:]):
        if h in zeros:
            raise SystemExit(f"--zero {h}: esse fator tem historico. Tire a coluna ou o --zero")
        (bi,), (ei,), ri = ols(y, moves[0])
        (bs,), (es,), rs = ols(y, moves[1])
        (ji, js), (fi, fs), rj = ols(y, moves[0], moves[1])
        out.append([*h.split("|"), *(f"{x:.6g}" for x in (bi, bs, ji, js)), *(f"{x:.3f}" for x in (ri, rs, rj)), len(y), days[pick[0]], days[pick[-1]], f"regressao, passo {step}"])
        shown.append((h, bi, ei, bs, es, ji, fi, js, fs, rj))
    for h in zeros:
        if h.split("|")[0] not in bolsa.UNITS or h.count("|") != 1:
            raise SystemExit(f"--zero {h}: esperava tipo|fator")
        out.append([*h.split("|"), 0, 0, 0, 0, "", "", "", "", "", "", "zero por decisao"])
    return out, shown


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("historico")
    p.add_argument("saida")
    p.add_argument("--passo", type=int, default=5)
    p.add_argument("--zero", action="append", default=[], metavar="TIPO|FATOR")
    a = p.parse_args()
    if a.passo < 1:
        raise SystemExit("--passo: 1 ou mais")
    out, shown = estimate(a.historico, a.passo, a.zero)
    with open(a.saida, "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(bolsa.HEAD)
        w.writerows(out)
    print("Mudanca do fator para +1% do indice, com o erro padrao entre parenteses\n")
    print(f"{'fator':24} {'IBOV sozinho':>20} {'S&P sozinho':>20} {'IBOV junto':>20} {'S&P junto':>20} {'R2':>6}")
    for h, *v, r in shown:
        print(f"{h:24} " + " ".join(f"{v[i]:>11.3f} ({v[i + 1]:.3f})" for i in range(0, 8, 2)) + f" {r:>6.2f}")
    print(f"\ngravado: {a.saida} ({len(out)} fatores)")


if __name__ == "__main__":
    sys.exit(main())
