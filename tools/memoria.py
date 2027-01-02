"""Memoria de calculo em Excel, com formulas, de um netting set numa data. Para a auditoria.

    py tools/memoria.py out/xva.db --date 2026-01-12 --set C1-NS1
    py tools/memoria.py out/xva.db --set C1-NS1 --set C1-NS2 -o out/auditoria

Refaz so aquele netting set (mesmo mercado, trades e semente da noite) e compara com o XVA gravado. Se nao bater, para com
erro e nao gera o arquivo. Abas:
    Precos         valor do netting set por cenario e data
    Descontos      fator de desconto por cenario e data
    Sobrevivencia  probabilidade de sobrevivencia e de default, do cliente e nossa
    Conta          EPE, ENE e a parcela de CVA, DVA, FVA, ColVA e MVA de cada data
    Resultado      o XVA pela planilha contra o oficial
    Colateral      saldo do CSA por cenario e data, quando ha CSA
    Margem         a margem inicial postada em cada periodo, quando ha
    Fluxos         cada pagamento futuro, em valor esperado e presente. A soma e o MtM, a primeira coluna de Precos
    Dados          curvas, LGD, CSA, trades, commodities e fixings ja conhecidos: as entradas que a conta usa
Em todas as abas com datas, a mesma coluna e a mesma data. Ver docs/arquitetura/memoria_de_calculo.md.
"""
import argparse
import json
import math
import subprocess
import sys
from bisect import bisect_right
from contextlib import closing
from pathlib import Path

import xlsx
from plot_xva import fail
from xva_db import Db, Store, connect, levels

SOURCES = {"termo_brl": "termo contra o real", "termo_usd": "termo contra o dólar", "premissa": "PREMISSA: diferença suposta sobre a curva do dólar"}
ROOT = Path(__file__).resolve().parent.parent
FIRST = 5  # primeira linha de cenario nas matrizes
FILES = ("currencies", "commodities", "fixings", "smile")
CHANGED = "Mercado, trades ou codigo mudaram desde a noite (ou a noite usou --currencies, --commodities, --fixings ou --smile): arquivo nao gerado"
TOTAL = (("cva", 1), ("dva", -1), ("fva", 1), ("colva", 1), ("mva", 1))


def integral(c, t):
    s, a = 0.0, 0.0
    for i, v in enumerate(c["values"]):
        e = c["edges"][i] if i < len(c["edges"]) else math.inf
        if t > a:
            s += v * (min(t, e) - a)
        a = e
    return s


def at(c, t):
    return c["values"][bisect_right(c["edges"], t + 1e-9)]


