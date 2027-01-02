# CDI, SOFR e Term SOFR numa grade mensal

Três perguntas: como uma taxa diária anda se a simulação só para uma vez por mês, quanto isso erra, e o que muda entre SOFR diário e Term SOFR.

## 1. O valor se repete?

**A taxa se repete dentro do mês; o fator acumulado não.** Em cada nó mensal a curva forward é sorteada de novo. A taxa diária de todo o mês seguinte é a forward do primeiro balde da curva, e ela capitaliza dia a dia:

```text
A(t + n dias) = A(t) · e^{ f · n/252 }        f = forward do mês corrente, conhecida no início do mês
```

Capitalizar `n` vezes a mesma taxa diária dá exatamente esse exponencial, então não é preciso simular os dias.

| Mês | Forward do mês | CDI de cada dia do mês | Fator no fim do mês |
|---|---|---|---|
| 1 | 13,00% | 13,00% repetido 21 vezes | e^{0,1300/12} = 1,01089 |
| 2 | 13,45% (sorteada) | 13,45% repetido 21 vezes | 1,01089 · e^{0,1345/12} = 1,02229 |
| 3 | 12,80% (sorteada) | 12,80% repetido 21 vezes | 1,02229 · e^{0,1280/12} = 1,03325 |

No código é uma linha de `advance`, em [engine_simulation.hpp](../../include/qf/xasset/gmc/engine_simulation.hpp): `lnB[i+1] = lnB[i] + f[mes] * dt`.

**A grade diária do motor não muda isso.** `GridKind::Daily` mostra a exposição entre os meses, mas a forward é constante dentro do balde de 21 dias nas duas grades. Nas datas mensais, o MtM é o mesmo (testado em `tests/test_float.cpp`).

## 2. Quanto se perde

- **Preço em `t = 0`: nada.** A conta que capitaliza é a mesma usada no desconto, e os títulos que vencem nas datas da grade são reprecificados exatamente.
- **Exposição: pouco.** Falta só o movimento da taxa *dentro* do mês.

Medido à parte, num modelo de um fator (vol de 1,4% a.a., 40 mil cenários, os mesmos sorteios), contra a taxa andando continuamente. Swap pré × CDI de 5 anos, cupom semestral:

| | Taxa travada no mês | Taxa andando todo dia | Diferença |
|---|---|---|---|
| Exposição positiva média | 121,6 bp | 122,0 bp | −0,4% |
| Exposição negativa média | 120,3 bp | 120,5 bp | −0,1% |
| Desvio do MtM no 6º mês | 339,9 bp | 343,9 bp | −1,2% |
| Desvio do juro acumulado em 6 meses | 25,0 bp | 28,6 bp | −13% |

O juro acumulado erra mais, mas pesa pouco no MtM: quem manda é a reprecificação dos fluxos futuros, igual nos dois casos.

