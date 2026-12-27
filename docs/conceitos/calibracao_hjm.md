# Calibração do Monte Carlo HJM

O motor de [generic_mc.hpp](../../include/qf/xasset/generic_mc.hpp) recebe curvas, vols e correlações prontas. Este documento mostra de onde sai cada número e como o módulo [hjm_calibration.hpp](../../include/qf/xasset/hjm_calibration.hpp) os produz. A teoria das duas medidas está em [calibracao_e_medidas.md](calibracao_e_medidas.md), que calibra o Hull-White de 1 fator do motor antigo.

## 1. O que se calibra e o que não se calibra

| Parâmetro | De onde sai | Função |
|---|---|---|
| Curvas de hoje, câmbio de hoje | Mercado do dia. Entram direto | — |
| Formato dos fatores (PCA) | História das curvas | `estimate_history` |
| Correlação entre fatores | História | `estimate_history` |
| **Nível da vol de juros** | Opções (IDI, caplet, swaption) | `calibrate_implied` |
| **Vol do câmbio** | Opções de câmbio, descontada a parte dos juros | `calibrate_implied` |
| Drift | Não se calibra: a não arbitragem o obtém da vol | motor |
| Hazard por prazo | CDS ou spread de título | `bootstrap_cds`, em [credit.hpp](../../include/qf/xasset/credit.hpp) |
| CIR do crédito (kappa, theta, sigma, rho) | Série de hazard da contraparte | `estimate_cir` |

**Qual vol usar:** PFE mede risco no mundo real e usa a vol **histórica**. CVA e FVA são preços e usam a vol **implícita** onde houver opção. Sem opção, fica a histórica, e o programa avisa.

## 2. Como rodar

```powershell
build/Release/calibrar_mercado.exe data/mercado_2026-12-23.txt data/market_history.csv --quotes data/implied_vols_ilustrativo.csv -o out/mercado_xva.txt
```

A saída é um arquivo de mercado comum, aceito por todo programa que lê `mercado_*.txt` (`demo_hull_white`, `demo_quote --market`). Sem `--quotes`, sai o mercado com vol histórica, para PFE.

**Para a cotação usar as duas vols,** grave a implícita em `data/implicito_DATA.txt`, com a mesma data do `data/mercado_DATA.txt`. Os VAs passam a usar uma e o PFE a outra ([detalhes](../arquitetura/cotacao_intraday.md)). Não grave a implícita com o nome `mercado_...`: esse é o do PFE, e o programa recusa vol implícita nele. A linha `vols historica` ou `vols implicita` do arquivo diz de onde ela veio.

> Com `--currencies`, gere os dois arquivos com as mesmas moedas. Um par que só exista em um deles é erro.

| Opção | Efeito |
|---|---|
| `--from`, `--to` | Janela da história. Por padrão, tudo até a data do mercado |
| `--half-life 1` | Uma observação de 1 ano atrás pesa metade da de hoje |
| `--obs-per-year 12` | Fixa a anualização. Por padrão, conta as datas |
| `--fx-expiry 5` | Uma vol de câmbio só, a que fecha o vencimento mais próximo de 5 anos. Por padrão, vol por prazo |
| `--currencies ARQ.csv` | Acrescenta moedas sem curva própria ([moedas_sem_curva.md](moedas_sem_curva.md)) |

## 3. Passo 1: a história dá o formato

1. Cada curva vira forwards constantes entre vértices.
2. Calcula-se a covariância das variações mensais, anualizada.
3. A PCA separa essa covariância em fatores: nível, inclinação e curvatura.
4. O choque de cada fator em cada mês é a projeção da variação da curva no fator. A correlação entre esses choques, o câmbio e o IPCA é a matriz do motor.
5. Se a matriz não for válida, os autovalores negativos são cortados e o programa mostra quanto mudou.

Com os 60 meses do projeto, 3 fatores explicam 95% da variância do DI. **Cada vol tem erro padrão de 9%**, porque são só 60 observações. Com `--half-life 1` sobram 33 efetivas e o erro vai a 13%: reagir mais rápido custa precisão.

## 4. Passo 2: as opções dão o nível dos juros

A vol do motor depende só do **tenor**. Uma opção de 3 anos sobre a taxa de 3 meses acompanha a mesma forward enquanto o tenor dela cai de 3 anos a zero. A vol dessa opção é, então, a média da vol nesses tenores:

```
vol_N² · T = h Σ_{l<e} | (1/n) Σ_{j=e}^{e+n−1} s[·][j−l] |²        e = T/h, n = prazo da taxa / h
```

A vol calibrada é a histórica vezes um multiplicador por tenor:

```
s[k][d] = g(d) · hist[k][d]
```

O mesmo `g` vale para todos os fatores, então a correlação entre tenores continua a da história. Isso é uma escolha: a opção de uma taxa só não informa correlação.

**Resultado com as vols ilustrativas** (as do arquivo são inventadas):