def build(m, official, trades=(), flows=()):
    """Abas da planilha e {medida: valor pela planilha}. `official`: {medida: (valor, erro padrao ou None)}"""
    t, n, E = m["t"], len(m["value"]), len(m["t"]) - 1
    cols, last = [xlsx.col(e + 2) for e in range(E)], FIRST + n - 1
    who = f"{m['set']}, {m['portfolio']}, {m['date']}"
    names = ["Colateral"] if len(m["csa"]) == 1 else [f"Colateral {g + 1}" for g in range(len(m["csa"]))]
    ref = lambda name, c: f"'{name}'!{c}${FIRST}:{c}${last}"

    # ---- Dados: as curvas ficam em tabelas (de, ate, valor), e as outras abas so apontam para ca
    data, at_row = [[("Dados de entrada: " + who, "title")], [("Azul: entrada. Preto: fórmula. Verde: vem de outra aba. Até 999 anos: vale até o fim.", "note")], []], {}
    data += [[("Rodada", "label")], ["Data", m["date"]], ["Carteira", m["portfolio"]], ["Netting set", m["set"]], ["Rating", m["rating"]],
             ["Cenários", (n, "int")], ["Semente", (str(m["seed"]), "")], ["Vol dos VAs", m.get("va_vols") or "não informada"]]
    data.append(["LGD do cliente", (m["lgd"], "in_rate")])
    at_row["lgd"] = len(data)
    data.append(["LGD nossa", (m["own_lgd"], "in_rate")])
    at_row["own_lgd"] = len(data)
    for key, title in (("hazard", "Intensidade de default do cliente (ao ano)"), ("own_hazard", "Intensidade de default nossa (ao ano)"),
                       ("borrow", "FTP de captação (ao ano)"), ("lend", "FTP de aplicação (ao ano)"),
                       ("col_rec", "Spread pago sobre colateral recebido (ao ano)"), ("col_post", "Spread ganho sobre colateral entregue (ao ano)")):
        c = m[key]
        data += [[], [(title, "label")], [("De (anos)", "head_r"), ("Até (anos)", "head_r"), ("Valor", "head_r")]]
        a = len(data) + 1
        for i, v in enumerate(c["values"]):
            data.append([(c["edges"][i - 1] if i else 0.0, "in_num"), (c["edges"][i] if i < len(c["edges"]) else 999.0, "in_num"), (v, "in_rate")])
        at_row[key] = (a, len(data))
    for name, g in zip(names, m["csa"]):
        data += [[], [(f"CSA {g['name']} (aba {name})", "label")], ["Threshold do cliente", (g["threshold_cpty"], "in_money")], ["Threshold nosso", (g["threshold_own"], "in_money")],
                 ["MTA do cliente", (g["mta_cpty"], "in_money")], ["MTA nosso", (g["mta_own"], "in_money")], ["MPOR (dias úteis)", (g["mpor_days"], "int")],
                 ["Colateral recebido pode ser reusado", "sim" if g["reuse"] else "não"]]
    if im := m.get("margin"):
        data += [[], [(f"Margem inicial que postamos, em {im['currency']}. Cada valor vale até a linha seguinte, e o último até o fim", "label")],
                 [("De (anos)", "head_r"), (f"Margem ({im['currency']})", "head_r"), ("Remuneração sobre a curva livre de risco (ao ano)", "head_r")]]
        data += [[(x, "in_num"), (a, "in_money"), (r, "in_rate")] for x, a, r in zip(im["t"], im["amount"], im["paid"])]
    if m.get("currencies"):
        data += [[], [("Moedas sem curva própria: de onde veio a taxa", "label")],
                 [("Par", "head"), ("Origem da taxa", "head"), ("Último termo (anos)", "head_r"), ("Último fluxo (anos)", "head_r"), ("Spot", "head_r"), ("Taxa média até lá", "head_r")]]
        data += [[c["pair"], SOURCES[c["source"]], (c["last_quote"], "in_num") if c["source"] != "premissa" else "nenhum", (c["maturity"], "in_num"), (c["spot"], "in_num"), (c["rate"], "in_rate")]
                 for c in m["currencies"]]
    if m.get("commodities"):
        data += [[], [("Commodities em dólar: o fator simulado é o preço em reais = preço em US$ x dólar", "label")],
                 [("Commodity", "head")] + [(x, "head_r") for x in ("Preço em US$", "Dólar", "Preço em R$", "Vol em US$", "Vol do dólar", "Correlação", "Vol em R$", "Último fluxo (anos)", "Futuro em US$ até lá", "Último futuro cotado (anos)")]]
        for c in m["commodities"]:
            r = len(data) + 1
            data.append([f"{c['name']} ({c['unit']})", (c["usd"], "in_num"), (c["fx"], "in_num"), (c["price"], "num", f"B{r}*C{r}"), (c["vol_usd"], "in_rate"), (c["vol_fx"], "in_rate"), (c["corr"], "in_rate"),
                         (c["vol"], "rate", f"SQRT(E{r}^2+F{r}^2+2*G{r}*E{r}*F{r})"), (c["maturity"], "in_num"), (c["future"], "in_num"), (c["last_quote"], "in_num")])
    if m.get("fixings"):
        data += [[], [("Fixings já conhecidos. Commodity em reais: preço em US$ x PTAX do mesmo dia", "label")],
                 [("Trade", "head"), ("Uso", "head"), ("Ativo", "head"), ("Data", "head"), ("Peso", "head_r"), ("Preço em US$", "head_r"), ("PTAX", "head_r"), ("Valor usado", "head_r"), ("Origem", "head")]]
        for x in m["fixings"]:
            r, both = len(data) + 1, x["usd"] is not None and x["ptax"] is not None
            data.append([x["trade"], x["use"], x["asset"], x["date"], (x["weight"], "in_num"), (x["usd"], "in_num") if both else None, (x["ptax"], "in_num") if both else None,
                         (x["value"], "num", f"F{r}*G{r}") if both else (x["value"], "in_num"), "arquivo oficial" if x["official"] else "spot do fechamento"])
    if m.get("smile"):
        data += [[], [("Smile: a vol de cada opção = vol no dinheiro x razão do strike", "label")],
                 [("Trade", "head"), ("Ativo", "head")] + [(x, "head_r") for x in ("Strike", "Prazo (anos)", "Vol no dinheiro", "Razão do smile", "Vol usada")]]
        for x in m["smile"]:
            r = len(data) + 1
            data.append([x["trade"], x["asset"], (x["strike"], "in_num"), (x["years"], "in_num"), (x["atm"], "in_rate"), (x["scale"], "in_num"), (x["atm"] * x["scale"], "rate", f"E{r}*F{r}")])
    if trades:
        data += [[], [("Trades", "label")], [("Trade", "head"), ("Produto", "head"), ("Notional", "head_r"), ("Prazo (anos)", "head_r")]]
        data += [[r["trade_id"], r["product"], (r["notional"], "in_money"), (r["maturity"], "in_num")] for r in trades]

    def matrix(name, title, note, rows, style):
        return {"name": name, "freeze": f"B{FIRST}", "widths": [14, 16], "rows": [
            [(title + ": " + who, "title")], [(note, "note")], [None, ("Data, em anos a partir da data-base", "note")],
            [("Cenário", "head")] + [(t[e], "head_t") for e in range(E)]] + [[p + 1] + [(x, style) for x in r] for p, r in enumerate(rows)]}

    # ---- Sobrevivencia
    def surv(key, c, r):
        a, z = at_row[key]
        x, s, e, v = f"{c}${r}", f"Dados!$A${a}:$A${z}", f"Dados!$B${a}:$B${z}", f"Dados!$C${a}:$C${z}"
        return f"EXP(-SUMPRODUCT({v}*({x}>{s})*(({x}<{e})*{x}+({x}>={e})*{e}-{s})))"

    S = {k: [math.exp(-integral(m[k], x)) for x in t] for k in ("hazard", "own_hazard")}
    row = lambda label, vals, style, f: [(label, "")] + [(vals[e], style, f(e, cols[e])) for e in range(E)]
    head = [("Início do período (anos)", "head")] + [(t[e], "head_t", f"Precos!{cols[e]}$4") for e in range(E)]
    # o fim de um periodo e o inicio do seguinte; so o ultimo e entrada
    end = [("Fim do período (anos)", "head")] + [(t[e + 1], "head_t", f"{cols[e + 1]}4") if e + 1 < E else (t[E], "head_t") for e in range(E)]
    sv = [[("Sobrevivência e default: " + who, "title")], [("Sobrevivência até t = EXP(-soma de intensidade x tempo). Default no período = sobrevivência no início - no fim.", "note")], [], head, end]
    for who2, k in (("cliente", "hazard"), ("nós", "own_hazard")):
        r = len(sv) + 3
        q = S[k]
        sv += [[], [("Cliente" if k == "hazard" else "Nós", "label")],
               row("Sobrevivência no início", q, "prob", lambda e, c: surv(k, c, 4)),
               row("Sobrevivência no fim", q[1:], "prob", lambda e, c: surv(k, c, 5)),
               row("Default no período", [q[e] - q[e + 1] for e in range(E)], "prob", lambda e, c: f"{c}{r}-{c}{r + 1}"),
               row("Default acumulado até o fim", [1 - x for x in q[1:]], "prob", lambda e, c: f"1-{c}{r + 1}")]
        at_row["s_" + k] = r

    # ---- Conta
    def mean(f):  # f(D, V, [C]) por cenario
        return [math.fsum(f(m["discount"][p][e], m["value"][p][e], [g["balance"][p][e] for g in m["csa"]]) for p in range(n)) / n for e in range(E)]

    reuse = [g["reuse"] for g in m["csa"]]
    net = lambda v, c: v - sum(c)
    fund = lambda v, c: v - sum(x if u else min(x, 0.0) for x, u in zip(c, reuse))
    D = lambda c: ref("Descontos", c)
    fnet = lambda c: f"({ref('Precos', c)}" + "".join(f"-{ref(x, c)}" for x in names) + ")"
    ffund = lambda c: f"({ref('Precos', c)}" + "".join(f"-{ref(x, c)}" + ("" if u else f"*({ref(x, c)}<0)") for x, u in zip(names, reuse)) + ")"
    count = "Dados!$B$9"
    pos = lambda f: lambda e, c: f"SUMPRODUCT({D(c)}*({f(c)}>0)*{f(c)})/{count}"
    neg = lambda f: lambda e, c: f"-SUMPRODUCT({D(c)}*({f(c)}<0)*{f(c)})/{count}"
    dt = [t[e + 1] - t[e] for e in range(E)]
    prof = {"epe": mean(lambda d, v, c: d * max(net(v, c), 0.0)), "ene": mean(lambda d, v, c: d * max(-net(v, c), 0.0)),
            "need": mean(lambda d, v, c: d * max(fund(v, c), 0.0)), "excess": mean(lambda d, v, c: d * max(-fund(v, c), 0.0)),
            "rec": mean(lambda d, v, c: d * sum(max(x, 0.0) for x in c)), "post": mean(lambda d, v, c: d * sum(max(-x, 0.0) for x in c))}
    ct = [[("Conta por período: " + who, "title")], [(("V = preço, C = colateral, D = desconto. " if m["csa"] else "V = preço, D = desconto. Sem CSA. ") + "Médias sobre os cenários. FVA = FCA - FBA.", "note")], [], head,
          [("Fim do período (anos)", "head")] + [(t[e + 1], "head_t", f"Sobrevivencia!{cols[e]}5") for e in range(E)]]
    pos_of = {}

    def add(key, label, vals, style, f):
        ct.append(row(label, vals, style, f))
        pos_of[key] = len(ct)

    add("dt", "Prazo do período (anos)", dt, "num", lambda e, c: f"{c}5-{c}4")
    ct.extend([[], [("Exposições médias, em valor de hoje (R$)", "label")]])
    c_net, c_neg = ("V - C", "C - V") if m["csa"] else ("V", "-V")
    add("epe", f"EPE = média[D x max({c_net}, 0)]", prof["epe"], "money", pos(fnet))
    add("ene", f"ENE = média[D x max({c_neg}, 0)]", prof["ene"], "money", neg(fnet))
    c_text = "V" if not m["csa"] else "V - C" if all(reuse) else "V - C que financia"
    add("need", f"A captar = média[D x max({c_text}, 0)]", prof["need"], "money", pos(ffund))
    add("excess", f"Sobra = média[D x max({c_neg if all(reuse) else '-(' + c_text + ')'}, 0)]", prof["excess"], "money", neg(ffund))
    if m["csa"]:
        both = lambda op, sg: lambda e, c: sg + f"SUMPRODUCT({D(c)}*(" + "+".join(f"({ref(x, c)}{op}0)*{ref(x, c)}" for x in names) + f"))/{count}"
        add("rec", "Colateral recebido = média[D x max(C, 0)]", prof["rec"], "money", both(">", ""))
        add("post", "Colateral entregue = média[D x max(-C, 0)]", prof["post"], "money", both("<", "-"))
    if im := m.get("margin"):
        add("im", "Margem inicial postada, média do período, em valor de hoje", im["today"], "link_money", lambda e, c: f"Margem!{c}5")
        add("im_paid", "Parte dela que volta como remuneração, ao ano", im["today_paid"], "link_money", lambda e, c: f"Margem!{c}6")
    ct.extend([[], [("Crédito e taxas", "label")]])
    for key, label, k, off in (("sc", "Sobrevivência do cliente, no início", "hazard", 0), ("pc", "Default do cliente no período", "hazard", 2),
                               ("sb", "Sobrevivência nossa, no início", "own_hazard", 0), ("pb", "Default nosso no período", "own_hazard", 2)):
        v = S[k][:-1] if not off else [S[k][e] - S[k][e + 1] for e in range(E)]
        add(key, label, v, "link_prob", lambda e, c, r=at_row["s_" + k] + off: f"Sobrevivencia!{c}{r}")
    for key, label in (("borrow", "FTP de captação"), ("lend", "FTP de aplicação"), ("col_rec", "Spread do colateral recebido"), ("col_post", "Spread do colateral entregue")):
        if key.startswith("col") and not m["csa"]:
            continue
        a, z = at_row[key]
        add(key, label, [at(m[key], t[e]) for e in range(E)], "link_rate", lambda e, c, a=a, z=z: f"LOOKUP({c}$4+0.000000001,Dados!$A${a}:$A${z},Dados!$C${a}:$C${z})")
    ct.extend([[], [("Parcela de cada período (R$)", "label")]])
    P = lambda key, e: ct[pos_of[key] - 1][e + 1][0]
    R = lambda key, c: f"{c}{pos_of[key]}"
    w = lambda e: P("sc", e) * P("sb", e) * dt[e]
    wf = lambda c: f"{R('sc', c)}*{R('sb', c)}*{R('dt', c)}"
    add("cva", "CVA = LGD x EPE x default do cliente x sobrevivência nossa", [m["lgd"] * P("epe", e) * P("pc", e) * P("sb", e) for e in range(E)], "money",
        lambda e, c: f"Dados!$B${at_row['lgd']}*{R('epe', c)}*{R('pc', c)}*{R('sb', c)}")
    add("dva", "DVA = LGD nossa x ENE x default nosso x sobrevivência do cliente", [m["own_lgd"] * P("ene", e) * P("pb", e) * P("sc", e) for e in range(E)], "money",
        lambda e, c: f"Dados!$B${at_row['own_lgd']}*{R('ene', c)}*{R('pb', c)}*{R('sc', c)}")
    add("fca", "FCA = a captar x captação x sobrevivências x prazo", [P("need", e) * P("borrow", e) * w(e) for e in range(E)], "money", lambda e, c: f"{R('need', c)}*{R('borrow', c)}*{wf(c)}")
    add("fba", "FBA = sobra x aplicação x sobrevivências x prazo", [P("excess", e) * P("lend", e) * w(e) for e in range(E)], "money", lambda e, c: f"{R('excess', c)}*{R('lend', c)}*{wf(c)}")
    add("fva", "FVA = FCA - FBA", [P("fca", e) - P("fba", e) for e in range(E)], "money", lambda e, c: f"{R('fca', c)}-{R('fba', c)}")
    if m["csa"]:
        add("colva", "ColVA = (recebido x spread - entregue x spread) x sobrevivências x prazo",
            [(P("rec", e) * P("col_rec", e) - P("post", e) * P("col_post", e)) * w(e) for e in range(E)], "money",
            lambda e, c: f"({R('rec', c)}*{R('col_rec', c)}-{R('post', c)}*{R('col_post', c)})*{wf(c)}")
    if m.get("margin"):
        add("mva", "MVA = (margem inicial x captação - remuneração) x sobrevivências x prazo", [(P("im", e) * P("borrow", e) - P("im_paid", e)) * w(e) for e in range(E)], "money",
            lambda e, c: f"({R('im', c)}*{R('borrow', c)}-{R('im_paid', c)})*{wf(c)}")

    # ---- Resultado
    rs = [[("Resultado: " + who, "title")], [("Soma dos períodos da aba Conta contra o valor oficial gravado na noite. Tolerância de R$ 0,01.", "note")], [],
          [(x, "head" if x in ("Medida", "Conferência") else "head_r") for x in ("Medida", "Pela planilha (R$)", "Oficial (R$)", "Diferença (R$)", "Conferência", "Erro padrão do Monte Carlo (R$)")]]
    got, line = {}, {}
    check = lambda d: "confere" if abs(d) < 0.01 else "DIFERENTE"

    def result(label, key, v, f, off, foff, se):
        r = len(rs) + 1
        line[key], got[key] = r, v
        rs.append([(label, "label"), (v, "result", f), (off, "money", foff) if foff else (off, "in_money"), (round(v - off, 4) + 0.0, "money", f"ROUND(B{r}-C{r},4)"),
                   (check(v - off), "ok", f'IF(ABS(D{r})<0.01,"confere","DIFERENTE")'), (se, "in_money") if se is not None else None])

    for key in ("fca", "fba", "fva", "cva", "dva", "colva", "mva"):
        if key not in official:  # rodada anterior ao MVA
            continue
        off, se = official[key]
        if key in pos_of:
            result(key.upper().replace("COLVA", "ColVA"), key, math.fsum(P(key, e) for e in range(E)), f"SUM(Conta!{cols[0]}{pos_of[key]}:{cols[-1]}{pos_of[key]})", off, None, se)
        else:
            result("ColVA (sem CSA)" if key == "colva" else "MVA (sem margem inicial)", key, 0.0, "0", off, None, se)
    parts = [(k, s) for k, s in TOTAL if k in official]
    tot = lambda c: "+".join(f"{c}{line[k]}" if s > 0 else f"-{c}{line[k]}" for k, s in parts).replace("+-", "-")
    result("XVA = CVA - DVA + FVA + ColVA" + " + MVA" * ("mva" in official), "total", sum(s * got[k] for k, s in parts), tot("B"), sum(s * official[k][0] for k, s in parts), tot("C"), None)

    wide = {"widths": [62, 15], "freeze": "B6"}
    sheets = [matrix("Precos", "Preços", "Valor do netting set em cada cenário e data, em R$ da própria data, antes do colateral. Positivo: o cliente nos deve.", m["value"], "in_money"),
              matrix("Descontos", "Fatores de desconto", "Leva um valor da data para hoje, em cada cenário (CDI acumulado do cenário).", m["discount"], "in_df"),
              {"name": "Sobrevivencia", "rows": sv, **wide}, {"name": "Conta", "rows": ct, **wide},
              {"name": "Resultado", "rows": rs, "widths": [34, 20, 20, 18, 14, 32], "freeze": "A5"}]
    for name, g in zip(names, m["csa"]):
        sheets.append(matrix(name, "Colateral", "Saldo do CSA em cada cenário e data, em R$ da própria data. Positivo: recebemos. Já com threshold, MTA e atraso do MPOR.", g["balance"], "in_money"))
    if im := m.get("margin"):
        sheets.append({"name": "Margem", "widths": [62, 15], "freeze": "B5", "rows": [
            [("Margem inicial postada: " + who, "title")], [(f"Média de cada período, em reais de hoje: o perfil em {im['currency']} da aba Dados x fator de desconto" + ("" if im["currency"] == "BRL" else " da moeda x câmbio de hoje") + ". Vem do cálculo.", "note")], [], head,
            [("Margem postada (R$)", "")] + [(x, "in_money") for x in im["today"]], [("Margem x remuneração ao ano (R$)", "")] + [(x, "in_money") for x in im["today_paid"]]]})
    if flows:
        sheets.append(cash(who, flows, m["value"][0][0]))
    sheets.append({"name": "Dados", "rows": data, "widths": [44, 24, 18, 14, 14, 14, 14, 14, 20, 20, 26]})
    return sheets, got


