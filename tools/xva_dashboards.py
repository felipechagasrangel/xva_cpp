"""Dashboards da carteira e do explain, lidos do banco (xva_db.py) ou direto da pasta de CSVs.

    py tools/xva_dashboards.py out/xva.db --serve --open     telas locais; buscam no banco so o que mostram
    py tools/xva_dashboards.py out/xva.db --last 22          dois HTMLs avulsos, para mandar ou arquivar
    py tools/xva_dashboards.py out/xva_store                 idem, sem banco

  carteira.html   XVAs e sensibilidades da carteira, e quem carrega cada numero
  explain.html    por que o numero mudou de D-1 para D, e o slippage do hedge

Opcoes: --last N (so as ultimas N datas), -o PASTA (saida dos HTMLs), --port, --betas ARQ.csv (aba Bolsa, ver bolsa.py). Lendo os CSVs, confere antes
que tudo fecha e para com erro se nao; no banco, essa conferencia ja foi feita na carga.
O servidor so le o banco e so escuta em 127.0.0.1. Uma carga nova aparece ao recarregar a pagina.
"""
import argparse
import json
import sys
import webbrowser
from collections import defaultdict
from contextlib import closing
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

import bolsa
import ftp
import vertices
import xva_http
from plot_xva import compose, fail, render
from xva_db import MARKET, VA, Db, Store, check_day, check_files, check_views, connect, levels, load_sens, market_levels

WEB = Path(__file__).parent / "web"
TENORS = ((0.5, "0–6m"), (1, "6–12m"), (2, "1–2a"), (3, "2–3a"), (4, "3–4a"), (5, "4–5a"), (1e9, ">5a"))
WINDOW = 65  # datas numa pagina ao vivo, se o endereco nao disser outra coisa


def sig(x, n=6):
    """Menos digitos no HTML; a conferencia usa o valor cheio."""
    return None if x is None else float(f"{x:.{n}g}")


def group(tenor):
    return next(i for i, (hi, _) in enumerate(TENORS) if tenor < hi - 1e-9)


def aggregate(sens, vols):
    """{netting set: {tipo|fator|grupo: [cva, dva, fva, colva, mva]}}. Vega dos fatores PCA: +1% relativo."""
    out = defaultdict(lambda: defaultdict(lambda: [0.0] * len(VA)))
    for (s, kind, f, b), (tenor, v) in sens.items():
        k, g = 1.0, b
        if kind in ("curve", "future"):
            g = group(tenor)
        elif kind == "curve_vol":
            k, g = vols[f, b] / 1e-4 * 0.01, 0
        elif kind in ("borrow", "lend"):
            kind = "funding"
        elif kind in ("col_rec", "col_post"):
            kind = "col_spread"
        t = out[s][f"{kind}|{'cp' if kind == 'credit' else f}|{g}"]
        for i in range(len(VA)):
            t[i] += k * v[i]
    return {s: {k: [sig(x) for x in v] for k, v in m.items()} for s, m in out.items()}


def market_summary(mv):
    """Variacao media por fator e faixa de prazo, para mostrar ao lado do explain."""
    acc = defaultdict(lambda: [0.0, 0])
    for r in mv:
        kind, g = r["kind"], 0
        if kind in ("curve", "future"):
            g = group(r["tenor"])
        elif kind == "curve_vol":  # variacao relativa da linha inteira
            base = r["previous"]
            if abs(base) < 1e-5:
                continue
            a = acc["vol", r["factor"], 0]
            a[0] += 100 * (r["current"] / base - 1)
            a[1] += 1
            continue
        elif kind not in ("spot", "spot_vol"):
            g = r["bucket"]
        a = acc[kind, r["factor"], g]
        a[0] += r["move"]
        a[1] += 1
    return [[k, f, g, sig(s / n, 4)] for (k, f, g), (s, n) in acc.items()]


def vols_of(st, d):
    return {(r["factor"], r["bucket"]): r["value"] for r in st.read("market", d, MARKET) if r["kind"] == "curve_vol"}


def frame(st):
    return {"dates": st.dates, "books": sorted({b for d in st.dates for b in st.parts[d]}), "tenors": [n for _, n in TENORS]}


