"""Pasta da carteira: contas independentes, relacoes entre produtos, validador, comparador, adapter de exemplo e lote.
  py tests/test_carteira.py calcular_carteira.exe comparar_referencia.exe PASTA_DE_TRABALHO"""
import csv
import datetime as dt
import math
import os
import shutil
import subprocess
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path[:0] = [os.path.join(ROOT, "tools"), os.path.join(ROOT, "tools", "integracao")]
from calendario import add_bd, adjust, bd, is_bd  # noqa: E402
import formato  # noqa: E402

CALC, COMP, WORK = (os.path.abspath(p) for p in sys.argv[1:4])
EXAMPLE = os.path.join(ROOT, "data", "carteira_exemplo")
checks = failures = 0


def check(name, ok, detail=""):
    global checks, failures
    checks += 1
    failures += not ok
    if not ok:
        print(f"FALHOU {name}  {detail}")


def read(path):
    with open(path, encoding="utf-8") as f:
        return list(csv.DictReader(x for x in f if not x.startswith("#")))


def run(*args):
    p = subprocess.run(list(args), capture_output=True, text=True, encoding="utf-8", errors="replace")
    return p.returncode, p.stdout + p.stderr


def fresh(name, src=EXAMPLE):
    to = os.path.join(WORK, name)
    if os.path.exists(to):
        shutil.rmtree(to)
    if src:
        shutil.copytree(src, to)
    else:
        os.makedirs(to)
    return to


def values(folder, level):
    return {(r["id"], r["medida"]): float(r["valor"]) for r in read(os.path.join(folder, "resultado.csv")) if r["nivel"] == level}


# ---- o mercado relido e reapreçado sem o motor -------------------------------------
class Market:
    def __init__(self, folder):
        self.f = folder
        self.today = dt.date.fromisoformat(next(r["valor"] for r in read(f"{folder}/rodada.csv") if r["item"] == "data"))
        self.points = {}
        for r in read(f"{folder}/curvas.csv"):
            self.points.setdefault(r["curva"], [(0, 0.0)]).append((bd(self.today, dt.date.fromisoformat(r["data"])), math.log(float(r["desconto"]))))
        self.spot = {r["ativo"]: float(r["spot"]) for r in read(f"{folder}/ativos.csv")}
        self.curve = {r["ativo"]: r["curva"] for r in read(f"{folder}/ativos.csv")}
        self.fixed = {(r["ativo"], dt.date.fromisoformat(r["data"])): float(r["valor"]) for r in read(f"{folder}/fixings.csv")}
        eur = [(float(r["chave"]), float(r["valor"])) for r in read(f"{folder}/moedas.csv") if r["item"] == "forward"]
        self.eur = [(0.0, next(float(r["valor"]) for r in read(f"{folder}/moedas.csv") if r["item"] == "spot"))] + eur
        oil = read(f"{folder}/commodities.csv")
        self.oil = [(0.0, next(float(r["valor"]) for r in oil if r["item"] == "spot_usd"))] + [(float(r["chave"]), float(r["valor"])) for r in oil if r["item"] == "future"]

    @staticmethod
    def line(p, x):
        k = 1
        while k + 1 < len(p) and x > p[k][0]:
            k += 1
        (a, u), (b, v) = p[k - 1], p[k]
        return u + (v - u) * (x - a) / (b - a)

    def P(self, curve, day):
        n = bd(self.today, day)
        return math.exp(self.line(self.points[curve], n)) if n > 0 else 1.0

    def survival(self, rating, t):
        p = [(0.0, 0.0)] + [(float(r["anos"]), math.log(1 - float(r["pd"]))) for r in read(f"{self.f}/credito.csv") if r["rating"] == rating]
        return math.exp(self.line(p, t))

    def mva(self, ns, end):
        """MVA somado dia a dia, sem o motor: margem x (captacao - remuneracao) x desconto x as duas sobrevivencias"""
        rating = next(r["rating"] for r in read(f"{self.f}/netting_sets.csv") if r["netting_set"] == ns)
        steps = [(bd(self.today, dt.date.fromisoformat(r["data"])), float(r["margem_postada"]), r["moeda"], 1e-4 * float(r["remuneracao_bp"])) for r in read(f"{self.f}/margem_inicial.csv") if r["netting_set"] == ns]
        fund = [(float(r["ate_anos"] or 1e9), 1e-4 * float(r["spread_bp"])) for r in read(f"{self.f}/funding.csv") if r["curva"] == "captacao"]
        out, day = 0.0, self.today
        for n in range(end):
            _, im, ccy, paid = [s for s in steps if s[0] <= n][-1]
            D = self.P("DI", day) if ccy == "BRL" else self.spot[ccy + "BRL"] * self.P(ccy, day)
            t = n / 252
            out += im * (next(s for T, s in fund if t < T) - paid) * D * self.survival(rating, t) * self.survival("PROPRIO", t) / 252
            day = add_bd(day, 1)
        return out

    def quoted(self, p, day):  # termo cotado: ln F em linha reta
        return math.exp(self.line([(t, math.log(v)) for t, v in p], bd(self.today, day) / 252.0))

    def forward(self, asset, day):
        if day <= self.today:
            return self.fixed[asset, day]
        if asset == "EURBRL":
            return self.quoted(self.eur, day)
        return self.spot[asset] * self.P(self.curve[asset], day) / self.P("DI", day)

    def leg(self, r, flows, pair):
        """valor de uma perna, sem convexidade (nas datas certas ela e zero; no IPCA com reset, desprezivel)"""
        kind, N, rate = r["tipo"], float(r["notional"]), float(r["taxa"] or 0)
        S = first = adjust(dt.date.fromisoformat(r["inicio"]))
        acc, total = float(r["acumulado"] or 1), 0.0
        for f in flows:
            E, am = adjust(dt.date.fromisoformat(f["data"])), float(f["amortizacao"])
            if E > self.today:
                tau, alpha, D, live = bd(S, E) / 252.0, (E - S).days / 360.0, self.P("DI", E), S >= self.today
                if kind == "pre":
                    total += (N * ((1 + rate) ** tau - 1) + am) * D
                elif kind == "cdi":
                    g = (1 + rate) ** tau
                    total += N * g * (self.P("DI", S) if live else acc) + (am - N) * D
                elif kind == "ipca":
                    total += (N * ((1 + rate) ** tau - 1) + am) * acc * self.P("DAP", E)
                elif kind == "ipca_reset":
                    total += N * (1 + rate) ** tau * (self.P("DI", S) * self.P("DAP", E) / self.P("DAP", S) if live else acc * self.P("DAP", E)) + (am - N) * D
                else:
                    X = self.spot["USDBRL"] * self.P("USD", E) if pair == "USDBRL" else self.forward(pair, E) * D
                    if kind == "usd":
                        total += (N * rate * alpha + am) * X
                    else:
                        if live:
                            R = self.P("SOFR", S) / self.P("SOFR", E)
                        elif r["tenor"] == "1D":
                            R = acc / self.P("SOFR", E)
                        else:
                            R = 1 + float(r["fixing"]) * alpha
                        total += (N * (R - 1 + rate * alpha) + am) * X
            N -= am
            S = E
        return total if r["lado"] == "recebe" else -total


