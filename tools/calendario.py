"""Dias uteis BUS/252 (feriados nacionais) e cronogramas. So biblioteca padrao."""
import bisect
import calendar
import datetime as dt


def easter(y):
    a, (b, c) = y % 19, divmod(y, 100)
    (d, e), g = divmod(b, 4), (b - (b + 8) // 25 + 1) // 3
    h = (19 * a + b - d - g + 15) % 30
    i, k = divmod(c, 4)
    l = (32 + 2 * e + 2 * i - h - k) % 7
    q = h + l - 7 * ((a + 11 * h + 22 * l) // 451) + 114
    return dt.date(y, q // 31, q % 31 + 1)


HOLIDAYS = set()
for _y in range(2015, 2080):
    HOLIDAYS |= {dt.date(_y, m, d) for m, d in ((1, 1), (4, 21), (5, 1), (9, 7), (10, 12), (11, 2), (11, 15), (12, 25))}
    HOLIDAYS |= {easter(_y) + dt.timedelta(k) for k in (-48, -47, -2, 60)}
    if _y >= 2024:
        HOLIDAYS.add(dt.date(_y, 11, 20))
_DAYS = [d for d in range(dt.date(2015, 1, 1).toordinal(), dt.date(2080, 1, 1).toordinal())
         if (d - 1) % 7 < 5 and dt.date.fromordinal(d) not in HOLIDAYS]
FIRST, LAST = dt.date(2015, 1, 1), dt.date(2079, 12, 31)


def is_bd(d):
    return d.weekday() < 5 and d not in HOLIDAYS


def adjust(d):
    """o proprio dia, ou o proximo dia util"""
    while not is_bd(d):
        d += dt.timedelta(1)
    return d


def bd(a, b):
    """dias uteis em [a, b); negativo se b < a"""
    if min(a, b) < FIRST or max(a, b) > LAST:
        raise ValueError(f"data fora do calendario ({FIRST.year} a {LAST.year})")
    return bisect.bisect_left(_DAYS, b.toordinal()) - bisect.bisect_left(_DAYS, a.toordinal())


def add_bd(d, n):
    """o n-esimo dia util depois de d (n >= 0)"""
    return dt.date.fromordinal(_DAYS[bisect.bisect_left(_DAYS, d.toordinal()) + n])


def add_months(d, n):
    m = d.year * 12 + d.month - 1 + n
    y, m = m // 12, m % 12 + 1
    return dt.date(y, m, min(d.day, calendar.monthrange(y, m)[1]))


def schedule(start, end, months):
    """Datas de pagamento, do fim para tras: se sobrar um periodo quebrado, e o primeiro."""
    if end <= start:
        raise ValueError("o vencimento precisa ser depois do inicio")
    if months == 0:  # tudo no fim
        return [adjust(end)]
    out, k = [], 0
    while (d := add_months(end, -k * months)) > start:
        a = adjust(d)
        if bd(start, a) < 5 and out:  # sobra de poucos dias: junta no periodo seguinte
            break
        out.append(a)
        k += 1
    return out[::-1]


def amortization(kind, notional, start, dates, grace=0):
    """bullet, ou SAC (parcelas iguais) depois de `grace` meses de carencia. Centavos vao na ultima."""
    if kind == "bullet":
        return [0.0] * (len(dates) - 1) + [notional]
    if kind != "sac":
        raise ValueError("amortizacao: bullet ou sac")
    first = adjust(add_months(start, grace))  # as datas ja estao em dias uteis
    live = [d > first for d in dates]
    if not any(live):
        raise ValueError("a carencia passa do vencimento")
    part = round(notional / sum(live), 2)
    out = [part if x else 0.0 for x in live]
    out[-1] = round(notional - sum(out[:-1]), 2)
    return out
