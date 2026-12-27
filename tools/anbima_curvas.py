"""Converte as curvas de credito da ANBIMA (AAA, AA, A) para o CSV lido pelo demo_quote. Nao baixa nada.

    py tools/anbima_curvas.py curvas.json --unit pct -o out/curvas_credito.csv

Entradas aceitas:
  - JSON da API ANBIMA Feed, /feed/precos-indices/v1/debentures/curvas-credito (pede credencial);
  - CSV com as mesmas colunas (vertice_anos, aaa, aa, a), separado por ; ou , e com decimal , ou .

`--unit` e obrigatorio porque a documentacao da API nao diz a unidade: confira um valor conhecido.
  pct = 1,25 quer dizer 1,25% a.a.      bp = 125 quer dizer 1,25% a.a.
"""
import argparse
import csv
import io
import json
import math
import sys
from pathlib import Path

RATINGS = ("aaa", "aa", "a")


def fail(msg):
    raise SystemExit(f"anbima_curvas: {msg}")


def number(x):
    if isinstance(x, (int, float)):
        return float(x)
    s = str(x).strip()
    return float(s.replace(".", "").replace(",", ".") if "," in s else s)


def load(text):
    if text.lstrip()[:1] in "[{":
        rows = json.loads(text)
        return rows if isinstance(rows, list) else [rows]
    lines = text.splitlines()
    first = next((i for i, x in enumerate(lines) if "aaa" in x.lower()), None)
    if first is None:
        fail("nao achei a linha de cabecalho com aaa, aa e a")
    sep = ";" if ";" in lines[first] else ","
    return list(csv.DictReader(io.StringIO("\n".join(lines[first:])), delimiter=sep))


def convert(text, unit):
    out, dates = [], set()
    for r in load(text):
        r = {str(k).strip().lower().replace("é", "e"): v for k, v in r.items() if k}
        if "vertice_anos" not in r or any(k not in r for k in RATINGS):
            fail(f"esperava as colunas vertice_anos, aaa, aa e a; vieram {sorted(r)}")
        if r.get("data_referencia"):
            dates.add(r["data_referencia"])
        for k in RATINGS:
            if r[k] in (None, ""):
                continue
            t, s = number(r["vertice_anos"]), number(r[k]) * (100 if unit == "pct" else 1)
            if not (t > 0 and math.isfinite(s)):
                fail(f"valor invalido em {r}")
            if not 0 <= s <= 3000:
                fail(f"spread de {s:.0f} bp no {k.upper()} de {t} anos: confira --unit")
            out.append((k.upper(), t, s))
    if len(dates) > 1:
        fail(f"mais de uma data no arquivo: {sorted(dates)}")
    if {r[0] for r in out} != {k.upper() for k in RATINGS}:
        fail("faltam ratings no arquivo")
    return sorted(out), dates.pop() if dates else None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("file")
    p.add_argument("--unit", choices=("pct", "bp"), required=True)
    p.add_argument("-o", "--output", default="out/curvas_credito.csv")
    a = p.parse_args()
    rows, date = convert(Path(a.file).read_text(encoding="utf-8-sig"), a.unit)
    out = Path(a.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("rating,tenor,spread_bp\n" + "".join(f"{r},{t:g},{s:.10g}\n" for r, t, s in rows), encoding="utf-8")
    print(f"{len(rows)} pontos{f' de {date}' if date else ''} em {out}")


if __name__ == "__main__":
    sys.exit(main())
