"""Peças para escrever adapters: ler números e datas brasileiros, converter taxas em descontos e gravar a pasta da carteira.
Formato da pasta: docs/integracao/formato_da_carteira.md. Exemplo de uso: adapter_exemplo.py. So biblioteca padrao."""
import csv
import datetime as dt
import math
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from calendario import add_bd, add_months, adjust, amortization, bd, is_bd, schedule  # noqa: E402,F401


# ---- ler ----
def rows(path, sep=";", encoding="utf-8-sig"):
    """Linhas de um CSV como dicionarios. Cada uma leva em '_linha' o numero da linha, para as mensagens de erro."""
    with open(path, encoding=encoding, newline="") as f:
        reader = csv.DictReader(f, delimiter=sep)
        out = []
        for r in reader:
            r = {(k or "").strip(): (v or "").strip() for k, v in r.items()}
            r["_linha"] = f"{os.path.basename(path)}:{reader.line_num}"
            out.append(r)
        return out


def br_number(s):
    """'1.234.567,89' -> 1234567.89. Recusa o que for ambiguo, como 1.234 sem virgula."""
    s = s.strip()
    if "," in s:
        whole, cents = s.split(",")
        parts = whole.lstrip("-").split(".")
        if len(parts) > 1 and any(len(p) != 3 for p in parts[1:]):
            raise ValueError(f"numero mal formado: {s!r}")
        return float(whole.replace(".", "") + "." + cents)
    if "." in s:
        raise ValueError(f"{s!r}: o ponto e milhar ou decimal? Descubra na fonte e trate no adapter")
    return float(s)


def br_percent(s):
    """'13,75' ou '13,75%' -> 0.1375"""
    return br_number(s.replace("%", "")) / 100.0


def br_date(s):
    """'31/12/2026' -> date"""
    return dt.datetime.strptime(s.strip(), "%d/%m/%Y").date()


# ---- taxa -> desconto. Descubra a convencao da fonte ANTES de escolher ----
def df_exp252(rate, today, day):
    """taxa exponencial, dias uteis / 252 (pre, DI, cupom de IPCA)"""
    return (1.0 + rate) ** (-bd(today, day) / 252.0)


def df_lin360(rate, today, day):
    """taxa linear, dias corridos / 360 (cupom cambial, SOFR a termo curta)"""
    return 1.0 / (1.0 + rate * (day - today).days / 360.0)


def df_cont(rate, years):
    """taxa continua, com o prazo ja em anos na contagem da fonte"""
    return math.exp(-rate * years)


def pd_from_spread(spread, years, lgd):
    """pd acumulada a partir de um spread de credito: 1 - exp(-s T / LGD)"""
    return 1.0 - math.exp(-spread * years / lgd)


# ---- gravar ----
TRADE_COLUMNS = ("trade netting_set produto lado ativo quantidade strike strike2 fixing vencimento media_inicio media_fim barreira barreira_tipo tocou "
                 "observacao extremo liquidacao cambio_fixo ptax quebra_conjunta").split()
SET_COLUMNS = ("netting_set carteira rating lgd csa threshold_cliente threshold_nosso mta_cliente mta_nosso mpor_dias frequencia_margem reuso valor_independente "
               "arredondamento saldo_colateral limite_pfe salto_dolar").split()
LEG_COLUMNS = "trade perna lado tipo notional taxa percentual_cdi tenor inicio acumulado fixing fixing_seguinte".split()


def text(x):
    if x is None:
        return ""
    if isinstance(x, bool):
        return "sim" if x else "nao"
    if isinstance(x, dt.date):
        return x.isoformat()
    s = repr(x) if isinstance(x, float) else str(x)
    if "," in s:
        raise ValueError(f"{s!r}: virgula dentro de um campo")
    return s


class Folder:
    """Junta as tabelas na memoria e grava tudo no fim. Uma coluna com nome errado para aqui, e nao no calculo."""

    def __init__(self, path):
        self.path, self.tables = path, {}

    def table(self, name, columns):
        self.tables.setdefault(name, (list(columns), []))
        return self

    def add(self, name, **values):
        columns, data = self.tables[name]
        wrong = set(values) - set(columns)
        if wrong:
            raise KeyError(f"{name}: coluna que nao existe no formato: {', '.join(sorted(wrong))}")
        data.append([text(values.get(c)) for c in columns])

    def save(self):
        os.makedirs(self.path, exist_ok=True)
        for name, (columns, data) in self.tables.items():
            with open(os.path.join(self.path, name), "w", encoding="utf-8", newline="\n") as f:
                f.write(",".join(columns) + "\n")
                f.writelines(",".join(r) + "\n" for r in data)