def cash(who, flows, mtm):
    """Aba Fluxos: os pagamentos gravados na noite, por trade, contra o preco de hoje (primeira coluna de Precos)"""
    ids = list(dict.fromkeys(f["trade_id"] for f in flows))
    top = 7 + len(ids)  # linha do cabecalho dos fluxos
    a, z = top + 1, top + len(flows)
    pv = math.fsum(f["pv"] for f in flows)
    rows = [[("Fluxos: " + who, "title")], [("Valor esperado: em R$ do dia do pagamento, já com opção, média e fixings conhecidos. Valor presente: descontado ao CDI. Positivo: recebemos.", "note")], [],
            [("Trade", "head"), ("Valor presente (R$)", "head_r"), ("Preço em t = 0, aba Precos (R$)", "head_r"), ("Conferência", "head")]]
    for k in ids:
        r = len(rows) + 1
        rows.append([k, (math.fsum(f["pv"] for f in flows if f["trade_id"] == k), "money", f"SUMIF($A${a}:$A${z},A{r},$F${a}:$F${z})")])
    r = len(rows) + 1
    rows.append([("Netting set", "label"), (pv, "result", f"SUM(B5:B{r - 1})"), (mtm, "link_money", f"Precos!B{FIRST}"), ("confere" if abs(pv - mtm) < 0.01 else "DIFERENTE", "ok", f'IF(ABS(B{r}-C{r})<0.01,"confere","DIFERENTE")')])
    rows += [[], [(x, "head_r" if x[0] == "V" or x == "Dias úteis" else "head") for x in ("Trade", "Depende de", "Pagamento", "Dias úteis", "Valor esperado (R$)", "Valor presente (R$)")]]
    assert len(rows) == top
    rows += [[f["trade_id"], f["indexer"], f["pay_date"], (f["days"], "int"), (f["projected"], "in_money"), (f["pv"], "in_money")] for f in flows]
    return {"name": "Fluxos", "rows": rows, "widths": [16, 22, 30, 16, 22, 22]}