| Opção de DI | Cotada | Modelo, vol histórica | Modelo calibrado |
|---|---|---|---|
| 6m x 3m | 230 bp | 127 bp | 230 bp |
| 1y x 3m | 215 bp | 167 bp | 215 bp |
| 2y x 3m | 195 bp | 198 bp | 195 bp |
| 3y x 3m | 180 bp | 199 bp | 180 bp |
| 5y x 3m | 160 bp | 190 bp | 160 bp |

### A armadilha do zigue-zague

A primeira versão punha os nós de `g` no **fim** do prazo de cada opção. O multiplicador saiu 1,78 → 0,00 → 1,30 → 0,00 → 1,25, e as opções nem fechavam. Cada cotação fixa a *média* de um trecho. Com o nó na ponta, um trecho alto obriga o seguinte a compensar, e o erro cresce. Com o nó no **meio** do trecho saiu 2,01 → 0,75 → 0,78 → 0,71 → 0,71, e tudo fecha. Olhe sempre o multiplicador, e não só o erro do ajuste.

### Depois da última opção

Além da última cotação, `g` fica constante. Com opções até 5 anos e carteira de 20, **três quartos da vol são extrapolação**: o multiplicador 0,71 vale até o fim da curva. Se houver swaption ou opção longa, cote-a. Senão, trate o nível longo como premissa a aprovar.

## 5. Passo 3: o câmbio, descontados os juros

O câmbio a termo também se mexe com as duas curvas:

```
vol² · T = h Σ_{l<e} | h S_DI[e−1−l] − h S_USD[e−1−l] + σ e_X |²        S_d = s[1] + … + s[d]
```

A vol cotada (3 anos: 16,5%) já inclui a parte dos juros. Colocar 16,5% direto no motor contaria essa parte duas vezes. Por isso os juros são calibrados primeiro.

O motor aceita vol de câmbio **por prazo**: uma vol para cada trecho entre dois vencimentos cotados, e os cinco fecham exatos. Detalhes em [moedas_sem_curva.md §6](moedas_sem_curva.md), que também mostra o que fazer com moedas sem curva de juros. Com `--fx-expiry` volta-se a uma vol só, a que fecha o vencimento escolhido.

## 6. Quanto isso muda o XVA

As mesmas curvas, a mesma carteira e os mesmos sorteios (20 mil cenários), em R$:

| Netting set | CVA, vol histórica | CVA, vol das opções | FVA, histórica | FVA, das opções |
|---|---|---|---|---|
| Pré 10y | 44.068 | 34.048 (−23%) | 13.903 | 11.152 (−20%) |
| Curva 2y x 10y | 34.597 | 24.973 (−28%) | 8.572 | 5.860 (−32%) |
| USD x CDI 5y | 94.020 | 104.239 (+11%) | 46.250 | 49.111 (+6%) |
| IPCA x CDI 15y | 375.551 | 375.295 (0%) | 208.528 | 208.414 (0%) |

As vols das opções são inventadas, então o sinal não é conclusão. A ordem de grandeza é: a calibração pesa mais que o erro do Monte Carlo.

## 7. Vega por cotação

O motor dá a vega por fator e tenor. A mesa se protege com opções, então quer a vega **por cotação**. `quote_vegas` recalibra com cada cotação um pouco acima e abaixo e multiplica a mudança das vols pela vega do motor. Não simula de novo. O teste compara com recalibrar e simular outra vez: diferença de 0,08%.

```cpp
auto v = quote_vegas(historico, cotacoes, resultado.vcva);   // v[i]·1e-4 = R$ por 1 bp na cotação i
```

## 8. Crédito estocástico

`estimate_cir` ajusta `dy = kappa (theta − y) dt + sigma √y dW` por regressão e mede a correlação com o fator de juros. `sigma` e `rho` saem bem com poucos anos. **`kappa` não**: em amostra curta ele sai alto demais, então compare com `kappa_se` e, na dúvida, fixe-o. O projeto não tem série de hazard; o teste usa uma simulada.

## 9. No trabalho

Escreva um `HistorySpec` com as colunas de vocês. O prefixo e o prazo em anos formam o nome (`PRE_0.25`). Se a base já guarda forwards, use `forwards = true`: a coluna é a forward contínua do período que termina naquele prazo.

Rotina sugerida:

1. **Todo mês:** refazer a história (formato e correlação). Muda devagar e tem erro grande.
2. **Todo dia:** recalibrar o nível às opções. Leva milissegundos.
3. **Conferir** antes da rodada noturna: erro de cada cotação, multiplicador liso e matriz de correlação sem correção grande.

## 10. O que os testes verificam

[test_hjm_calibration.cpp](../../tests/test_hjm_calibration.cpp), 21 checagens:

- a PCA bate com a do script Python `mercado_b3.py`, feita à parte, nas três curvas;
- 200 anos simulados com parâmetros conhecidos devolvem esses parâmetros;
- as fórmulas das seções 4 e 5 batem com a vol medida em 40 mil cenários do próprio motor;
- calibrar a preços do modelo devolve o modelo.
