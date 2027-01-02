# Cap e floor de juros

Código: `RateOption` e `GenericFloatLeg` em [trades.hpp](../../include/qf/xasset/gmc/trades.hpp), `rate_variance` em [engine_vol.hpp](../../include/qf/xasset/gmc/engine_vol.hpp) e `caplet_value` em [engine_price.hpp](../../include/qf/xasset/gmc/engine_price.hpp). Testes: `tests/test_cap_floor.cpp` e `tests/test_cap_floor.py`.

> **Em uma frase:** no HJM gaussiano, cap e floor têm fórmula fechada exata, então não precisam de AMC nem de simulação dentro da simulação.
> **Limite principal:** não há smile de juros. Na opção de CDI de poucos meses, o prêmio sai certo, mas a exposição fica um pouco baixa (§5).

## 1. O contrato

Um **cap** é um teto: em cada período, quem comprou recebe o que a taxa passar do strike. Um **floor** é o piso. Cada período é uma opção separada (caplet ou floorlet), paga no fim dele:

    pagamento em E = N · max( ±(R − K'), 0 )

| Produto | R | K' |
|---|---|---|
| CDI | o CDI acumulado no período | `(1 + strike)^(anos do período)` |
| SOFR diária (1D) | a SOFR acumulada no período | `1 + strike · alfa` |
| Term SOFR | `1 + taxa · alfa`, fixada 2 dias antes do início | `1 + strike · alfa` |

- Com **um pagamento só, no vencimento**, o cap de CDI é, em essência, uma opção de IDI: o que importa é o CDI acumulado até lá.
- O cap de Term SOFR pula o primeiro período, cuja taxa já é a de hoje.
- Cap comprado e floor vendido no mesmo strike valem um swap. É a primeira conta a fazer num número novo:

      cap − floor = swap que recebe CDI e paga pré

## 2. A fórmula

Vista da data t, a taxa do período é lognormal com variância **conhecida**. Isso basta para usar Black:

    V(t) = P(t,E) · [ F · N(d1) − K' · N(d2) ]        F = P(t,S) / P(t,E)

É exata mesmo com o desconto aleatório, porque F é martingal na medida de E. Em dólar, multiplica-se pelo câmbio de t e desconta-se pelo cupom cambial; F sai da curva da SOFR.

**De qual curva é a vol, na SOFR.** Se ela anda colada no cupom, a do cupom. Se tem vol própria, a dela, e é o que se quer para cap e floor: no exemplo medido, a diferença foi de 28% no prêmio ([números](taxas_flutuantes.md#a-sofr-anda-sozinha-ou-colada-no-cupom)). A correlação com o cupom e com o câmbio entra no drift da simulação, e não na fórmula.

**A variância** é a soma, passo a passo, de quanto o choque mexe em `∫ f` entre S e E:

    var(t) = Σ_m  dt · Σ_kl  a_k ρ_kl a_l        a_k = carga até E − carga até S

| | Até quando a variância soma |
|---|---|
| Term SOFR | até o fixing. Depois, o pagamento é número conhecido |
| CDI e SOFR 1D | até o **fim** do período, porque a taxa ainda está sendo formada |

Dentro do período, o que já acumulou abate o strike: `K' / acumulado`. Só o resto continua aleatório.

Na Term SOFR, a soma usa os mesmos passos da simulação. No CDI e na SOFR 1D, ela inclui também o que a taxa anda dentro do mês, que a grade não simula (§5).

## 3. O que muda no XVA

- **Opção comprada** só tem valor positivo: há CVA e não há DVA. **Vendida**, o contrário.
- Com o prêmio pago à vista e um pagamento só, a exposição média é o prêmio, em todas as datas. Serve de teste: `EPE(t) = prêmio`.
- Comprada sem CSA custa FVA: pagamos o prêmio e financiamos o ativo até o fim.

**Riscos:** DV01, câmbio e vega de juros por fator e tenor saem do AAD na mesma rodada.

**PFE:** os cenários usam a vol histórica e o preço da opção continua com a implícita, como nas outras opções ([calibracao_e_medidas.md](calibracao_e_medidas.md)).

**No dia a dia:** `age` acumula o CDI ou a SOFR do período corrente e guarda a Term SOFR quando ela fixa. O explain fecha sem resíduo.

## 4. Para replicar sem AAD

1. Calcule a tabela `var` uma vez por opção e por data da grade, antes dos cenários. Ela não depende do cenário.
2. Em cada cenário e data, monte `F` com as curvas que o HJM já simulou e aplique Black.
3. Term SOFR: guarde `F` na data do fixing. Daí em diante, o pagamento é fixo.
4. Vega por bump: a tabela tem de ser refeita com a vol nova. Mexer só nos cenários dá vega errada.

O custo é o de avaliar algumas exponenciais e duas normais por período, não o de outra simulação.

**Conferências**, na ordem em que acham erro mais rápido: paridade com o swap em cada cenário, `EPE = prêmio`, e a opção contra o contrato simulado (acumula, exerce, desconta).

## 5. Limites medidos

### O mês que a grade não vê

Na simulação, a taxa de cada mês fica travada quando ele começa. O CDI acumulado anda todo dia, então falta variância. Para um período de `n` meses que começa hoje, com vol paralela:

    prêmio sem correção / prêmio certo ≈ √[ (n−1)(2n−1) / (2n²) ]

O motor corrige isso **na fórmula**: soma a variância em tempo contínuo no lugar da soma mensal (`GenericConfig::intramonth`, ligado). Vale para CDI e SOFR 1D, em todas as datas e cenários. A Term SOFR não precisa: ela fixa antes de o período começar.

Prêmio no dinheiro, em % do valor em tempo contínuo, vol de 1,5% ao ano:

| Período do CDI | Sem correção | Com correção |
|---|---|---|
| hoje a 1 mês | 0% | 100% |
| hoje a 3 meses | 74,5% | 100% |
| hoje a 6 meses | 87,4% | 100% |
| hoje a 1 ano | 93,7% | 100% |
| hoje a 5 anos | 98,8% | 100% |
| daqui a 1 ano, por 6 meses | 98,3% | 100% |

**O que sobra: a exposição.** Os cenários continuam sem andar dentro do mês. A opção comprada deveria ter exposição média igual ao prêmio, e fica abaixo:

| Prazo, um pagamento só | EPE média / prêmio certo, sem correção | Com correção |
|---|---|---|
| 3 meses | 74,6% | 87,8% |
| 6 meses | 87,5% | 92,7% |
| 1 ano | 93,7% | 96,0% |
| 2 anos | 96,8% | 98,0% |
| 5 anos | 98,6% | 99,0% |

O CVA e o FVA dessas opções saem baixos mais ou menos nessa proporção. Num cap com vários pagamentos, o efeito fica no período em curso.

**Refinar só o passo de tempo não resolve.** O choque nunca mexe no balde do mês corrente, então 21 choques diários somam a mesma variância de um mensal. Seria preciso refinar também os baldes da curva ([guia_hjm_mensal §3.4](../arquitetura/guia_hjm_mensal.md#34-grade-não-uniforme)).

**Convenção de vol.** O tenor de `d` meses vale do meio de um mês ao meio do outro, que é a média do que a grade usa num passo. Abaixo de 1 mês e meio, usa-se a vol do tenor de 1 mês.

**Fora do modelo:**

- **Smile de juros.** `--smile` vale para câmbio, commodity e ação. Aqui, longe do dinheiro, o preço usa a vol no dinheiro. A distribuição do modelo é normal na taxa, e não lognormal.
- **Saltos do Copom.** A opção de CDI curta é quase uma aposta na próxima reunião, e o modelo espalha essa incerteza pelo mês.
- **Vol dependente da data.** A vol do motor depende só do tenor, então ele não acerta ao mesmo tempo qualquer conjunto de opções ([calibracao_hjm.md](calibracao_hjm.md)).
- **Lookback e atraso de pagamento** da SOFR.
- **Swaption, bermudana e swap cancelável.** As duas últimas pedem AMC.

O preço só é bom se a vol vier de opções. Com vol histórica, o cap sai pelo que o juro **já** oscilou, não pelo que o mercado cobra.

## 6. Usar

Na tela do Sales: **Cap e floor de juros**. O strike vazio é o do dinheiro, onde cap e floor valem o mesmo. Direto no motor:

```
product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx
cap_cdi,1,1e7,504,0.14,6M,,,,,,,
floor_sofr,-1,1e7,504,,3M,,,,,,,
```

Em `cap_cdi` e `floor_cdi`, `tenor` é o pagamento (`1M`, `3M`, `6M`, `12M` ou `end`). Em C++: `cdi_option` e `sofr_option`. Um collar são dois trades: cap comprado e floor vendido.

As carteiras sintéticas da rodada diária não têm caps. O motor, o explain e os fluxos os aceitam, com teste próprio.