def linear_mtm(folder):
    """MtM de tudo o que tem formula sem vol: {(nivel, id): valor}"""
    m, out = Market(folder), {}
    trades = {r["trade"]: r for r in read(f"{folder}/trades.csv")}
    flows = {}
    for r in read(f"{folder}/fluxos.csv"):
        flows.setdefault((r["trade"], r["perna"]), []).append(r)
    total = {}
    for r in read(f"{folder}/pernas.csv"):
        t = r["trade"]
        if r["tipo"].startswith(("cap", "floor")) or float(r["percentual_cdi"] or 1) != 1:
            total[t] = None
            continue
        v = out["perna", f"{t}/{r['perna']}"] = m.leg(r, flows[t, r["perna"]], trades[t]["ativo"] or "USDBRL")
        if total.get(t, 0) is not None:
            total[t] = total.get(t, 0) + v
    out.update({("trade", t): v for t, v in total.items() if v is not None})
    for t, r in trades.items():
        if r["produto"] not in ("ndf", "ndf_media") or t == "X001":  # X001 acaba com o cliente
            continue
        day = lambda c: adjust(dt.date.fromisoformat(r[c]))
        q, K, pay, a = (1 if r["lado"] == "compra" else -1) * float(r["quantidade"]), float(r["strike"]), day("vencimento"), r["ativo"]
        dates = [day("fixing")] if r["produto"] == "ndf" else [d for d in (day("media_inicio") + dt.timedelta(i) for i in range((day("media_fim") - day("media_inicio")).days + 1)) if is_bd(d)]
        if a == "BRENT":
            usd = [m.fixed[a, d] if d <= m.today else m.quoted(m.oil, d) for d in dates]
            fx = [m.forward("USDBRL", d) for d in dates]
            A = sum((c - (K if r["liquidacao"] == "dolar" else 0)) * x for c, x in zip(usd, fx)) / len(dates) - (K if r["liquidacao"] == "reais" else 0)
        else:
            A = sum(m.forward(a, d) for d in dates) / len(dates) - K
        out["trade", t] = q * A * m.P("DI", pay)
    return out


