"""Exposicao indireta do XVA ao IBOV e ao S&P 500 (docs/arquitetura/exposicao_bolsa.md). Nao simula nada.

    efeito de uma queda de 1% do indice = - soma sobre os fatores de  beta do fator x sensibilidade do XVA ao fator

As sensibilidades sao as gravadas pela rodada oficial. Os betas vem de um CSV, um fator por linha:

    tipo,fator,ibov,spx,ibov_junto,spx_junto,r2_ibov,r2_spx,r2_junto,observacoes,inicio,fim,origem
    credit,BB,-9.5,-11.2,-5.6,-7.5,,,,,,,inventado

beta = quanto o fator muda, na unidade da sua sensibilidade (UNITS), quando o indice SOBE 1%.
  ibov, spx               cada indice sozinho (uma regressao para cada um). Nao se somam: os dois andam juntos
  ibov_junto, spx_junto   os dois na mesma regressao. Estes se somam
Fator da carteira sem linha no arquivo e erro, nunca zero. Para nao haver efeito, escreva 0.
"""
import csv
import math
from collections import defaultdict

UNITS = {"curve": "bp", "future": "bp ao ano", "spot": "%", "credit": "bp", "own_credit": "bp", "funding": "bp", "col_spread": "bp",
         "curve_vol": "% da vol", "spot_vol": "pontos de vol"}
BETAS = ("ibov", "spx", "ibov_junto", "spx_junto")
FIT = ("r2_ibov", "r2_spx", "r2_junto", "observacoes", "inicio", "fim")
HEAD = ("tipo", "fator", *BETAS, *FIT, "origem")
VA = ("cva", "dva", "fva", "colva", "mva")


class BetaError(ValueError):
    pass


def read_betas(path):
    """{(tipo, fator): linha}. Para no primeiro problema, com arquivo e linha."""
    try:
        with open(path, encoding="utf-8-sig", newline="") as f:
            lines = [(n, x) for n, x in enumerate(f, 1) if x.strip() and not x.startswith("#")]
    except (OSError, UnicodeDecodeError) as e:
        raise BetaError(f"{path}: {getattr(e, 'strerror', None) or 'nao esta em UTF-8'}") from None
    rows = list(csv.reader(x for _, x in lines))
    if not rows or tuple(rows[0]) != HEAD:
        raise BetaError(f"{path}: esperava as colunas {','.join(HEAD)}")
    out = {}
    for (n, _), row in zip(lines[1:], rows[1:]):
        where = f"{path}, linha {n}"
        if len(row) != len(HEAD):
            raise BetaError(f"{where}: {len(row)} colunas, esperava {len(HEAD)}")
        r = dict(zip(HEAD, (x.strip() for x in row)))
        key = r["tipo"], r["fator"]
        if r["tipo"] not in UNITS or not r["fator"]:
            raise BetaError(f"{where}: tipo desconhecido ou fator vazio. Tipos: {', '.join(UNITS)}")
        if key in out:
            raise BetaError(f"{where}: {'|'.join(key)} repetido")
        if not r["origem"]:
            raise BetaError(f"{where}: diga a origem do beta")
        for k in (*BETAS, *FIT[:4]):
            if not r[k] and k in FIT:
                r[k] = None
                continue
            try:
                r[k] = float(r[k])
            except ValueError:
                r[k] = math.nan
            if not math.isfinite(r[k]):
                raise BetaError(f"{where}: {k} precisa de um numero")
        out[key] = r
    if not out:
        raise BetaError(f"{path}: nenhum beta")
    return out


def factors(agg, rating):
    """Sensibilidade paralela de um netting set: {(tipo, fator): [cva, dva, fva, colva, mva]}. `agg` e o de xva_dashboards.aggregate."""
    out = defaultdict(lambda: [0.0] * len(VA))
    for key, v in agg.items():
        kind, f, _ = key.split("|")
        t = out[kind, rating if kind == "credit" else f]
        for i in range(len(VA)):
            t[i] += v[i]
    return out


def exposure(agg, rating, betas):
    """{'rows': [[tipo, fator, sens por medida]]}, so os fatores com risco, ou {'error': ...}. A tela multiplica pelos betas."""
    fs = {k: v for k, v in factors(agg, rating).items() if any(v)}
    missing = sorted("|".join(k) for k in fs if k not in betas)
    if missing:
        return {"error": "falta o beta de " + ", ".join(missing)}
    return {"rows": [[*k, v] for k, v in sorted(fs.items())]}


def fall(rows, betas, pct=1.0):
    """{coluna de beta: [cva, dva, fva, colva, mva]}: quanto cada medida muda se o indice CAI pct%"""
    return {b: [-pct * sum(betas[k, f][b] * v[i] for k, f, v in rows) for i in range(len(VA))] for b in BETAS}


def total(v):
    return v[0] - v[1] + v[2] + v[3] + v[4]


def for_page(betas):
    """O que a tela mostra dos betas."""
    fields = (*BETAS, *FIT, "origem")
    return {"units": UNITS, "rows": {"|".join(k): [r[c] for c in fields] for k, r in betas.items()}}
