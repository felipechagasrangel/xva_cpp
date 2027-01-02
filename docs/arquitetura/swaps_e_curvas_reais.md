# Swaps com fluxos e curvas reais

Dois temas: como cotar um swap longo com cronograma próprio, e de onde vêm as curvas de mercado usadas na cotação.

## Montar o swap na tela

Na tela do Sales, cada swap tem duas pernas, **Recebemos** e **Pagamos**, cada uma com o seu cronograma. As duas não precisam pagar nas mesmas datas.

1. Escolha um exemplo pronto, ou preencha indexador, início, vencimento, frequência e amortização.
2. A caixa de fluxos é preenchida sozinha: uma linha por pagamento, com **data e amortização em R$**.
3. Edite a caixa ou cole duas colunas do Excel. Valores como `R$ 1.000.000,00` são aceitos.
4. O rodapé diz quantos fluxos há e quanto falta para a amortização fechar com o notional.
5. Deixe a taxa de **uma** perna vazia para o motor achar a que zera o MtM.

| Perna | Paga em cada data E, com saldo N e período S→E |
|---|---|
| Pré | `N·((1+r)^τ − 1) + am`, com τ = dias úteis/252 |
| CDI | `N·(CDI^k·(1+s)^τ − 1) + am`, com k = % do CDI e s = spread |
| IPCA+ | `[N·((1+r)^τ − 1) + am]·I(E)/I(início)`: principal corrigido desde o início |
| IPCA+ reset | `N·((1+r)^τ·I(E)/I(S) − 1) + am`: a correção é paga a cada período |
| USD fixo | `[N·r·α + am]·USDBRL(E)`, com α = dias corridos/360 |
| SOFR | `[N·(SOFR + s·α) + am]·USDBRL(E)`, diária (1D) ou Term |

Regras:

- Datas sem pregão vão para o próximo dia útil (calendário da B3).
- Pernas em dólar: notional e amortizações em R$ são divididos pelo **câmbio do contrato**; vazio usa o spot.
- Swap já iniciado: a tela pede o acumulado até hoje. No CDI e no SOFR 1D, o do período corrente; no IPCA+, o desde o início; no Term SOFR, a taxa já fixada.
- Não há troca de principal no início. Até 400 fluxos por perna, e vencimento até o fim das curvas (cerca de 33 anos).

O `bp a.a.` da cobrança usa o **saldo devedor** em cada data, não o notional inicial.

## Curvas

O arquivo `data/mercado_AAAA-MM-DD.txt` vem do arquivo público "Taxas de Mercado para Swaps" da B3 (`TSaammdd.ex_`), publicado todo dia útil. As convenções estão no [Manual de Curvas](https://www.b3.com.br/data/files/F3/42/AE/8C/1942B9105B12E5A9AC094EA8/Manual%20de%20Curvas_V21.pdf).

| Curva | Código B3 | Uso |
|---|---|---|
| DI | PRE | desconto e projeção do CDI |
| DAP | DPL | cupom limpo de IPCA. Com a DI, projeta o índice |
| USD | DOC | cupom cambial limpo. Com a DI, projeta o dólar |
| SOFR | ZUS | só projeção |
| PTAX | PTX | só conferência: o dólar a termo do motor repete a da B3 com erro de até 2,6 bp |

Para outro dia (o arquivo sai depois do fechamento):

```powershell
py tools/mercado_b3.py 2026-12-23
```

A cotação e o portal usam o arquivo mais recente de `data/`. Para outro, `--market ARQUIVO`; para as curvas inventadas, `--market sintetico`. Reinicie o servidor depois de trocar. Os exemplos têm datas fixas e só aparecem com a curva de 23/12/2026.

**O que não é de mercado:**

- **Vols e correlações são históricas**, de 61 meses públicos em `data/market_history.csv`. No DAP só entram os prazos de 3 anos ou mais: nos curtos, o ruído dominava os fatores. Servem para o PFE. Para preço, gere o arquivo implícito com as suas opções ([como](../conceitos/calibracao_hjm.md)).
- **A SOFR sai colada no cupom,** com a vol dele. Para dar a ela vol própria, medida em curvas diárias, use `tools/vol_sofr.py` ([por quê e como](../conceitos/taxas_flutuantes.md#a-sofr-anda-sozinha-ou-colada-no-cupom)). Para cap e floor de SOFR, faz muita diferença.
- **As carteiras e os spreads de crédito continuam sintéticos.** Os trades antigos também passam a ser avaliados nas curvas reais.
- **O calendário americano não é usado:** os períodos do SOFR seguem o brasileiro.
- **O índice de IPCA é contínuo:** hoje vale 1, sem pro-rata da projeção do mês nem defasagem específica do contrato.

## Os 15 casos

`tools/casos_swaps.py` monta 15 swaps **fictícios** (930 fluxos, de 5 a 25 anos): bullet, SAC, carência, amortização irregular, mensal, início no passado e no futuro, e pagamentos em datas diferentes. O preço de cada um é calculado em Python direto nos vértices da B3, sem passar pelo motor.

`tests/test_swaps.cpp` compara os dois:

| Checagem | Resultado |
|---|---|
| Motor sem vol × conta exata | até 0,95 bp do notional |
| Delta do híbrido = fita = bump; vega do híbrido = fita | erro relativo abaixo de 1e-7 |
| Média do MtM descontado = V(0) | dentro de 1,5 erro padrão |

O 0,95 bp vem da forward constante dentro de cada balde de 21 dias úteis.

Com vol, só dois casos mudam de preço: IPCA+ reset (6,5 bp) e início futuro (1 bp). É a **convexidade**: o índice reinicia numa data aleatória, e não basta a curva de hoje.

Código: `include/qf/xasset/swap.hpp` (pernas e leitura), `tools/swaps.py` (validação), `tools/calendario.py` (dias úteis e cronogramas), `tools/mercado_b3.py` (curvas).
