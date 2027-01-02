# Banco SQLite para os dashboards

```text
máquinas de cálculo → CSV por data e carteira → xva_db.py load → xva.db → dashboards e consultas
```

O CSV continua sendo a **fonte oficial**. O banco é uma cópia organizada para consulta: se estragar, apague e recarregue.

As máquinas não gravam no banco porque o SQLite aceita um escritor por vez, e o bloqueio de arquivo em pasta de rede é pouco confiável. Um único carregador escreve; os outros só leem.

## Uso diário

```powershell
py tools/xva_db.py load out/xva_store
```

```powershell
py tools/xva_dashboards.py out/xva.db --serve --open
```

Ou `py tools/xva_portal.py --open`, que junta estas telas com as de cotação.

A tela ao vivo tem um seletor de período e busca sensibilidades, exposição e trades só da data e carteira abertas. Recarregue a página para ver uma carga nova. Para mandar ou arquivar, gere dois HTMLs avulsos:

```powershell
py tools/xva_dashboards.py out/xva.db --last 22
```

## O que a carga garante

- **Só entra o que mudou.** Cada data tem um SHA-256 do conteúdo. Repetir o comando não faz nada; data alterada é trocada por inteiro.
- **Tudo ou nada.** Se um número não fecha, nenhuma data entra e o banco fica como estava.
- **Confere antes de gravar:** XVA de D-1 mais efeitos igual ao XVA de D, e previsto igual a sensibilidades vezes variações, fluxos somando o MtM, XVA por período somando o XVA e a escada do salto com o CVA oficial na linha do salto oficial. Também recusa coluna trocada, linha repetida, valor vazio e NaN.
- **Refazer D obriga a refazer D+1.** O explain de D+1 parte dos números de D. Se só D mudou, a carga recusa e diz qual data falta.
- **Carteira faltando gera aviso.** Se ontem havia 4 carteiras e hoje chegaram 3, a carga entra, mas avisa que os totais estão incompletos. Rode de novo quando a quarta terminar.
- **Banco antigo é atualizado na carga,** sem perder linhas. As telas pedem essa carga se o banco for de uma versão anterior.
- **Data que sai da pasta continua no banco.** Dá para arquivar CSVs antigos. Guarde-os: sem eles o banco não pode ser recriado.

## Tabelas

