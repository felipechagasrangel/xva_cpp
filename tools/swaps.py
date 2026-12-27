"""Swap por pernas com cronograma: conferencia, datas -> dias uteis e o texto que o motor le (swap.hpp).

    {"product": "swap", "notional": 1e8, "fx": 5.65, "legs": [perna, perna]}
    perna: {"side": 1, "kind": "ipca", "rate": 0.07, "leverage": 1, "tenor": "1D", "start": "2026-12-23",
            "accrued": None, "fixing": None, "flows": [["2027-06-23", 0.0], ...]}

  side      +1 recebemos, -1 pagamos: uma de cada. rate None: a taxa que zera o MtM (so em uma perna)
  flows     data de pagamento e amortizacao em R$; a soma e o notional. Dia sem pregao vira o proximo dia util
  accrued   so se a perna ja comecou: variacao ate hoje (0,05 = 5%). CDI e SOFR 1D: do periodo corrente, sem o spread
            (no CDI, ja com o percentual). IPCA: desde o inicio. IPCA reset: do periodo corrente
  fixing    Term SOFR do periodo corrente, se ja comecou
A perna usd e uma taxa fixa em moeda estrangeira: a de `pair` ("MXNBRL"; None: USDBRL). SOFR so em dolar.
Pernas em moeda estrangeira: notional e amortizacoes divididos por `fx`, o cambio do contrato (None: o spot).
"""
import datetime as dt
import math

from calendario import LAST, adjust, bd

KINDS = {"pre": "Pré", "cdi": "CDI", "ipca": "IPCA+", "ipca_reset": "IPCA+ reset", "usd": "USD", "sofr": "SOFR"}
TENORS = {"1D": 0, "1M": 1, "3M": 3, "6M": 6, "12M": 12}
MAX_FLOWS = 400


def day(v, what):
    try:
        d = dt.date.fromisoformat(v)
    except (TypeError, ValueError):
        raise ValueError(f"{what}: data invalida") from None
    if not 2015 <= d.year <= LAST.year:
        raise ValueError(f"{what}: ano fora de 2015 a {LAST.year}")
    return adjust(d)


def num(v, what, lo, hi):
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v) or not lo <= v <= hi:
        raise ValueError(f"{what}: use um numero entre {lo:g} e {hi:g}")
    return float(v)