def load_betas(path):
    """(betas, o que a pagina recebe). Sem arquivo ou com arquivo errado, a aba Bolsa diz o motivo e nao mostra numero."""
    if not path:
        return None, None
    try:
        betas = bolsa.read_betas(path)
    except bolsa.BetaError as e:
        return None, {"error": str(e)}
    return betas, bolsa.for_page(betas)


def index_history(st, b, betas):
    """{data: {netting set: {coluna de beta: [cva, dva, fva, colva, mva]}}}: queda de 1%, com os betas de hoje. None onde falta beta."""
    out = {}
    for d in st.dates:
        if b in st.parts[d]:
            agg, rating = aggregate(load_sens(st, d, b), vols_of(st, d)), {r["netting_set"]: r["rating"] for r in st.read("netting_sets", d, b)}
            x = {s: bolsa.exposure(agg.get(s, {}), r, betas) for s, r in rating.items()}
            out[d] = {s: {k: [sig(q) for q in v] for k, v in bolsa.fall(e["rows"], betas).items()} if "rows" in e else None for s, e in x.items()}
    return out


def details(st, d, b, sens=None, vols=None, betas=None, points=None):
    """A parte pesada de uma carteira num dia: {netting set: sensibilidades, exposicao e trades}."""
    sens = load_sens(st, d, b) if sens is None else sens
    agg = aggregate(sens, vols or vols_of(st, d))
    nodes = vertices.from_store(points or vertices.store_weights(d, market_levels(st, d)), sens)
    profile, pos = defaultdict(lambda: [[], [], [], []]), defaultdict(list)
    for r in st.read("exposure", d, b):
        for q, k in zip(profile[r["netting_set"]], ("t", "epe", "ene", "pfe")):
            q.append(sig(r[k], 5))
    for r in st.read("positions", d, b):
        pos[r["netting_set"]].append([r["trade_id"], r["product"], r["notional"], sig(r["maturity"], 4)])
    flows, prof, stress = defaultdict(list), defaultdict(list), defaultdict(dict)
    for r in st.read("cashflows", d, b):
        flows[r["netting_set"]].append([r["trade_id"], r["indexer"], r["pay_date"], *(sig(r[k], 9) for k in ("projected", "pv", "amort"))])
    for r in st.read("xva_profile", d, b):
        prof[r["netting_set"]].append([sig(r["t0"]), sig(r["t1"]), *(sig(r[m], 8) for m in VA)])
    for r in st.read("stress", d, b):
        stress[r["netting_set"]][r["scenario"]] = [sig(r[k], 9) for k in ("mtm", *VA)]
    jumps = defaultdict(list)
    for r in st.read("default_jumps", d, b):
        jumps[r["netting_set"]].append([r["jump"], sig(r["cva"], 9), sig(r["loss"], 9), r["official"]])
    fund, curve = defaultdict(list), ftp.today(st, d)
    for r in st.read("funding_profile", d, b):
        fund[r["netting_set"]].append([sig(r["t0"]), sig(r["need"], 9), sig(r["excess"], 9)])
    rating = {r["netting_set"]: r["rating"] for r in st.read("netting_sets", d, b)}
    usd = next((r["value"] for r in st.read("market", d, MARKET) if (r["kind"], r["factor"]) == ("spot", "USDBRL")), None) if betas else None
    run = st.read("runs", d, b)[0]
    limit = {r["netting_set"]: r["pfe_limit"] for r in st.read("limits", d, b)}
    return {s: {"sens": {**agg.get(s, {}), **{k: [sig(x) for x in v] for k, v in nodes.get(s, {}).items()}}, "exp": profile[s], "trades": pos[s], "flows": flows[s], "prof": prof[s], "stress": stress[s], "jumps": sorted(jumps[s]),
                "fund": fund[s], "ftp": curve,
                "limit": limit.get(s), "q": run["pfe_quantile"], "vols": [run["va_vols"], run["pfe_vols"]],
                **({"idx": bolsa.exposure(agg.get(s, {}), rating[s], betas), "usd": usd} if betas else {})} for s in rating}


