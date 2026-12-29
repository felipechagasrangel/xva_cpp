"""Adapter de exemplo: exportacoes de um sistema INVENTADO -> pasta da carteira.

  py tools/integracao/adapter_exemplo.py data/adapter_exemplo out/adapter_exemplo

Copie este arquivo para comecar um adapter novo. A ordem e sempre esta:
  1. a tabela de convencoes, com a prova de cada uma;
  2. uma funcao por arquivo de origem;
  3. nada de valor padrao escondido: o que a fonte nao traz para com erro, dizendo a linha.

CONVENCOES DO SISTEMA DE ORIGEM (inventado). A prova e uma linha do arquivo refeita a mao.
  curvas.csv   PRE      taxa % exponencial, dias uteis/252        12,85 em 23/12/2027 -> desconto 0.886...
               CUPOM    taxa % linear, dias corridos/360
  trades.csv   VALOR    em milhares, na moeda da coluna MOEDA
               POSICAO  C = o banco comprou dolar, V = vendeu; no swap, C = o banco recebe a ponta pre
               TAXA     % exponencial/252 no swap; reais por dolar no NDF
  clientes.csv RECUP    % recuperada no default. LGD = 1 - RECUP
"""
import sys

from formato import SET_COLUMNS, TRADE_COLUMNS, LEG_COLUMNS, Folder, add_bd, amortization, br_date, br_number, br_percent, df_exp252, df_lin360, pd_from_spread, rows, schedule

TODAY = br_date("23/12/2026")
CURVES = {"PRE": ("DI", df_exp252), "CUPOM": ("USD", df_lin360)}


def side(row, buy, sell):
    if row["POSICAO"] not in ("C", "V"):
        raise ValueError(f"{row['_linha']}: POSICAO {row['POSICAO']!r}")
    return buy if row["POSICAO"] == "C" else sell


def market(src, out):
    out.table("rodada.csv", ["item", "valor"]).add("rodada.csv", item="data", valor=TODAY)
    out.add("rodada.csv", item="caminhos", valor=2000)
    out.table("curvas.csv", ["curva", "data", "desconto"])
    for r in rows(f"{src}/curvas.csv"):
        name, convert = CURVES[r["CURVA"]]
        day = br_date(r["VENCIMENTO"])
        out.add("curvas.csv", curva=name, data=day, desconto=convert(br_percent(r["TAXA"]), TODAY, day))
    out.table("ativos.csv", ["ativo", "spot", "curva"]).table("vols_ativos.csv", ["ativo", "meses", "vol"])
    out.table("vols_curvas.csv", ["curva", "fator", "mes", "vol"]).table("correlacoes.csv", ["a", "b", "correlacao"])
    for r in rows(f"{src}/parametros.csv"):
        kind, name, value = r["TIPO"], r["NOME"], r["VALOR"]
        if kind == "SPOT":
            out.add("ativos.csv", ativo=name, spot=br_number(value), curva="USD")
        elif kind == "VOL_ATIVO":
            out.add("vols_ativos.csv", ativo=name, vol=br_percent(value))
        elif kind == "VOL_CURVA_BP":  # um fator, igual em todos os prazos
            out.add("vols_curvas.csv", curva=CURVES[name][0], fator=0, mes=0, vol=br_number(value) / 1e4)
        elif kind == "CORRELACAO":
            a, b = (CURVES[n][0] + "#0" if n in CURVES else n for n in name.split("/"))
            out.add("correlacoes.csv", a=a, b=b, correlacao=br_percent(value))
        else:
            raise ValueError(f"{r['_linha']}: TIPO {kind!r}")


def credit(src, out):
    out.table("credito.csv", ["rating", "anos", "pd"]).table("funding.csv", ["curva", "ate_anos", "spread_bp"]).table("netting_sets.csv", SET_COLUMNS)
    for r in rows(f"{src}/spreads.csv"):
        spread = br_percent(r["SPREAD"])
        if r["NOME"] in ("CAPTACAO", "APLICACAO"):
            out.add("funding.csv", curva=r["NOME"].lower(), spread_bp=spread * 1e4)
        else:
            for years in (1, 3, 5):
                out.add("credito.csv", rating=r["NOME"], anos=years, pd=pd_from_spread(spread, years, 0.6))
    for r in rows(f"{src}/clientes.csv"):
        terms = {}
        if r["CSA"] == "S":
            limit = br_number(r["THRESHOLD"])
            terms = dict(threshold_cliente=limit, threshold_nosso=limit, mta_cliente=br_number(r["MTA"]), mta_nosso=br_number(r["MTA"]), mpor_dias=10, frequencia_margem="mensal", reuso=True)
        out.add("netting_sets.csv", netting_set=r["CONTRATO"], carteira=r["LIVRO"], rating=r["RATING"], lgd=1.0 - br_percent(r["RECUP"]), csa=r["CSA"] == "S", **terms)


def trades(src, out):
    out.table("trades.csv", TRADE_COLUMNS).table("pernas.csv", LEG_COLUMNS).table("fluxos.csv", ["trade", "perna", "data", "amortizacao"])
    for r in rows(f"{src}/trades.csv"):
        size, end = br_number(r["VALOR"]) * 1000.0, br_date(r["VENCIMENTO"])
        if r["PRODUTO"] == "NDF" and r["MOEDA"] == "USD":
            out.add("trades.csv", trade=r["ID"], netting_set=r["CONTRATO"], produto="ndf", lado=side(r, "compra", "venda"), ativo="USDBRL", quantidade=size,
                    strike=br_number(r["TAXA"]), fixing=add_bd(end, -2), vencimento=end)
        elif r["PRODUTO"] == "SWAP_PRE_DI" and r["MOEDA"] == "BRL":
            start = br_date(r["INICIO"])
            out.add("trades.csv", trade=r["ID"], netting_set=r["CONTRATO"], produto="swap")
            out.add("pernas.csv", trade=r["ID"], perna="pre", lado=side(r, "recebe", "paga"), tipo="pre", notional=size, taxa=br_percent(r["TAXA"]), inicio=start)
            out.add("pernas.csv", trade=r["ID"], perna="cdi", lado=side(r, "paga", "recebe"), tipo="cdi", notional=size, inicio=start,
                    acumulado=br_number(r["FATOR_DI"]) if r["FATOR_DI"] else None)
            dates = schedule(start, end, 6)
            for leg in ("pre", "cdi"):
                for day, amount in zip(dates, amortization("bullet", size, start, dates)):
                    out.add("fluxos.csv", trade=r["ID"], perna=leg, data=day, amortizacao=amount)
        else:  # um produto novo nunca passa em silencio
            raise ValueError(f"{r['_linha']}: produto {r['PRODUTO']} em {r['MOEDA']} ainda nao tem adapter")


def main(src, dest):
    out = Folder(dest)
    market(src, out), credit(src, out), trades(src, out)
    out.save()
    print(f"gravado em {dest}: {len(out.tables['trades.csv'][1])} trades")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