def test_independent():
    out = fresh("exemplo_mtm", None)
    code, text = run(CALC, EXAMPLE, "--so-mtm", "--saida", out)
    check("exemplo sem erros nem avisos", code == 0 and "0 erros, 0 avisos" in text, text)
    ours = {(r["nivel"], r["id"]): r for r in read(f"{out}/resultado.csv")}
    ref = linear_mtm(EXAMPLE)
    check("contas independentes: pernas e trades", len(ref) >= 22, str(len(ref)))
    for k, v in ref.items():
        gap = 1e4 * abs(float(ours[k]["valor"]) - v) / float(ours[k]["notional_brl"])
        check(f"MtM independente {k}", gap < (3.0 if "ipca_reset" in ours[k]["grupo"] or k[1] == "S006" else 0.3), f"{gap:.3f} bp do notional")


def table(folder, name):
    with open(f"{folder}/{name}", encoding="utf-8") as f:
        return [x for x in f if not x.startswith("#")]


def one_trade(folder, rows):
    """so estes trades, nas colunas de trades.csv, sem swaps nem o resto"""
    cols = formato.TRADE_COLUMNS
    with open(f"{folder}/trades.csv", "w", encoding="utf-8") as f:
        f.write(",".join(cols) + "\n" + "".join(",".join(str(r.get(c, "")) for c in cols) + "\n" for r in rows))
    for n in ("extinguishers.csv", "medias.csv", "pernas.csv", "fluxos.csv"):
        if os.path.exists(f"{folder}/{n}"):
            os.remove(f"{folder}/{n}")


def test_parity():
    """o que muda de um produto para outro precisa fechar com o NDF e com a europeia"""
    folder = fresh("paridade")
    fx = dict(netting_set="C1-NS1", lado="compra", ativo="USDBRL", quantidade=1000000, fixing="2027-12-21", vencimento="2027-12-23")
    oil = dict(fx, ativo="BRENT", quantidade=20000)
    avg = dict(media_inicio="2027-09-01", media_fim="2027-10-29", fixing="")
    rows = []

    def put(i, product, base=fx, **k):
        rows.append(dict(base, trade=i, produto=product, **k))

    for p in ("ndf", "call", "put"):
        put(p, p, strike=5.8)
        rows.append(dict(fx, trade=p + "_eur", produto=p, ativo="EURBRL", strike=6.9))
        rows.append(dict(fx, trade=p + "_media", produto=p + "_media", strike=5.7, **{**avg}))
        rows.append(dict(fx, trade=p + "_flut", produto=p + "_media_flutuante", media_inicio="2027-09-01", media_fim="2027-10-29"))
        for how, K, more in (("reais", 430, {}), ("dolar", 76, {}), ("fixo", 76, {"cambio_fixo": 5.4})):
            rows.append(dict(oil, trade=f"{p}_{how}", produto=p, strike=K, liquidacao=how, **more))
            for ptax in ("diaria", "final") if how != "fixo" else ("",):
                rows.append(dict(oil, trade=f"{p}_media_{how}_{ptax}", produto=p + "_media", strike=K, liquidacao=how, ptax=ptax, **more, **avg))
    rows.append(dict(fx, trade="call2", produto="call", strike=6.3)), rows.append(dict(fx, trade="put2", produto="put", strike=6.3))
    for p in ("collar", "call_spread", "put_spread"):
        rows.append(dict(fx, trade=p, produto=p, strike=5.8, strike2=6.3))
    for w, H, side, K in (("call", 6.6, "alta", 5.8), ("put", 4.9, "baixa", 5.8), ("call", 5.0, "baixa", 5.8), ("put", 6.5, "alta", 5.8)):
        for x in ("in", "out"):
            rows.append(dict(fx, trade=f"{w}_{x}_{side}", produto=f"{w}_knock_{x}", strike=K, barreira=H, barreira_tipo=side, observacao="diaria"))
    rows.append(dict(fx, trade="tocou_in", produto="call_knock_in", strike=5.8, barreira=6.6, barreira_tipo="alta", observacao="diaria", tocou="sim"))
    rows.append(dict(fx, trade="tocou_out", produto="call_knock_out", strike=5.8, barreira=6.6, barreira_tipo="alta", observacao="diaria", tocou="sim"))
    for w in ("call", "put"):
        rows.append(dict(fx, trade=f"am_{w}", produto=f"{w}_americana", strike=5.8)), rows.append(dict(fx, trade=f"lb_{w}", produto=f"{w}_lookback", strike=5.8, observacao="diaria"))
        rows.append(dict(fx, trade=f"dig_{w}", produto=f"digital_{w}", strike=5.8))
    rows.append(dict(fx, trade="vende", produto="call", strike=5.8, lado="venda"))
    for r in rows:
        r.setdefault("strike", "")
    one_trade(folder, rows)
    code, text = run(CALC, folder, "--so-mtm", "--saida", folder + "/out")
    check("paridade: carteira aceita", code == 0, text[:2000])
    if code:
        return
    v = {k[0]: x for k, x in values(folder + "/out", "trade").items()}
    near = lambda a, b, e: abs(a - b) < e
    pairs = [s for s in ["", "_eur", "_media", "_flut"] + ["_" + h for h in ("reais", "dolar", "fixo")] + ["_media_" + h for h in ("reais_diaria", "reais_final", "dolar_diaria", "dolar_final", "fixo_")]]
    for s in pairs:
        check(f"call - put = ndf ({s or 'dolar'})", near(v["call" + s] - v["put" + s], v["ndf" + s], 60), f"{v['call' + s] - v['put' + s]:.2f} {v['ndf' + s]:.2f}")
    check("collar = call do strike2 - put do strike", near(v["collar"], v["call2"] - v["put"], 1))
    check("call spread = call - call2", near(v["call_spread"], v["call"] - v["call2"], 1))
    check("put spread = put2 - put", near(v["put_spread"], v["put2"] - v["put"], 1))
    for w, side in (("call", "alta"), ("put", "baixa"), ("call", "baixa"), ("put", "alta")):
        check(f"knock-in + knock-out = europeia ({w}, {side})", near(v[f"{w}_in_{side}"] + v[f"{w}_out_{side}"], v[w], 60), f"{v[f'{w}_in_{side}'] + v[f'{w}_out_{side}']:.2f} {v[w]:.2f}")
        check(f"knock-in e knock-out entre zero e a europeia ({w}, {side})", 0 < v[f"{w}_in_{side}"] < v[w] and 0 < v[f"{w}_out_{side}"] < v[w])
    check("barreira ja tocada", near(v["tocou_in"], v["call"], 60) and near(v["tocou_out"], 0, 1e-6))
    for w in ("call", "put"):
        check(f"europeia <= americana <= lookback ({w})", v[w] - 1 <= v["am_" + w] <= v["lb_" + w], f"{v[w]:.0f} {v['am_' + w]:.0f} {v['lb_' + w]:.0f}")
    D = Market(EXAMPLE).P("DI", dt.date(2027, 12, 23))
    check("digital call + digital put = desconto", near(v["dig_call"] + v["dig_put"], 1e6 * D, 60), f"{v['dig_call'] + v['dig_put']:.2f} {1e6 * D:.2f}")
    check("venda = - compra", near(v["vende"], -v["call"], 1e-6))