Quando desconfiar: trades de poucos meses, ou produtos cujo payoff *é* o juro acumulado (opção de IDI: ali o preço é corrigido na fórmula, ver [cap_floor §5](cap_floor.md#5-limites-medidos)). O modelo também não tem saltos nas reuniões do Copom e do Fomc, e isso a grade diária não resolveria: o salto precisa entrar no modelo.

## 3. SOFR diário × Term SOFR

| | SOFR (`tenor = "1D"`) | Term SOFR (`"1M"`, `"3M"`, `"6M"`, `"12M"`) |
|---|---|---|
| O que é | taxa diária, capitalizada no período | uma taxa única para o período inteiro |
| Quando se conhece | só no fim | antes do início (aqui, 2 dias úteis) |
| Pagamento | `N · (∏(1 + r_i d_i/360) − 1)` | `N · L · d/360` |
| Risco de taxa no período corrente | o juro passado já está fixo; o futuro segue o mercado | cupom conhecido: resta o risco do desconto |

**Antes do fixing os dois têm o mesmo valor:**

```text
V(t) = X(t) · P_f(t,E) · N · ( P_p(t,S)/P_p(t,E) − 1 )

X  câmbio      P_f  desconto em dólar (cupom cambial)      P_p  curva da SOFR      [S,E] período
```

A razão `P_p(t,S)/P_p(t,E)` é o fator de juros esperado de `S` até `E`. Depois do fixing:

- **Term:** a razão congela no valor de `t_fix`. O motor grava esse número por cenário e o usa até o pagamento.
- **1D:** a razão vira `B_p(t)/B_p(S) · 1/P_p(t,E)`: o que já capitalizou vezes o que falta. O motor carrega uma conta `B_p` por curva de projeção.

**Exemplo.** Período de 3 meses, N = US$ 1 milhão. No fixing a curva dá `P(S)/P(E) = 1,0100`: Term paga US$ 10.000. No meio do período os juros sobem, e a SOFR capitalizada termina em 1,0112: a perna 1D paga US$ 11.200, e a Term continua em 10.000.

Num período só, a diferença é pequena: até 0,5% do valor da perna nos testes, com períodos de 6 meses.

### Como usar

```cpp
// recebe SOFR + 0,20%, paga CDI, 3 anos
sofr_vs_cdi("A", "SOFR", "USDBRL", "1D", 0.0020, 3.0, usd, brl, true);   // diário, paga a cada 6 meses
sofr_vs_cdi("B", "SOFR", "USDBRL", "3M", 0.0020, 3.0, usd, brl, true);   // Term 3M, paga a cada 3 meses
```

Amortização, início no passado, juro já acumulado (`accrued`) e taxas já fixadas (`fixings`) ficam em `GenericFloatLeg`. O explain diário grava os fixings sozinho ao virar a data. Na tela de cotação, o produto é **SOFR x CDI**, com o campo **Tenor**.

### A SOFR anda sozinha ou colada no cupom

O dólar tem duas curvas aqui: o cupom cambial (`USD`), que desconta, e a `SOFR`, que projeta. Há dois jeitos de simular a segunda:

| | Colada | Com vol própria |
|---|---|---|
| Como se pede | `derived_curve("SOFR", "USD", diferencas)` | `give_own_vol(m, "SOFR", vols)`, mais a correlação dos fatores `SOFR#0`, `SOFR#1`... |
| Forward da SOFR | cupom + diferença que não se mexe | tem os próprios fatores |
| Vol e correlação | as do cupom, e correlação 1 | as dela |
| MtM de hoje dos swaps | igual | igual |
| Cap e floor de SOFR | saem com a vol do **cupom** | saem com a vol da **SOFR** |

Colada é mais simples, e basta para swap. Para cap e floor o erro é grande. Cap de SOFR de 5 anos, strike 4,5%, R$ 100 milhões, cliente A sem CSA, curvas de 28/12/2026:

| Vol do cupom usada | SOFR colada | SOFR com vol própria (74 bp na taxa de 5 anos) |
|---|---|---|
| 106 bp | prêmio 2.810 mil, CVA 70 mil, FVA 83 mil | prêmio 2.017 mil, CVA 50 mil, FVA 59 mil |
| 61 bp | prêmio 1.797 mil, CVA 42 mil, FVA 50 mil | prêmio 2.038 mil, CVA 51 mil, FVA 60 mil |

Leia por coluna: colada, o preço do cap depende da vol de **outra** curva. Com vol própria, quase não muda. No swap SOFR × CDI de 5 anos o CVA muda 0,5% quando recebemos SOFR e 3,4% quando pagamos: ali quem manda é o câmbio.

**O drift.** Quem desconta o fluxo é o cupom, então a forward da SOFR tem de ficar parada, em média, na medida do **cupom**, e não na dela:

```text
drift da SOFR no tenor T = vol_SOFR(T) · ρ · ( soma das vols do cupom até T )  −  vol_SOFR(T) · ρ · vol do câmbio
                           └── troca de medida: quem desconta é o cupom ──┘      └── quanto: numerário em reais ──┘
```

É o HJM de sempre com uma troca: a soma até T é a da curva que desconta. Se as duas curvas têm a mesma vol e correlação 1, volta a ser o drift da colada, e os cenários são os mesmos (testado). Código: `drift_of`, em [engine_vol.hpp](../../include/qf/xasset/gmc/engine_vol.hpp).

**O que se ignora.** Esse drift acerta a forward de cada mês. Num período de vários meses sobra uma convexidade, que o preço não inclui. Medida com números inventados (SOFR com 80% da vol do cupom e correlação 0,75): 0,03 bp na taxa num período de 3 meses daqui a 10 anos, e 0,11 bp num de 12 meses.

**De onde vem a vol.** [tools/vol_sofr.py](../../tools/vol_sofr.py) mede vol e correlação em curvas diárias e grava um mercado novo:

```powershell
py tools/vol_sofr.py MERCADO.txt PASTA_DIARIA SAIDA.txt
```

A pasta tem um CSV por dia, como o de `mercado_b3.py --vertices`. É vol **histórica**: serve para o PFE e, na falta de cotação, para o preço. Com vols de caps de SOFR do mercado, troque só as linhas `vol SOFR` do arquivo. No arquivo, `projection SOFR USD` diz que a SOFR só projeta e a `USD` desconta.

`calibrar_mercado` não tem história de SOFR. Rode primeiro o `calibrar_mercado`, e o `vol_sofr.py` na saída dele. Se houver um arquivo para os VAs e outro para o PFE, passe os dois: vol própria em um só é erro.

### O tenor muda o XVA?

Recebe SOFR × paga CDI, R$ 30 milhões, 3 anos, ao par, cliente novo A, sem CSA (mercado sintético):

| Tenor | Pagamento | CVA (R$) | FVA (R$) |
|---|---|---|---|
| 1D | 6 meses | 94.091 | 104.430 |
| Term 6M | 6 meses | 94.067 | 104.412 |
| Term 1M | 1 mês | 102.222 | 115.620 |
| Term 3M | 3 meses | 98.925 | 111.123 |
| Term 12M | 12 meses | 84.588 | 91.061 |

Compare as duas primeiras linhas: com a mesma frequência de pagamento, trocar SOFR diário por Term quase não muda nada. **O que muda o XVA é a frequência**, que aqui acompanha o tenor nas duas pernas: o CDI que devemos acumula mais rápido que a SOFR que recebemos; quanto mais raro o pagamento, mais devemos entre as datas, e menor é a nossa exposição.

## 4. O que não está modelado

- **Risco de base Term × diário.** As duas usam a mesma curva. O spread de base que o mercado cobra entra como spread do trade, sem volatilidade própria.
- **Convexidade.** O período precisa ter o tamanho do tenor. Term 3M paga a cada 6 meses, por exemplo, é recusado com erro, em vez de sair com preço errado.
- **Convenções finas.** Sem lookback, lockout ou atraso de pagamento. ACT/360 é aproximado por `365/360` sobre a contagem de 252 dias (campo `basis`).
- **Floor em zero embutido** na perna flutuante de um swap. Cap e floor avulsos existem: [cap_floor.md](cap_floor.md).
- **Vol dos baldes curtos.** O adjunto (deltas e vegas) é exato para este modelo, mas não vê o movimento dentro do mês.

- **Convexidade da SOFR com vol própria** em períodos de vários meses: ver o tamanho em §3.

Código: `GenericFloatLeg` em [trades.hpp](../../include/qf/xasset/gmc/trades.hpp), `compile_float` em [engine_compile_trades.hpp](../../include/qf/xasset/gmc/engine_compile_trades.hpp) e `log_growth` em [engine_price.hpp](../../include/qf/xasset/gmc/engine_price.hpp); `age` em `explain.hpp`. Testes: `tests/test_float.cpp`, `tests/test_sofr_vol.cpp` e `tests/test_vol_sofr.py`.