def summary(st, d, b, now):
    cap = {r["netting_set"]: [r["method"], r["why"], *(sig(r[k], 9) for k in ("ead", "k_ccr", "k_cva", "ccr", "cva", "cva_alone"))] for r in st.read("capital", d, b)}
    return [{"id": r["netting_set"], "rating": r["rating"], "cds": sig(r["cds_bp"], 5), "mtm": sig(r["mtm"], 9),
             "csa": [r["threshold"], r["mta"], r["mpor_days"]] if r["csa"] else None,
             "cap": cap.get(r["netting_set"]), "v": {m: sig(x, 9) for m, x in now[r["netting_set"]].items()}} for r in st.read("netting_sets", d, b)]


FILES = ("standard_prev", "market", "pd", "pos", "standard", "hedge_dv01", "hedge_spot", "hedge_vega", "hedge_funding", "theta")


def explain_day(st, d, b, prev, now, ex, own):
    steps = defaultdict(dict)
    for r in ex:
        steps[r["netting_set"], r["step"], r["effect"], r["factor"]][r["measure"]] = r
    cred = defaultdict(lambda: [0.0, 0])
    for r in own:
        cred[r["netting_set"], r["effect"]][0] += r["move"]
        cred[r["netting_set"], r["effect"]][1] += 1
    pick = lambda q, k: [sig(q[m][k], 8) if m in q else None for m in VA]  # sem linha: rodada anterior ao MVA
    files = st.read("explain_files", d, b)
    first = {(r["netting_set"], r["measure"]): r["standard_prev"] for r in files}  # D-1 gravado antes do MVA: vale o que o explain de D refez
    return {"prev": {s: [sig(v.get(m, first.get((s, m))), 9) for m in VA] for s, v in prev.items()},
            "now": {s: [sig(v.get(m), 9) for m in VA] for s, v in now.items()},
            "rows": [[s, e, f, pick(q, "actual")] + ([pick(q, "predicted"), pick(q, "convexity")] if q["cva"]["predicted"] is not None else [])
                     for (s, _, e, f), q in steps.items()],
            "files": [[r["netting_set"], r["measure"], *(None if r[c] is None else sig(r[c], 9) for c in FILES)] for r in files],
            "events": [[r["netting_set"], r["type"], r["detail"]] for r in st.read("events", d, b)],
            "credit": [[s, e, sig(x / n, 4)] for (s, e), (x, n) in cred.items()]}


def build_portfolio(st, full=True, betas=None):
    """`full` = False: sem a parte pesada, que a pagina ao vivo pede por data e carteira."""
    data, (betas, page) = {}, load_betas(betas)
    for d in st.dates:
        vols, data[d] = vols_of(st, d) if full else None, {}
        points = vertices.store_weights(d, market_levels(st, d)) if full else None
        for b in st.parts[d]:
            data[d][b] = summary(st, d, b, levels(st, d, b))
            if full:
                extra = details(st, d, b, vols=vols, betas=betas, points=points)
                for s in data[d][b]:
                    s.update(extra[s["id"]])
    return {**frame(st), "betas": page, "data": data}


def build_explain(st, check):
    out, old_l, old_s, old_m, old_date, worst, checked = {}, {}, {}, {}, None, 0.0, 0
    for d in st.dates:
        shared = st.read("moves", d, MARKET)
        new_m = market_levels(st, d) if check else {}
        out[d], new_l, new_s = {"market": market_summary(shared), "books": {}}, {}, {}
        for b in st.parts[d]:
            now = new_l[b] = levels(st, d, b)
            if check:
                check_views(st, d, b)
                new_s[b] = load_sens(st, d, b)
            prev = st.read("runs", d, b)[0]["previous_date"]
            if not prev or prev not in st.dates:
                continue  # primeira data lida
            if prev != old_date or b not in old_l:
                fail(f"{d}/{b}: explain contra {prev}, mas a data anterior no armazenamento e {old_date}")
            ex, own = st.read("explain", d, b), st.read("moves", d, b)
            if check:
                worst = max(worst, check_day(d, b, old_l[b], now, old_s[b], shared + own, ex))
                if files := st.read("explain_files", d, b):
                    check_files(d, b, old_l[b], now, old_s[b], old_m, new_m, files, ex, shared, st.read("runs", d, b)[0]["schema"])
                checked += 1
            out[d]["books"][b] = explain_day(st, d, b, old_l[b], now, ex, own)
        old_l, old_s, old_m, old_date = new_l, new_s, new_m, d
    if check:
        print(f"conferido: {checked} explains fecham; previsto refeito pelo armazenamento, maior diferenca {worst:.0e}")
    return {**frame(st), "data": out}