# ---- validador ---------------------------------------------------------------------
def edit(folder, file, where, column, value):
    """troca uma celula: a primeira linha em que where(linha) vale. Devolve o numero dela no arquivo"""
    path = f"{folder}/{file}"
    lines = open(path, encoding="utf-8").read().split("\n")
    head = next(i for i, x in enumerate(lines) if x and x[0] != "#")
    cols = lines[head].split(",")
    for i in range(head + 1, len(lines)):
        if lines[i] and where(dict(zip(cols, lines[i].split(",")))):
            c = lines[i].split(",")
            c[cols.index(column)] = value
            lines[i] = ",".join(c)
            open(path, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
            return i + 1
    raise AssertionError((file, column))


def test_validator():
    t = lambda i: (lambda r: r["trade"] == i)
    first = lambda r: True
    leg = lambda i, p: (lambda r: r["trade"] == i and r["perna"] == p)
    cases = [  # arquivo, linha, coluna, valor errado, o que a mensagem precisa dizer
        ("rodada.csv", lambda r: r["item"] == "data", "valor", "23/12/2026", "AAAA-MM-DD"),
        ("rodada.csv", lambda r: r["item"] == "data", "valor", "2026-12-25", "nao e dia util"),
        ("curvas.csv", first, "desconto", "13.2", "fator de desconto"),
        ("curvas.csv", first, "desconto", "0.72", "fator de desconto"),
        ("curvas.csv", first, "data", "2026-11-30", "antes da data"),
        ("ativos.csv", first, "spot", "5.4x", "numero invalido"),
        ("ativos.csv", first, "curva", "DOLAR", "nao esta em curvas.csv"),
        ("ativos.csv", lambda r: r["ativo"] == "IPCA", "spot", "7123.4", "IPCA de hoje e 1"),
        ("vols_curvas.csv", first, "vol", "0.9", "vol normal"),
        ("vols_ativos.csv", first, "vol", "15.5", "0.15"),
        ("vols_ativos.csv", lambda r: r["meses"] == "36", "vol", "0.05", "media ate o prazo"),
        ("correlacoes.csv", first, "correlacao", "55", "0.3"),
        ("correlacoes.csv", first, "a", "DI", "DI#0"),
        ("correlacoes.csv", lambda r: r["a"] == "DI#0" and r["b"] == "USDBRL", "correlacao", "-0.99", "positiva definida"),
        ("credito.csv", first, "pd", "2.5", "0.02"),
        ("credito.csv", lambda r: r["rating"] == "BBB" and r["anos"] == "10", "pd", "0.001", "acumulada"),
        ("funding.csv", first, "spread_bp", "0.008", "AVISO"),
        ("netting_sets.csv", first, "lgd", "60", "0.6"),
        ("netting_sets.csv", first, "rating", "ZZZ", "credito.csv"),
        ("netting_sets.csv", lambda r: r["csa"] == "sim", "mpor_dias", "", "mpor_dias"),
        ("netting_sets.csv", lambda r: r["csa"] == "sim", "frequencia_margem", "", "frequencia_margem"),
        ("netting_sets.csv", lambda r: r["csa"] == "sim", "frequencia_margem", "5", "diaria, semanal, quinzenal ou mensal"),
        ("netting_sets.csv", lambda r: r["csa"] == "nao", "frequencia_margem", "diaria", "csa = nao"),
        ("netting_sets.csv", lambda r: r["csa"] == "nao", "mta_nosso", "100", "csa = nao"),
        ("trades.csv", t("N001"), "netting_set", "XX", "netting_sets.csv"),
        ("trades.csv", t("N001"), "produto", "ndf_usd", "nao existe"),
        ("trades.csv", t("N001"), "lado", "C", "compra, venda"),
        ("trades.csv", t("N001"), "strike", "", "strike"),
        ("trades.csv", t("N001"), "strike", "585", "longe do preco"),
        ("trades.csv", t("N001"), "strike2", "6", "nao usa a coluna"),
        ("trades.csv", t("N001"), "quantidade", "-2000000", "maior que zero"),
        ("trades.csv", t("N001"), "vencimento", "2035-12-21", "termina em"),
        ("trades.csv", t("N001"), "vencimento", "2027-12-25", "virou 2027-12-27"),
        ("trades.csv", t("N001"), "fixing", "2028-01-10", "depois do vencimento"),
        ("trades.csv", t("N002"), "trade", "N001", "trade repetido"),
        ("trades.csv", t("N003"), "fixing", "2026-10-01", "fixings.csv"),
        ("trades.csv", t("O004"), "strike2", "5.0", "maior que strike"),
        ("trades.csv", t("B001"), "barreira_tipo", "baixa", "ja passou da barreira"),
        ("trades.csv", t("K003"), "cambio_fixo", "", "cambio_fixo"),
        ("trades.csv", t("K004"), "ptax", "", "ptax"),
        ("trades.csv", t("D001"), "strike", "180", "0.02"),
        ("trades.csv", t("D001"), "ativo", "EMISSOR_Z", "cds.csv"),
        ("margem_inicial.csv", lambda r: r["data"] == "2027-12-23", "netting_set", "XX", "nao esta em netting_sets.csv"),
        ("margem_inicial.csv", lambda r: r["data"] == "2027-06-23", "data", "2026-12-23", "repetida ou fora de ordem"),
        ("margem_inicial.csv", lambda r: r["data"] == "2027-06-23", "data", "2028-06-23", "repetida ou fora de ordem"),
        ("margem_inicial.csv", lambda r: r["data"] == "2027-12-23", "data", "2045-12-20", "depois do ultimo vencimento"),
        ("margem_inicial.csv", first, "data", "2026-12-28", "precisa ser a data da rodada"),
        ("margem_inicial.csv", first, "margem_postada", "-1", ">= 0"),
        ("margem_inicial.csv", first, "margem_postada", "", "margem_postada"),
        ("margem_inicial.csv", first, "remuneracao_bp", "", "remuneracao_bp"),
        ("margem_inicial.csv", first, "remuneracao_bp", "0.002", "AVISO"),
        ("margem_inicial.csv", first, "moeda", "BRL", "mais de uma moeda"),
        ("margem_inicial.csv", first, "moeda", "", "moeda"),
        ("margem_inicial.csv", lambda r: r["netting_set"] == "C2-NS1" and r["data"] == "2026-12-23", "moeda", "USD", "mais de uma moeda"),
        ("medias.csv", first, "peso", "0.5", "somar 1"),
        ("extinguishers.csv", first, "referencia", "ZZZ", "rating de credito.csv"),
        ("pernas.csv", leg("S001", "1"), "taxa", "13.7", "0.13"),
        ("pernas.csv", leg("S001", "1"), "notional", "60000000", "amortizacoes somam"),
        ("pernas.csv", leg("S001", "1"), "lado", "paga", "uma que paga"),
        ("pernas.csv", leg("S002", "1"), "acumulado", "", "acumulado"),
        ("pernas.csv", leg("S002", "1"), "acumulado", "4.6", "AVISO"),
        ("pernas.csv", leg("S002", "1"), "percentual_cdi", "110", "1.10"),
        ("pernas.csv", leg("S005", "1"), "fixing", "", "pede o fixing"),
        ("pernas.csv", leg("S005", "1"), "tenor", "6M", "tenor"),
        ("fluxos.csv", leg("S001", "1"), "data", "2026-12-01", "nao vem depois"),
        ("fluxos.csv", leg("S001", "1"), "perna", "9", "nao esta em pernas.csv"),
    ]
    from concurrent.futures import ThreadPoolExecutor

    def one(job):
        k, (file, where, column, bad, want) = job
        folder = fresh(f"erro_{k}")
        line = edit(folder, file, where, column, bad)
        code, text = run(CALC, folder, "--validar")
        shutil.rmtree(folder)
        hit = [x for x in text.split("\n") if want in x and x.startswith(("ERRO", "AVISO"))]
        soft = want in ("AVISO", "longe do preco") or want.startswith("virou")
        return f"validador: {file} {column} = {bad!r}", bool(hit) and code == (0 if soft else 1) and (not soft or f"{file}:{line}" in hit[0]), text[:600]
    with ThreadPoolExecutor(8) as pool:
        for r in pool.map(one, enumerate(cases)):
            check(*r)

    folder = fresh("formato")
    lines = open(f"{folder}/trades.csv", encoding="utf-8").read()
    open(f"{folder}/trades.csv", "w", encoding="utf-8").write(lines.replace("quantidade,strike,", "quantia,strike,", 1).replace("em unidades", "em"))
    code, text = run(CALC, folder, "--validar")
    check("coluna com nome errado", code == 1 and "coluna desconhecida 'quantia'" in text, text[:400])
    open(f"{folder}/trades.csv", "w", encoding="utf-8").write(lines.replace(",", ";"))
    check("ponto e virgula", "ponto e virgula" in run(CALC, folder, "--validar")[1])
    open(f"{folder}/trades.csv", "w", encoding="utf-8-sig", newline="\r\n").write(lines)
    code, text = run(CALC, folder, "--validar")
    check("arquivo salvo pelo Excel (marca no inicio e fim de linha do Windows)", code == 0, text[:400])
    os.remove(f"{folder}/pernas.csv")
    code, text = run(CALC, folder, "--validar")
    check("arquivo que falta: varios erros de uma vez, sem parar no primeiro", code == 1 and text.count("ERRO") >= 5, text[:400])
    check("pasta que nao existe", run(CALC, folder + "_x")[0] == 1)
    check("comando errado", run(CALC, folder, "--errado")[0] == 2)


def test_values_and_compare():
    out = fresh("exemplo", None)
    code, text = run(CALC, EXAMPLE, "--saida", out, "--sensibilidades")
    check("calculo completo", code == 0, text)
    sets, books, total = values(out, "netting_set"), values(out, "carteira"), values(out, "total")
    trades = values(out, "trade")
    of = {r["trade"]: r["netting_set"] for r in read(f"{EXAMPLE}/trades.csv")}
    for m in ("cva", "dva", "fva", "colva", "mva", "mtm"):
        s = sum(v for (i, k), v in sets.items() if k == m)
        check(f"soma dos netting sets = carteiras = total ({m})", math.isclose(s, total["TOTAL", m], rel_tol=1e-9, abs_tol=1e-6) and math.isclose(sum(v for (i, k), v in books.items() if k == m), s, rel_tol=1e-9, abs_tol=1e-6))
    for n in set(of.values()):
        s = sum(v for (i, _), v in trades.items() if of[i] == n)
        check(f"MtM do netting set = soma dos trades ({n})", n == "C1-NS1" or n == "C2-NS1" or abs(s - sets[n, "mtm"]) < 1.0, f"{s:.2f} {sets[n, 'mtm']:.2f}")
    check("FVA = captacao - aplicacao", all(math.isclose(sets[i, "fva"], sets[i, "fca"] - sets[i, "fba"], rel_tol=1e-9) for i, _ in sets))
    check("CVA e DVA positivos", all(v > 0 for (i, k), v in sets.items() if k in ("cva", "dva")))
    m, last = Market(EXAMPLE), {}
    for r in read(f"{out}/perfis.csv"):
        last[r["netting_set"]] = max(last.get(r["netting_set"], ""), r["data"])
    for n in ("C1-NS2", "C2-NS1"):
        want = m.mva(n, bd(m.today, dt.date.fromisoformat(last[n])) + 21)  # o perfil traz o inicio de cada mes
        check(f"MVA refeito dia a dia, fora do motor ({n})", want > 0 and abs(sets[n, "mva"] / want - 1) < 0.01, f"{sets[n, 'mva']:.2f} {want:.2f}")
    check("sem margem inicial, MVA zero", sets["C1-NS1", "mva"] == 0 == sets["C2-NS2", "mva"])
    check("perfis e sensibilidades gravados", len(read(f"{out}/perfis.csv")) > 100 and len(read(f"{out}/sensibilidades.csv")) > 100)

    code, text = run(COMP, out, EXAMPLE)
    check("comparador: a referencia do exemplo bate", code == 0 and " 0 fora" in text, text)
    folder = fresh("ref_errada")
    ref = read(f"{EXAMPLE}/referencia.csv")

    def save(rows):
        with open(f"{folder}/referencia.csv", "w", encoding="utf-8", newline="") as f:
            w = csv.DictWriter(f, list(rows[0]))
            w.writeheader(), w.writerows(rows)
    save([dict(r, valor=-float(r["valor"])) if r["id"] == "N001" else r for r in ref])
    code, text = run(COMP, out, folder)
    check("comparador: sinal trocado", code == 1 and "sinal trocado" in text and "N001" in text, text)
    save([dict(r, valor=float(r["valor"]) / 100) if r["nivel"] == "perna" else r for r in ref])
    text = run(COMP, out, folder)[1]
    check("comparador: fator 100", "porcentagem" in text, text)
    save([r for r in ref if r["id"] != "N001"] + [dict(ref[0], id="NAO_EXISTE")])
    text = run(COMP, out, folder)[1]
    check("comparador: falta dos dois lados", "1 faltam aqui, " in text and run(COMP, out, folder)[0] == 1, text)
    save([dict(r, medida="CVA") for r in ref])
    check("comparador: medida desconhecida", run(COMP, out, folder)[0] == 2)


def test_margin_file():
    folder = fresh("margem_jpy")
    path = f"{folder}/margem_inicial.csv"
    lines = open(path, encoding="utf-8").read()
    write = lambda s: open(path, "w", encoding="utf-8", newline="\n").write(s)
    write(lines.replace("USD", "JPY"))
    check("margem em moeda fora do mercado: recusada", "a moeda JPY nao esta no mercado" in run(CALC, folder, "--validar")[1])
    write("\n".join(x for x in lines.split("\n") if "C2-NS1" not in x) + "C2-NS1,2026-12-23,3000000,USD,0\n")
    code, text = run(CALC, folder, "--validar")
    check("margem em dolar num netting set com salto do dolar: aceita", code == 0, text[:300])
    a, b = fresh("margem_com", None), fresh("margem_sem", None)
    for with_it, to in ((True, a), (False, b)):
        write(lines)
        if not with_it:
            os.remove(path)
        run(CALC, folder, "--saida", to, "--netting-set", "C1-NS2", "--caminhos", "1000")
    x, y = values(a, "netting_set"), values(b, "netting_set")
    check("sem o arquivo, MVA zero e todo o resto igual ate o ultimo digito", y["C1-NS2", "mva"] == 0 < x["C1-NS2", "mva"] and all(x[k] == y[k] for k in y if k[1] != "mva"))


def test_optional_files():
    base, one = fresh("opcional_base", None), fresh("opcional", None)
    run(CALC, EXAMPLE, "--saida", base, "--netting-set", "C1-NS1", "--caminhos", "1000")
    v0 = values(base, "netting_set")
    check("--netting-set: so um, sem carteira nem total", {i for i, _ in v0} == {"C1-NS1"} and not values(base, "total"))
    folder = fresh("pfe")
    with open(f"{folder}/vols_ativos_pfe.csv", "w", encoding="utf-8") as f:
        f.write("ativo,meses,vol\nUSDBRL,,0.32\nIPCA,,0.012\nEQ1,,0.32\n")
    code, text = run(CALC, folder, "--saida", one, "--netting-set", "C1-NS1", "--caminhos", "1000")
    peak = lambda d: max(float(r["valor"]) for r in read(f"{d}/perfis.csv") if r["medida"] == "pfe")
    check("vols do PFE: mudam o PFE e avisam do que falta", code == 0 and peak(one) > 1.2 * peak(base) and text.count("nao existe: o PFE usa") == 2, f"{peak(one):.0f} {peak(base):.0f} {text[:300]}")
    v1 = values(one, "netting_set")
    check("vols do PFE: nao mudam os VAs", all(v1[k] == v0[k] for k in v0))
    # vol da SOFR: sem ela, a SOFR anda colada na USD, com aviso. So o preco do cap e do floor muda
    folder, glued = fresh("sofr_sem_vol"), fresh("sofr_sem_vol_saida", None)
    for file in ("vols_curvas.csv", "correlacoes.csv"):
        lines = open(f"{folder}/{file}", encoding="utf-8").read().splitlines()
        open(f"{folder}/{file}", "w", encoding="utf-8", newline="\n").write("\n".join(l for l in lines if "SOFR" not in l) + "\n")
    text = run(CALC, folder, "--so-mtm", "--saida", glued)[1]
    whole = fresh("sofr_com_vol_saida", None)
    run(CALC, EXAMPLE, "--so-mtm", "--saida", whole)
    a, b = values(glued, "trade"), values(whole, "trade")
    moved = {i for i, k in a if abs(a[i, k] - b[i, k]) > 1e-6}
    check("SOFR sem vol: aviso, e so o MtM do floor de SOFR muda", "sem vol para a SOFR" in text and moved == {"F002"}, f"{moved} {text[:300]}")
    with open(f"{folder}/vols_curvas_pfe.csv", "w", encoding="utf-8", newline="\n") as f:
        f.write(open(f"{EXAMPLE}/vols_curvas.csv", encoding="utf-8").read())
    check("vol da SOFR so no PFE: recusada", "tem vol aqui e nao em vols_curvas.csv" in run(CALC, folder, "--validar")[1])
    folder = fresh("sofr_sem_correlacao")
    lines = open(f"{folder}/correlacoes.csv", encoding="utf-8").read().splitlines()
    open(f"{folder}/correlacoes.csv", "w", encoding="utf-8", newline="\n").write("\n".join(l for l in lines if "SOFR" not in l) + "\n")
    check("vol da SOFR sem correlacao: recusada", "faltam 7 pares" in run(CALC, folder, "--validar")[1])
    folder = fresh("feriado")
    with open(f"{folder}/feriados.csv", "w", encoding="utf-8") as f:
        f.write("data\n2027-12-21\n")
    code, text = run(CALC, folder, "--validar")
    check("feriados.csv no lugar do calendario nacional", "2027-12-21 nao e dia util, e virou 2027-12-22" in text, text[:300])


def test_adapter_and_batch():
    folder = os.path.join(WORK, "lote")
    if os.path.exists(folder):
        shutil.rmtree(folder)
    code, text = run(sys.executable, os.path.join(ROOT, "tools/integracao/adapter_exemplo.py"), os.path.join(ROOT, "data/adapter_exemplo"), folder + "/a")
    check("adapter de exemplo roda", code == 0, text)
    # uma linha de cada arquivo de origem, refeita a mao
    a, today = folder + "/a", dt.date(2026, 12, 23)
    curves = {(r["curva"], r["data"]): float(r["desconto"]) for r in read(f"{a}/curvas.csv")}
    check("PRE 12,85 exponencial 252", math.isclose(curves["DI", "2027-12-23"], 1.1285 ** (-bd(today, dt.date(2027, 12, 23)) / 252)))
    check("CUPOM 5,05 linear 360", math.isclose(curves["USD", "2027-12-23"], 1 / (1 + 0.0505 * 365 / 360)))
    trades = {r["trade"]: r for r in read(f"{a}/trades.csv")}
    check("NDF 1004: vendido em 1,2 milhao de dolares", trades["1004"]["lado"] == "venda" and float(trades["1004"]["quantidade"]) == 1.2e6 and trades["1004"]["strike"] == "5.6")
    legs = {(r["trade"], r["perna"]): r for r in read(f"{a}/pernas.csv")}
    check("swap 1003: paga pre a 12,70% e recebe CDI com acumulado", legs["1003", "pre"]["lado"] == "paga" and legs["1003", "pre"]["taxa"] == "0.127" and legs["1003", "cdi"]["acumulado"] == "1.0319204")
    check("cliente: LGD = 1 - recuperacao", {r["lgd"] for r in read(f"{a}/netting_sets.csv")} == {"0.6"})
    for s, want in (("1.234.567,89", 1234567.89), ("-0,5", -0.5), ("12", 12.0)):
        check(f"numero brasileiro {s}", formato.br_number(s) == want)
    for s in ("1.234", "1.23,4", "abc"):
        try:
            formato.br_number(s)
            check(f"numero ambiguo recusado {s}", False)
        except ValueError:
            check("numero ambiguo recusado", True)

    shutil.copytree(EXAMPLE, folder + "/b")
    shutil.copytree(EXAMPLE, folder + "/c")
    edit(folder + "/c", "trades.csv", lambda r: r["trade"] == "N001", "lado", "C")
    code, text = run(sys.executable, os.path.join(ROOT, "tools/integracao/rodar_casos.py"), folder, folder + "_out", "--so-mtm", "--exe", os.path.dirname(CALC), "--", "--mtm-bp", "1")
    got = {r["caso"]: r for r in read(folder + "_out/resumo.csv")}
    check("lote: sem referencia e erro na pasta nao param os outros", got["a"]["situacao"] == "sem_referencia" and got["c"]["situacao"] == "erro_na_pasta" and "trades.csv" in got["c"]["primeiro_erro"], text)
    check("lote: com --so-mtm, so o MtM e comparado", got["b"]["situacao"] == "ok" and int(got["b"]["ok"]) > 20 and int(got["b"]["sem_referencia"]) > 0, text)
    check("lote: sai com 1 se algum caso nao esta ok", code == 1)


if __name__ == "__main__":
    os.makedirs(WORK, exist_ok=True)
    test_independent(), test_parity(), test_validator()
    if "--sem-calculo" not in sys.argv:
        test_values_and_compare()
    test_margin_file(), test_optional_files(), test_adapter_and_batch()
    print(f"{checks} checagens, {failures} falhas")
    sys.exit(1 if failures else 0)