def clean(t, ref, max_days):
    """Confere tudo e devolve so os campos conhecidos. ValueError com a mensagem para a tela."""
    n = num(t.get("notional"), "notional", 1000, 1e11)
    pair = t.get("pair")  # quem chama ja conferiu que esta no mercado
    fx = None if t.get("fx") is None else num(t["fx"], "cambio do contrato", 1e-5 if pair else 0.1, 1000)
    legs = t.get("legs")
    if not isinstance(legs, list) or len(legs) != 2 or not all(isinstance(l, dict) for l in legs):
        raise ValueError("swap: informe duas pernas")
    if sorted(l.get("side") if l.get("side") in (1, -1) else 0 for l in legs) != [-1, 1]:
        raise ValueError("swap: uma perna ativa e uma passiva")
    if pair and any(l.get("kind") == "sofr" for l in legs):
        raise ValueError(f"swap: SOFR so existe em dolar, e a moeda escolhida e {pair[:-3]}")
    if pair and not any(l.get("kind") == "usd" for l in legs):
        raise ValueError(f"swap: a moeda {pair[:-3]} pede uma perna de taxa fixa em moeda estrangeira")
    if sum(l.get("rate") is None for l in legs) > 1:
        raise ValueError("swap: so uma perna pode ficar sem taxa")
    out = []
    for l in legs:
        kind = l.get("kind")
        if kind not in KINDS:
            raise ValueError("perna de tipo desconhecido")
        name = f"perna {KINDS[kind]}"
        rate = None if l.get("rate") is None else num(l["rate"], f"{name}, taxa", -0.5, 2)
        lev = num(l.get("leverage") or 1.0, f"{name}, % do CDI", 0.01, 5) if kind == "cdi" else 1.0
        tenor = (l.get("tenor") or "1D") if kind == "sofr" else "1D"
        if tenor not in TENORS:
            raise ValueError("tenor de SOFR: " + ", ".join(TENORS))
        start, flows = day(l.get("start"), f"{name}, inicio"), l.get("flows")
        if not isinstance(flows, list) or not 1 <= len(flows) <= MAX_FLOWS:
            raise ValueError(f"{name}: informe de 1 a {MAX_FLOWS} fluxos")
        rows, last, total = [], start, 0.0
        for i, f in enumerate(flows, 1):
            if not isinstance(f, (list, tuple)) or len(f) != 2:
                raise ValueError(f"{name}, fluxo {i}: data e amortizacao")
            d, am = day(f[0], f"{name}, fluxo {i}"), num(f[1], f"{name}, fluxo {i}, amortizacao", 0, 1e11)
            if d <= last:
                raise ValueError(f"{name}, fluxo {i}: a data precisa ser depois da anterior")
            m, du = TENORS[tenor], bd(last, d)
            if m and (du > 21 * m + 5 or (i > 1 and du < 21 * m - 5)):
                raise ValueError(f"{name}, fluxo {i}: periodo de {du} dias uteis nao casa com o tenor {tenor}")
            rows.append([d.isoformat(), am])
            last, total = d, total + am
        if abs(total - n) > 1.0:
            raise ValueError(f"{name}: as amortizacoes somam {total:,.2f}, e o notional e {n:,.2f}")
        rows[-1][1] = round(rows[-1][1] + n - total, 2)
        if rows[-1][1] < 0:
            raise ValueError(f"{name}: amortizacao maior que o notional")
        if bd(ref, last) < 1:
            raise ValueError(f"{name}: ja venceu")
        if bd(ref, last) > max_days:
            raise ValueError(f"{name}: vencimento alem das curvas do dia ({max_days / 252:.0f} anos)")
        started = start < ref
        term = kind == "sofr" and tenor != "1D"
        acc = fix = None
        if started and term:
            if l.get("fixing") is None:
                raise ValueError(f"{name}: ja comecou; informe a taxa fixada do periodo corrente")
            fix = num(l["fixing"], f"{name}, taxa fixada", -0.1, 1)
        elif started and kind not in ("pre", "usd"):
            if l.get("accrued") is None:
                raise ValueError(f"{name}: ja comecou; informe o acumulado ate hoje")
            acc = num(l["accrued"], f"{name}, acumulado", -0.5, 10)
        out.append({"side": l["side"], "kind": kind, "rate": rate, "leverage": lev, "tenor": tenor, "start": start.isoformat(),
                    "accrued": acc, "fixing": fix, "flows": rows})
    return {"product": "swap", "side": 1, "notional": n, "fx": fx, "pair": pair, "legs": out, "level": None, "tenor": None,
            "maturity_days": max(bd(ref, dt.date.fromisoformat(l["flows"][-1][0])) for l in out)}


def text(name, t, ref, spot):
    """Uma swap ja conferida, no formato de read_swaps (swap.hpp)."""
    L = [f"swap {name}"]
    for l in t["legs"]:
        unit = 1 / (t["fx"] or spot) if l["kind"] in ("usd", "sofr") else 1.0
        start = dt.date.fromisoformat(l["start"])
        L.append(f"leg {l['side']} {l['kind']} {t['notional'] * unit!r} {'par' if l['rate'] is None else repr(l['rate'])} {l['leverage']!r} "
                 f"{l['tenor']} {1 + (l['accrued'] or 0)!r} {'-' if l['fixing'] is None else repr(l['fixing'])} {bd(ref, start)}")
        for d, am in l["flows"]:
            d = dt.date.fromisoformat(d)
            L.append(f"flow {bd(ref, d)} {am * unit!r} {(d - start).days / 360!r}")
            start = d
    return "\n".join(L) + "\n"