São as mesmas do [armazenamento](explain_diario.md#4-armazenamento), com `date` e `portfolio` na frente. Os dados de mercado, comuns a todas, ficam na carteira `mercado`. **Commodities e fixings** não pediram tabela nova. Em `market`, `moves` e `sensitivities`, a commodity aparece em três linhas: `spot` com o código (`BRENT`, em US$), `future` com `BRENT curva` (inclinação ao ano) e `spot_vol` com `BRENTBRL` (vol do preço em reais). A PTAX e os preços oficiais do dia ficam em `market` com `kind = 'fixing'`.

Além delas:

| Tabela | Uma linha por |
|---|---|
| `quotes`, `quote_trades` | cotação pedida; trade dela (`pair` só quando a moeda não é o dólar; `tenor` só em SOFR x CDI, `average_days` só nos asiáticos; `reference`, `joint`, `recovery` e `fx_jump` só com extinguisher; `client_fx_jump`, em `quotes`, é o salto do dólar no default do cliente) |
| `quote_versions`, `quote_percentiles` | cálculo da cotação: VAs incrementais; percentis do FVA |
| `quote_events` | pedido, ajuste, aprovação, recusa, desfecho com o cliente (`won`, `lost`). Cotação [excluída pelo admin](cotacao_intraday.md#excluir-cotações-perfil-admin) não entra em nenhuma tabela |
| `loads` | data carregada, com SHA-256 e horário |

E três visões que já aplicam o sinal do DVA:

| Visão | Conteúdo |
|---|---|
| `xva` | CVA, DVA, FVA, ColVA, MVA e total por data, carteira e netting set |
| `slippage` | realizado, previsto, slippage e convexidade por fator |
| `approvals` | FVA aprovado, média do modelo e a diferença |

> `measures` guarda também `fca` e `fba`, que já estão dentro do `fva`. Para totais, use a visão `xva`; somar `measures` direto conta o FVA em dobro.

## Consultas de exemplo

```sql
-- evolução do CVA de um netting set
SELECT date, cva FROM xva WHERE portfolio = 'CARTEIRA_1' AND netting_set = 'C1-NS2' ORDER BY date;

-- 10 maiores slippages de mercado de um trimestre
SELECT date, portfolio, netting_set, sum(slippage) AS s FROM slippage
WHERE effect IN ('delta', 'vol') AND date BETWEEN '2026-01-01' AND '2026-03-31'
GROUP BY date, portfolio, netting_set ORDER BY abs(s) DESC LIMIT 10;

-- quanto o trader cobra acima da média do modelo
SELECT trader, basis, count(*), avg(margin) FROM approvals GROUP BY trader, basis;

-- quanto se espera receber e pagar por mês, na última data
SELECT substr(pay_date, 1, 7) AS mes, indexer, sum(projected) FROM cashflows
WHERE date = (SELECT max(date) FROM runs) GROUP BY mes, indexer;

-- PTAX contra o fechamento, dia a dia
SELECT f.date, f.value AS ptax, s.value AS fechamento, 100 * (f.value / s.value - 1) AS dif_pct
FROM market f JOIN market s USING (date, factor) WHERE f.kind = 'fixing' AND s.kind = 'spot' AND factor = 'USDBRL';

-- uso do limite de crédito
SELECT netting_set, max(pfe) / pfe_limit AS uso FROM exposure JOIN limits USING (date, portfolio, netting_set)
WHERE date = (SELECT max(date) FROM runs) GROUP BY netting_set, pfe_limit ORDER BY uso DESC;
```

## Tamanho e tempo

Medido com 120 datas, 4 carteiras e 16 netting sets (1,06 milhão de linhas): banco de 110 MB, cerca de 1 MB por data. A primeira carga leva 9 s. O explain abre em 0,3 s com 3 meses e 0,5 s com as 120 datas. As sensibilidades são quase dois terços das linhas e crescem com netting sets × fatores × vértices: estime por aí o tamanho no trabalho.

## Para levar ao trabalho

- **Acesso.** O arquivo contém a média e os percentis do FVA de todas as cotações. Quem não pode ver o FVA antes da aprovação, como o Sales, não pode ter acesso a ele nem à tela ao vivo, que não tem login e só escuta na própria máquina.
- **Pasta local.** Deixe o `.db` em disco local, não em pasta de rede.
- **Banco corporativo.** Para muitos usuários ou máquinas, use SQL Server, Oracle ou Postgres no lugar do SQLite. O desenho não muda: CSV, um carregador, consulta. Trocam-se a conexão e detalhes do SQL (`WITHOUT ROWID`, `FILTER`).

Código: `tools/xva_db.py` (esquema, carga, conferência), `tools/xva_dashboards.py` (telas). Teste: `tests/test_xva_db.py`.

**Banco de uma versão anterior.** A leitura pede uma carga nova, e `xva_db.py load` acrescenta o que falta sem apagar nada. A versão 8 trouxe `runs.va_vols` e `runs.pfe_vols`, a origem da vol dos VAs e do PFE. A versão 9 trouxe a tabela `explain_files` e a visão `explain_terms`; a 10 pôs o hedge de câmbio no slippage dela. A versão 11 trouxe `quote_trades.pair` e `quote_events.premise`, os pares cuja taxa era premissa na hora da aprovação. A versão 14 trouxe `quote_trades.level2`, o segundo strike de collar e spread. A versão 15 trouxe `quote_trades.barrier` e `quote_trades.monitoring`. A versão 17 trouxe a tabela `default_jumps`, e a 18, a `capital`, as duas vazias nas rodadas antigas. A 19 trouxe o MVA: nas rodadas antigas ele fica **vazio**, e não zero, e o total delas não o inclui. A versão 16 trouxe `explain_files.theta`: nas rodadas antigas ele fica vazio, e `explain_terms` usa a regra antiga para elas ([quebra da série](../conceitos/theta_no_explain.md#7-como-replicar-em-outro-sistema)).

**Os termos da mesa** ([definições](explain_diario.md)) por carteira e dia. Em SQL, `cross` se chama `cross_term`, porque `CROSS` é palavra reservada:

```sql
SELECT date, portfolio, sum(delta), sum(explain_theta), sum(explain_market), sum(explain_pd), sum(explain_pos), sum(cross_term), sum(slippage)
FROM explain_terms WHERE measure = 'cva' GROUP BY date, portfolio;
```

No total dos VAs, a DVA entra com sinal trocado.