def official_of(st, d, s):
    for b in st.parts.get(d, ()):
        if s in (v := levels(st, d, b)):
            se = {r["measure"]: r["std_error"] for r in st.read("measures", d, b) if r["netting_set"] == s}
            return b, {k: (x, se[k]) for k, x in v[s].items()}, [r for r in st.read("positions", d, b) if r["netting_set"] == s], st.read("runs", d, b)[0]
    fail(f"sem o netting set {s} em {d}")


def one(st, a, d, s):
    b, official, trades, run = official_of(st, d, s)
    exe = Path(a.exe).resolve()
    if not exe.exists():
        fail(f"nao achei {exe}: compile demo_memoria")
    r = subprocess.run([str(exe), "--date", d, "--set", s, "--paths", str(run["n_paths"]), "--market-seed", str(a.market_seed), *(x for k in FILES if getattr(a, k) for x in (f"--{k}", str(Path(getattr(a, k)).resolve())))], capture_output=True, text=True, encoding="utf-8")
    if r.returncode:
        fail(r.stderr.strip())
    m = json.loads(r.stdout)
    if m["seed"] != run["seed"]:
        fail(f"{s} em {d}: a noite usou a semente {run['seed']}, e o calculo de agora usa {m['seed']}")
    m["va_vols"] = run["va_vols"]
    flows = [r for r in st.read("cashflows", d, b) if r["netting_set"] == s]
    if flows and abs(math.fsum(f["pv"] for f in flows) - m["value"][0][0]) > 0.01:
        fail(f"{s} em {d}: os fluxos gravados na noite nao somam o MtM refeito. {CHANGED}")
    sheets, got = build(m, official, trades, flows)
    for k, (x, _) in official.items():
        if abs(got[k] - x) > 0.01:
            fail(f"{s} em {d}: {k.upper()} refeito {got[k]:.2f}, e o oficial e {x:.2f}. {CHANGED}")
    out = Path(a.output)
    out.mkdir(parents=True, exist_ok=True)
    f = out / f"memoria_{s}_{d}.xlsx"
    xlsx.write(f, sheets, active=4)
    print(f"{f}: {run['n_paths']} cenarios x {len(m['t']) - 1} datas, {f.stat().st_size / 1e6:.1f} MB. FVA {got['fva']:,.2f}, CVA {got['cva']:,.2f}: conferem com o oficial")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("source", help="banco .db ou pasta de CSVs")
    p.add_argument("--set", action="append", required=True, help="netting set; repita para varios")
    p.add_argument("--date", help="padrao: a ultima")
    p.add_argument("-o", "--output", default="out/auditoria", help="pasta de saida")
    p.add_argument("--exe", default=ROOT / "build" / "Release" / "demo_memoria.exe")
    p.add_argument("--market-seed", type=int, default=7, help="a do demo_carteiras")
    for k, what in (("currencies", "moedas"), ("commodities", "commodities"), ("fixings", "fixings oficiais"), ("smile", "vol por strike")):
        p.add_argument(f"--{k}", help=f"o mesmo CSV de {what} que o demo_carteiras usou naquela noite")
    a = p.parse_args()

    def go(st):
        for s in a.set:
            one(st, a, a.date or st.dates[-1], s)

    if Path(a.source).is_dir():
        return go(Store(a.source))
    with closing(connect(a.source)) as con:
        go(Db(con))


if __name__ == "__main__":
    sys.exit(main())