# ---- servidor -----------------------------------------------------------------------
def handler(db, betas=None):
    class Handler(xva_http.Handler):
        def do_GET(self):
            if not self.local():
                return self.send(403, {"error": "host recusado"})  # outro site apontando para este endereco
            url = urlsplit(self.path)
            q = {k: v[0] for k, v in parse_qs(url.query).items()}
            try:
                if url.path == "/":
                    return self.send(302, "", extra=(("Location", "/explain.html"),))
                if url.path in ("/carteira.html", "/explain.html"):
                    last = q.get("last", str(WINDOW))
                    if not (last.isascii() and last.isdigit() and len(last) < 6):
                        return self.send(400, {"error": "last: numero de datas (0 = todas)"})
                    last = int(last)
                    with closing(connect(db)) as con:
                        if url.path == "/carteira.html":
                            data = build_portfolio(Db(con, last), full=False, betas=betas)
                        else:
                            data = build_explain(Db(con, last and last + 1), check=False)  # mais uma: o D-1 da primeira
                    return self.page(compose(WEB / url.path[1:], {**data, "live": True, "last": last}))
                if url.path == "/api/details":
                    with closing(connect(db)) as con:
                        st = Db(con)
                        d, b = q.get("date"), q.get("book")
                        if b not in st.parts.get(d, ()):
                            return self.send(404, {"error": "sem rodada para essa data e carteira"})
                        return self.send(200, details(st, d, b, betas=load_betas(betas)[0]))
                if url.path == "/api/bolsa":
                    read, page = load_betas(betas)
                    last = q.get("last", "0")
                    if not read or not (last.isascii() and last.isdigit() and len(last) < 6):
                        return self.send(400, {"error": (page or {}).get("error", "sem arquivo de betas, ou last invalido")})
                    with closing(connect(db)) as con:
                        st = Db(con, int(last))
                        if not any(q.get("book") in x for x in st.parts.values()):
                            return self.send(404, {"error": "carteira inexistente"})
                        return self.send(200, index_history(st, q["book"], read))
                self.send(404, {"error": "endereco inexistente"})
            except SystemExit as e:  # fail(): banco ausente, de outra versao ou ocupado
                self.send(503, {"error": str(e)})

    return Handler


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("source", help="banco .db ou pasta de CSVs")
    p.add_argument("-o", "--output", help="pasta de saida dos HTMLs")
    p.add_argument("--last", type=int, default=0, help="so as ultimas N datas")
    p.add_argument("--serve", action="store_true", help="serve as telas ao vivo (pede o banco)")
    p.add_argument("--betas", help="CSV de betas contra IBOV e S&P (bolsa.py), para a aba Bolsa. Exemplo inventado: data/betas_ilustrativo.csv")
    p.add_argument("--port", type=int, default=8750)
    p.add_argument("--open", action="store_true", help="abre no navegador")
    a = p.parse_args()
    src = Path(a.source)
    if a.last < 0:
        fail("--last: numero de datas (0 = todas)")
    if a.serve:
        if src.is_dir():
            fail("--serve le o banco: rode antes xva_db.py load")
        connect(src).close()
        server = xva_http.serve(a.port, handler(src, a.betas))
        url = f"http://127.0.0.1:{server.server_port}/explain.html" + (f"?last={a.last}" if a.last else "")
        print(f"{url}\nCtrl+C para parar", flush=True)
        if a.open:
            webbrowser.open(url)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        return
    out = Path(a.output) if a.output else src.resolve().parent
    if src.is_dir():
        st = Store(src, a.last)
        explain, portfolio = build_explain(st, check=True), build_portfolio(st, betas=a.betas)
    else:
        with closing(connect(src)) as con:
            st = Db(con, a.last)
            explain, portfolio = build_explain(st, check=False), build_portfolio(st, betas=a.betas)
    pages = [render(WEB / "carteira.html", portfolio, out / "carteira.html"), render(WEB / "explain.html", explain, out / "explain.html")]
    if a.open:
        for page in pages:
            webbrowser.open(page.resolve().as_uri())


if __name__ == "__main__":
    sys.exit(main())
