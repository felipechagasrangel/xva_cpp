# Moedas sem curva de juros, e vol de câmbio por prazo

Código: [currency.hpp](../../include/qf/xasset/currency.hpp) e `ScalarRiskFactors::vol_shape` em [generic_mc.hpp](../../include/qf/xasset/generic_mc.hpp). Demonstração: `demo_moedas`.

> **Onde funciona:** no motor, em `calibrar_mercado`, na cotação e nas telas ([cotacao_intraday.md](../arquitetura/cotacao_intraday.md)), na rodada diária e na memória de cálculo. Em todos, só com `--currencies ARQ.csv`: sem ele, a única moeda é o dólar.

## 1. O problema

O câmbio XXXBRL precisa do drift `r_BRL − r_XXX`. Falta a curva de XXX. A saída é notar que o motor **não precisa da curva de juros do país**. Ele precisa do preço a termo do par, e é o termo que define o drift:

```
F(T) = S · P_XXX(T) / P_BRL(T)
```

A curva tirada do termo é a certa para apreçar o par, porque já traz a base da moeda e reproduz o preço do hedge. Uma curva de títulos do governo local não faz isso.

## 2. A ordem de escolha

| | O que existe | Conta | Função |
|---|---|---|---|
| 1 | Termo ou NDF contra o real | `f_XXX = f_DI − d ln F / dT` | `curve_from_forwards` |
| 2 | Termo ou NDF contra o **dólar** (o caso mais comum) | `f_XXX = f_USD + d ln F / dT`, com F em XXX por USD | `curve_from_usd_forwards` |
| 3 | Nada | `f_XXX = f_USD + diferença suposta` | `curve_over_usd` |

- **No caso 2**, a curva do dólar tem de ser a que apreça o USDBRL (cupom cambial). Com a SOFR, o par cruzado não fecha com o hedge.
- **No caso 3**, a diferença é premissa. Fontes, da melhor para a pior: juro básico ou título do país contra o americano; inflação esperada de lá menos a dos EUA; zero, se a moeda é atrelada ao dólar. A premissa pede aprovação e estresse.
- **NDF ou mercado local?** Em moeda com controle de capital, o termo offshore e o local divergem. Use o do mercado em que a mesa faz o hedge.
- **Não estime o drift pela história do câmbio.** Com vol de 15% e 5 anos de dados, o erro padrão do drift é 15%/√5 = 6,7% ao ano, maior que qualquer diferença de juros plausível.
- **Além do último termo**, o diferencial de juros do último trecho é mantido. É extrapolação, e o programa mostra até onde vai o dado.

## 3. Como a moeda entra no motor

A curva implícita entra com **vol zero**: a taxa de XXX é determinística, e a do DI continua estocástica. O par continua martingal (o teste confirma), sem nenhuma mudança no motor.

**O que se perde**, medido no dólar, que tem as duas versões (swap de 5 anos):

| Correlação entre a taxa do dólar e o câmbio | Erro no CVA de ignorar a vol da taxa |
|---|---|
| Histórica | 0,0% |
| −40% | −5,2% |
| Zero | −1,7% |
| +40% | +2,2% |

O 0,0% é coincidência: a variância da taxa e a covariância dela com o câmbio se cancelam. A regra prática é um erro de até 5% em 5 anos.

**Correlação.** Informe a do par com o USDBRL. As outras, se faltarem, passam pelo dólar: `ρ(par, Y) = ρ(par, USDBRL) · ρ(USDBRL, Y)`. Isso sempre dá uma matriz válida. Pôr zero no que falta não: a primeira versão fazia isso e o exemplo com EUR e MXN dava matriz impossível.

**Vol.** Sem opção de XXXBRL, use a relação do par cruzado (`cross_vol`): `σ² = σ²_USDBRL + σ²_USDXXX − 2ρ σ_USDBRL σ_USDXXX`.

## 4. O risco do drift já sai do motor

O delta na curva implícita é a sensibilidade à premissa, sem simular de novo. Swap de 5 anos, R$ 10 milhões, dados inventados:

| Par | Origem | Recebe | CVA | Se a taxa da moeda for 1 pp maior |
|---|---|---|---|---|
| EURBRL | termo contra o real | moeda | 146.972 | −30.412 (−21%) |
| MXNBRL | termo contra o dólar | moeda | 74.333 | −20.177 (−27%) |
| CLPBRL | premissa | moeda | 103.921 | −23.352 (−22%) |
| CLPBRL | premissa | CDI | 29.453 | +10.383 (+35%) |

Errar a taxa em 1 ponto muda o CVA em 20% a 35%. Isso é bem mais que o erro da vol da taxa (5%). **O esforço deve ir para achar um termo**, não para modelar a vol da curva. A tela do trader mostra esse número para cada moeda da cotação.

## 5. Como rodar

```powershell
build/Release/calibrar_mercado.exe data/mercado_2026-12-23.txt data/market_history.csv --quotes data/implied_vols_ilustrativo.csv --currencies data/moedas_ilustrativo.csv -o out/mercado_moedas.txt
```

```powershell
build/Release/demo_moedas.exe
```

O CSV de moedas tem uma linha por dado, e as colunas estão explicadas em [moedas_ilustrativo.csv](../../data/moedas_ilustrativo.csv) e em `currency.hpp`:

```
moeda,item,chave,valor
MXN,usd_spot,,18.40
MXN,usd_forward,1,19.10
MXN,vol,,0.14
MXN,corr,USDBRL,0.45
```

`vol_hist`, opcional, é a vol histórica do par, para o PFE. Sem ela, o PFE usa `vol`.

Vol por prazo de um par novo vai no arquivo de opções, como `SPOT,MXNBRL,1,,0.14`.

## 6. Vol de câmbio por prazo

A vol do ativo no motor é `σ(t) = vol · vol_shape(t)`, constante entre dois vencimentos cotados. A calibração resolve uma faixa por vez (bootstrap), já descontando a parte dos juros. As cinco cotações ilustrativas agora fecham exatas:

| Vencimento | Cotada | Faixa do motor |
|---|---|---|
| 3 meses | 14,0% | 14,01% |
| 6 meses | 14,5% | 14,94% |
| 1 ano | 15,0% | 15,13% |
| 2 anos | 15,8% | 15,60% |
| 3 anos em diante | 16,5% | 16,00% |

- **Quanto.** O ajuste quanto da curva do dólar usa a vol do câmbio, então o drift dela também muda por faixa. Esquecer isso quebraria o martingal.
- **Vega.** `resultado.vcva.sigma[ativo][faixa]` é a vega por faixa, e `scalar[ativo]` a do nível (todas as faixas juntas). O explain diário também abre por faixa.
- **Vol constante** continua valendo quando `vol_shape` está vazio, com os mesmos números de antes.
- **`--fx-expiry`** volta ao comportamento de uma vol só, que fecha um vencimento.
- **Depois da última opção** vale a última faixa. É extrapolação.

## 7. O que os testes verificam

[test_fx.cpp](../../tests/test_fx.cpp), 20 checagens:

- em 9 produtos (swap, opção, SOFR a termo, reset, três asiáticas), a vega por faixa é igual por três caminhos: híbrido, fita e bump;
- opção hoje igual a Black com a vol média das faixas;
- o valor descontado de 1 dólar e de 1 peso futuros é martingal;
- os termos cotados contra o real e contra o dólar voltam exatos;
- a sensibilidade à taxa da moeda é igual ao bump.
