# 11. Entendendo o Adjoint Híbrido (e os outros conceitos do `generic_mc`)

Este capítulo parte do ponto em que você já entende a ideia básica de AAD: **ativar variáveis na fita, rodar a conta para frente e aplicar a regra da cadeia para trás**.

O objetivo é traduzir, com exemplos pequenos e contas à mão, os conceitos novos que aparecem em [`generic_mc.hpp`](../../include/qf/xasset/generic_mc.hpp):

- o que é **adjoint híbrido** (e por que ele foi **26× mais rápido** e usou **63× menos RAM** que a fita completa);
- o que é o truque da integral acumulada **`G_c(m)`**;
- por que o CSA precisa de **duas passadas** e da **varredura reversa escalar**;
- por que o **MTA** quebra a derivada por caminho (e por que um bump minúsculo engana);
- **quais VAs** o código calcula hoje e **como o CSA deveria entrar em cada VA**.

---

## 1. O que a fita completa faz de desperdício

Na fita completa (*FullTape*):

1. Você põe `f0` e `S0` na fita como `aad::Number`.
2. Durante a simulação de um caminho, **cada operação** de evoluir 300 tenors, multiplicar a matriz de Cholesky, calcular `ln S`, `exp`, `df`, `MtM` e `CSA` vira um nó de **40 bytes** na fita.
3. Na volta, o computador percorre milhões de nós para trás só para aplicar a regra da cadeia — e **a maioria desses nós tem derivada local igual a `1`!**

Olhe o que acontece com uma curva HJM gaussiana em um passo:

```
f(t, T) = f0(T) + drift(t, T) + ruído(t, T)
```

O `drift` e o `ruído` **não dependem de `f0(T)`**! Então, quando você deriva em relação a `f0(T)`:

```
d f(t, T) / d f0(T) = 1
```

Na fita completa, o computador gravou milhares de somas `f[j] = f[j] + inc[j]` e `W = L * z` — gastando GBs de RAM e dezenas de segundos — só para, na volta, **multiplicar o adjunto por `1` o tempo inteiro**!

Com um ativo GBM acontece exatamente a mesma coisa:

```
ln S(t) = ln S0 + drift(t) + ruído(t)
```

Como o drift (mesmo no FX, onde é `r_dom − r_for`) e o ruído **não dependem de `S0`**, vale:

```
d ln S(t) / d ln S0 = 1
```

---

## 2. O que é "adjoint híbrido" em uma frase

> **Adjoint híbrido = aplicar a mesma regra da cadeia do AAD, mas usando à mão as derivadas fáceis (analíticas), sem gravar o trabalho pesado na fita.**

A palavra **híbrido** significa misturar:
- a **ideia algorítmica** do modo reverso (andar de trás para frente acumulando adjuntos, igual à fita); com
- **fórmulas analíticas simples** nas partes onde a derivada é óbvia (`d(e^x)/dx = e^x`, `df/df0 = 1`, `d ln S / d ln S0 = 1`).

### Exemplo minúsculo à mão (um único fluxo)

Suponha um fluxo fixo `a = 100`, pago em `T = 2` anos, descontado a uma taxa `r(t) = r0 + choque`:

```
V = a · exp(−r(t) · T)
```

Suponha que hoje `V = 85`. Queremos `dV / dr0`.

**Jeito 1 — Fita completa (`FullTape`):**
1. Cria nó `r0`
2. Cria nó `r = r0 + choque` (derivada local `1`)
3. Cria nó `u = -T * r` (derivada local `-T`)
4. Cria nó `P = exp(u)` (derivada local `P`)
5. Cria nó `V = a * P` (derivada local `a`)
6. Volta multiplicando tudo: `1 → a → a·P → -T·a·P → -T·V`.

**Jeito 2 — Adjoint escrito à mão (o que o `scatter` faz):**
Você já sabe de cabeça que `dV / dr = −T · V` e que `dr / dr0 = 1`.
Então você **não cria nenhum nó**: apenas executa uma linha em `double`:

```cpp
grad_r0 += peso_do_trade * (-T * V);
```

Resultado: **exatamente o mesmo número**, até a última casa decimal (no teste do projeto a diferença é `~1e-13`, puro arredondamento de ponto flutuante), mas:
- **zero** alocação de nós de 40 bytes;
- **zero** leitura/escrita aleatória na fita gigante;
- o custo de calcular **todos os 1.817 deltas ao mesmo tempo** é basicamente o custo de **precificar uma segunda vez** (~2× o tempo do XVA puro).

*(A **vega** também sai sem fita, mas precisa de uma ideia a mais: ver a seção 6.)*

---

## 3. O truque genial de `G_c(m)`: de 300 somas para 2 somas

Mesmo sem fita, ainda existiria um problema chato: um título `P(t_i, T_m)` depende de **todos** os baldes de forward `f0[j]` entre `t_i` e `T_m`!

Se `t_i = 1 ano` e `T_m = 25 anos`, há **288 baldes** no meio. Fazer um `for` de 288 adições para cada fluxo seria lento.

O truque em `generic_mc.hpp` resolve isso usando a **integral acumulada da curva inicial**:

```
G_c(m) = ∫_0^{t_m} f0_c(u) du
```

Repare que o desconto entre `t_i` e `T_m` é a diferença entre duas integrais:

```
ln P_c(t_i, T_m) = −( ∫_0^{T_m} f − ∫_0^{t_i} f )
                 = G_c(i) − G_c(m) + (parte que não depende de f0)
```

Então, para um fluxo de valor presente `v = a · P(t_i, T_m)` e peso `w`, em vez de tocar nos 288 baldes `f0[j]`, o código faz apenas **duas adições** (`O(1)`):

```cpp
Gc[curva, i] +=  w * v;   // efeito em +G_c(i)
Gc[curva, m] += -w * v;   // efeito em -G_c(m)
```

**E como volta de `G_c` para os baldes `f0[b]`?**
Uma **única vez no final do programa inteiro** (depois de somar todos os 5.000 caminhos e todas as threads!), a função `from_nodes()` faz uma soma de trás para frente:

> Quanto o balde `f0[b]` (com largura `h`) influencia `G_c(m)`?
> - Se `t_m` já passou do balde `b`: influencia `h` inteiro (`1/12` ano, ou `21/252`).
> - Se `t_m` caiu no meio do balde `b`: influencia só a fração que caiu antes de `t_m`.
> - Se `t_m` ainda não chegou no balde `b`: influencia `0`.

### Exemplo à mão com 3 baldes (`h = 1`)

Suponha um fluxo `v = 100` em `t_i = 1` pago em `T_m = 3` (logo o desconto usa os baldes `b = 1` e `b = 2`, **não** usa o balde `b = 0`):

1. Durante o caminho, `scatter` joga:
   - `G[1] += +100`
   - `G[3] += -100`
2. No fim (`from_nodes`), somando do fim para o começo:
   - `d/df0[2]` = `G[3]` = **`-100`** (correto: só `t_3` passa pelo balde 2)
   - `d/df0[1]` = `G[3] + G[2]` = `-100 + 0` = **`-100`** (correto: `t_3` passa pelo balde 1)
   - `d/df0[0]` = `G[3] + G[2] + G[1]` = `-100 + 0 + 100` = **`0`** (correto: o balde 0 cancela!)

**Resultado exato**, com custo `O(1)` por fluxo durante os milhões de avaliações!

E para uma **curva derivada** (`NTN-B = DI + spread`), o mesmo valor `d[b]` acumula **no `spread` da NTN-B e no `f0` do DI**. Simples assim.

---

## 4. Por que o CSA exige duas passadas e o que é a "varredura reversa escalar"

### Sem CSA
Em cada data `t_i`, o CVA soma `D(t_i) · max(V(t_i), 0) · wC(t_i)`.
O peso de `V(t_i)` é conhecido **na hora**:
- se `V(t_i) > 0`, o peso é `D(t_i) · wC(t_i)`;
- se `V(t_i) ≤ 0`, o peso é `0`.

### Com CSA (MPOR + MTA)
Agora o MtM `V(t)` de um trade influencia o CVA em **vários momentos diferentes**:
1. Em `t`: entra diretamente na exposição `E(t) = V(t) − C(t)`.
2. Em `t + MPOR`: entra na chamada de margem que define `C(t + MPOR)`!
3. Se nas datas seguintes o **MTA impedir uma nova chamada**, aquele mesmo `C(t + MPOR)` continua "arrastado" para `t + MPOR + 1`, `t + MPOR + 2`, …!

Ou seja: enquanto você está andando para frente no tempo em `t`, **você ainda não sabe o quanto `V(t)` vai pesar no futuro**. Você só descobre isso depois de chegar ao vencimento do caminho!

Por isso o `generic_mc.hpp` faz **três passos curtos por caminho**:

1. **Passada 1 (`forward_t`):**
   Simula o caminho, precifica, aplica o CSA e guarda só um par de números minúsculos por `(grupo, data)`:
   - `wE`: quanto `E(t)` pesa no CVA (`D · wC` se `E > 0`, senão `0`);
   - `carry` (`true`/`false`): se o saldo anterior do colateral sobreviveu (por causa do MTA ou por não ser dia de chamada);
   - `slope`: a inclinação `d(exigido)/dV_lag` (`0` dentro do threshold, `1` fora dele).
2. **Varredura reversa escalar (`sweep_collateral`):**
   *(Com várias medidas, a recursão do saldo é a mesma, mas há um `adj` para cada uma — CVA, DVA, FVA e ColVA —, porque `E`, `F` e `C` pesam o saldo de formas diferentes. Abaixo, o caso do CVA.)*
   É só um laço simples de números `double`, andando **do fim para o início** em cada grupo de colateral:
   - Acumula em `adj` toda a sensibilidade do CVA em relação ao saldo `C` daquela data em diante (`adj -= wE`).
   - O peso que vai para `V_lag(t − MPOR)` é `wLag = adj * slope`.
   - Se `carry == false` (houve uma chamada cheia que substituiu o saldo antigo!), o saldo anterior não influencia mais nada dali para frente, então `adj = 0`.
3. **Passada 2 (`scatter_path`):**
   Agora que você já sabe o peso total `wc` de cada `V_k(t_i)` (soma do efeito direto `wE` + efeito no colateral futuro `wLag` + eventual `wInit` em `t = 0`), o código **refaz o mesmo caminho** (mesmos sorteios `Z`!) e chama `scatter()` com esse peso.

> **Resumo da eficiência:** refazer o caminho em `double` sem gravar fita nenhuma custa só ~1× a mais — por isso `Híbrido ≈ 2×` o XVA puro, com memória constante e minúscula (`27 MB` no teste de 25 anos!).

*(Nota: se um netting set **não** tem CSA, na prática nem precisaria da 2ª passada — daria para chamar `scatter` direto na Passada 1.)*

---

## 5. Por que o MTA quebra o delta (e por que bump minúsculo engana)

Compare duas regras de colateral:

- **Threshold (sem MTA):**
  `C = max(V − TH, 0)` → função **contínua** (tem uma "quina" em `TH`, mas não dá salto). A derivada `0` antes e `1` depois funciona muito bem na média dos caminhos!
- **MTA:**
  `se |req − held| < MTA: fica em held; senão: salta para req` → função **degrau**!

Imagine que `held = 0` e `MTA = 200 mil`.
- Se `V_lag = 199.900`, o colateral fica em `0`.
- Se `V_lag = 200.100`, o colateral **salta instantaneamente para 200.100**!

O que acontece com cada método:
1. **Adjoint (ou fita completa):** só olha o lado em que o caminho caiu (`199.900` → derivada `0` na chamada; `200.100` → derivada `1`). Ele é **completamente cego ao salto de 200 mil** que aconteceu quando o caminho cruzou a fronteira!
2. **Bump minúsculo (ex.: `0,0001 bp`):** move `V_lag` em apenas poucos reais. Quase nenhum dos 5.000 caminhos cruza o degrau `200.000`, então o bump também não vê o salto e **"concorda" falsamente com o adjoint errado**!
3. **Bump realista (1 a 10 bp):** move `V_lag` o suficiente para uma fração real dos caminhos cruzar o MTA — aí o salto aparece na média e revela o erro do adjoint!

**Suavização do MTA (`mta_smooth = w`, desligada por padrão).** Há dois métodos, medidos contra o bump realista com várias sementes:

- **`Trigger`**: troca o gatilho `|Δ| ≥ MTA` por uma transição suave na própria simulação. Muda um pouco o preço e, com `w` de 5% a 20%, a variância do delta explode: a derivada do saldo em relação ao saldo anterior chega a `~ −1,5/w`, e esses fatores se multiplicam de uma chamada para a outra.
- **`Boundary`** (o padrão quando `w > 0`): o preço fica exato, e o adjoint ganha o termo do salto, refazendo só a recursão do saldo com o MTA logo acima e logo abaixo. Vale para todo VA que depende do saldo: CVA, DVA, ColVA e, com `FundingCollateral::FromCsa`, FVA.

---

## 6. Vega: por que `G_c(m)` não basta, e o que entra no lugar

Ligue com `GenericConfig::vega = true`. O resultado vem em `vcva`, `vdva`, `vfva` e `vcolva`:

- `vcva.curve[c][k][d]` = `dCVA / ds[k][d]`, por fator PCA `k` e balde de tenor `d`;
- `vcva.scalar[x]` = `dCVA / dσ_x`, por ativo;
- `factor_vega(vcva, motor.vols())` agrega por fator PCA: a variação para +100% na vol do fator (multiplique por 0,01 para +1%).

### Por que o delta era fácil

O choque em `f0` desloca a curva **em todas as datas igualmente**. Por isso bastava saber quanto cada nó pesa (`G_c`), sem se importar com o caminho.

A vol não é assim: ela entra **em cada passo**, multiplicada pelo choque daquele passo:

```
f(t_{m+1})[j] = f(t_m)[j] + mu[d]·dt + Σ_k s[k][d]·W_k(m)          d = j − bucket(t_m)
```

O choque `W_k(m)` só afeta os preços **depois** de `t_m`. Então, para cada passo, é preciso saber o peso de `f[j]` nas datas futuras: um adjunto `bar_f[j]` acumulado de trás para a frente.

### A passada 2 anda ao contrário

Parece que seria preciso guardar a curva de todas as datas. Não é: como o passo é uma soma, dá para **desfazê-lo**, subtraindo o mesmo incremento. Em cada passo, do último para o primeiro:

1. `bar_s[k][d] += bar_f[j]·W_k` e `bar_mu[d] += bar_f[j]·dt`;
2. `f[j] −= incremento` (a curva volta para `t_m`);
3. a taxa curta usada em `ln B` e nos ativos em `t_m` entra em `bar_f`;
4. os preços em `t_m` entram em `bar_f`: `d ln P(t_m,T)/df[j] = −(tempo do balde j entre t_m e T)`.

Para o ativo: `bar_σ += bar_lnS·(W − σ·dt)`, mais a vega de Black das opções ainda não fixadas.

**Exemplo à mão.** Um fator, `dt = h = 1`, sem drift. O balde 2 vale `f = f0 + s[2]·W(0) + s[1]·W(1)`: no 1º passo ele está a 2 baldes de distância e, no 2º, a 1. Se `W = (0,5; −1)` e o peso final do balde é `bar_f = 10`:

- passo 1 (o último): `bar_s[1] += 10 × (−1) = −10`;
- passo 0: `bar_s[2] += 10 × 0,5 = 5`.

Se houvesse um preço usando o balde 2 em `t = 1`, o peso dele somaria em `bar_f` **entre** os dois passos: afetaria `bar_s[2]`, mas não `bar_s[1]`.

### O que sai uma vez só, no fim

`mu` depende das vols, mas não do cenário. Por isso `bar_mu` é somado entre os cenários, e a regra da cadeia do drift roda **uma vez**:

- **drift HJM:** `mu[d] = ½h(|S_d|² − |S_{d−1}|²)`, com `S_d` = soma das vols até `d`. Um choque em `s[k][d]` mexe em todos os `S_e`, `e ≥ d`: o reverso é uma soma acumulada de trás para a frente;
- **quanto:** `mu` da curva estrangeira contém `−ρ·σ_fx·s[k][d]`. É por aí que a vol do câmbio mexe até num título em USD que nunca é convertido;
- **convexidade `K`** do IPCA Reset e do CDI com leverage: também é função só das vols;
- **`CurveDrift::Provided`:** o drift é um dado, então esse termo some. A vega é outra, mesmo com o mesmo CVA. Se o seu sistema recebe o drift pronto, um bump só na matriz de vol, sem recalcular o drift, dá essa segunda vega.

### Custo

Um vetor `bar_f` por curva, por thread, e um acumulador por vol, para as 4 medidas. Nada cresce com o número de cenários. No cenário de 25 anos, 3.306 vegas mais todos os deltas custam **4,4×** o XVA puro, contra 2,4× só com deltas.

### Vega e MTA

O aviso da seção 5 vale aqui, e com mais força. Vega de CVA para a escala da vol do DI, num swap de 10 mi com MTA de 200 mil:

| | vega |
|---|---:|
| derivada *pathwise*, sem correção | 1.184 |
| com o termo de fronteira (`mta_smooth = 0.10`) | **367** |
| bump de 5% da regra exata | **354** (diferença 13 ± 11) |

**Com MTA, ligue `mta_smooth`.** Sem ele, o híbrido e a fita concordam entre si em 15 casas, e os dois estão errados.

---

## 7. Quais VAs são calculados — e como o CSA entra em cada um

### O que está implementado hoje no repositório

| Ajuste / Métrica | `generic_mc.hpp` | `xva.hpp` | Usa CSA? |
|---|---|---|---|
| **CVA** | **Sim** | **Sim** | **Sim** (`max(E, 0)`, `E = V − C`) |
| **DVA** (próprio default) | **Sim** (`GenericConfig::own`) | **Sim** | **Sim** (`max(−E, 0)`) |
| **FVA** (FCA − FBA) | **Sim** | **Sim** | `FundingCollateral::FromCsa`, com ou sem reuso; o padrão é `None` (`F = V`) |
| **ColVA** (remuneração do colateral) | **Sim** (`col_spread_rec`, `col_spread_post`) | Não | **Sim** (função de `C`) |
| **PFE** (medida de limite, não é preço) | **Sim** | **Sim** | **Sim** (`max(V − C, 0)`) |
| **MVA** (custo de financiar IM segregada) | **Sim**, com o perfil da IM informado ([mva.md](mva.md)) | Não | **Não** (a IM é outra conta) |
| **KVA** (custo de capital regulatório) | Sim, sem gregas ([kva.md](kva.md)) | Não | reintegra os perfis |

**Pesos** (`survival_weighting = true`): CVA leva `Q_B`; DVA, `Q_C`; FVA por netting set e ColVA, `Q_C · Q_B`; FVA no líquido do portfólio, só `Q_B`. Com `false`, todos valem 1. O padrão do crédito próprio é hazard zero, ou seja, `Q_B = 1` e DVA = 0.

**Sinal do ColVA**: positivo é custo. Pagamos `s_rec` sobre o colateral recebido e ganhamos `s_post` sobre o entregue, os dois acima da taxa do numerário:

```
ColVA = Σ_i ( E[D·max(C,0)]·s_rec − E[D·max(−C,0)]·s_post ) · Q_C·Q_B · Δt_i
Total = CVA − DVA + FCA − FBA + ColVA + MVA  (a deduzir de V(0))
```

**Sensibilidades a spreads** (`cr01`, `own_cr01`, `ftp01`, `col_spread01`): saem dos perfis, sem resimular, e devolvem a variação de **cada** medida. Com `survival_weighting`, o crédito de um lado mexe também nas medidas do outro.

**O que falta no MVA:** gerar a margem inicial futura. Por cenário, isso exige sensibilidades dinâmicas (SIMM) ou AMC dentro da simulação. Hoje o perfil vem pronto e é igual em todos os cenários.

### Qual é a regra correta de CSA para cada VA (na prática de mercado)

| VA | Exposição correta | Papel do colateral (`C`) |
|---|---|---|
| **CVA** | `max(V − C, 0)` | Todo colateral líquido recebido/entregue reduz (ou aumenta) a perda no default da contraparte. |
| **DVA** | `max(−(V − C), 0)` | Espelho do CVA: o colateral que nós já entregamos reduz o que deveríamos se quebrássemos. |
| **FVA (FCA / FBA)** | `V − C_fund` | **Depende de reuso (*rehypothecation*)!**<br>• Com reuso (VM em caixa na moeda): `C_fund = C` (colateral recebido financia o hedge).<br>• Sem reuso: `C_fund = min(C, 0)` (colateral recebido **não** financia; o entregue **custa** funding). |
| **ColVA** | função de `C` | Só é relevante quando a taxa paga/recebida pelo colateral difere da taxa de funding/desconto (ex.: VM em USD com livro em BRL, ou colateral em títulos). |
| **MVA** | `IM` (margem inicial) | IM é **segregada** (sem reuso) e **nunca** entra como abatimento de funding — ela própria gera custo de captação. |
| **KVA** | Capital (SA-CCR / CVA reg.) | Depende do netting set, `margin agreement`, `threshold`, `MTA` e `MPOR` segundo a regra regulatória. |

> **Observação importante:** usar `F = V` num netting set com CSA (o padrão `FundingCollateral::None`) pode superestimar bastante o FCA quando o colateral é caixa com reuso. Para o FVA enxergar o colateral, use `FundingCollateral::FromCsa`.
>
> **Dupla contagem:** se a sua curva de aplicação já reflete o próprio crédito, DVA e FBA contam em parte o mesmo benefício ([credito_csa_xva.md §6.5](credito_csa_xva.md#65-dupla-contagem-dva-x-fba)).

---

## 8. Mini-glossário rápido

- **Adjunto (`adj`)**: derivada do resultado final (ex.: CVA) em relação a uma variável intermediária (`dCVA / dx`).
- **Fita (*tape*)**: lista de operações gravadas em `aad::Number` para rodar a regra da cadeia automaticamente.
- **Marca (*mark*)**: ponto na fita para o qual se volta a cada caminho, mantendo a RAM constante no número de caminhos.
- **Adjoint híbrido**: usa o mesmo raciocínio reverso do AAD, mas troca as derivadas fáceis (que seriam só multiplicar por `1` ou `exp`) por fórmulas diretas, sem fita.
- **Derivada *pathwise***: derivada calculada cenário a cenário antes de tirar a média. Funciona muito bem para funções contínuas (`max(x,0)`), mas falha em funções degrau (`MTA`, `rounding`, digitais).
- **CRN (*Common Random Numbers*)**: usar exatamente as mesmas sementes no cálculo base e no bump, para que o erro de Monte Carlo não contamine a diferença finita.
- **Varredura reversa escalar**: laço que anda do fim para o começo em cada grupo de colateral para descobrir quanto `V(t − MPOR)` influencia o CVA nas datas futuras (incluindo o arraste do MTA).

---

## 9. Como ver tudo isso funcionando no terminal

```powershell
# Cenário padrão (mensal, 2.000 cenários, 5 anos): compara híbrido, fita e bump
.\build\Release\demo_generic_mc.exe

# Grade diária com CSA (threshold)
.\build\Release\demo_generic_mc.exe --daily --csa threshold --years 2

# Vegas por fator PCA e por spot
.\build\Release\demo_generic_mc.exe --vega --no-mta-study

# Relatório interativo em HTML
.\build\Release\demo_generic_mc.exe --csa mta --vega --export out/xva_report.json
py tools/plot_xva.py out/xva_report.json --open

# Ver todas as opções (escala, curvas, spots, threads, MTA)
.\build\Release\demo_generic_mc.exe --help
```

Para ler o código em ordem de facilidade:
1. `from_nodes` (o truque de `G_c(m)`) em [`engine_run.hpp`](../../include/qf/xasset/gmc/engine_run.hpp);
2. `scatter`, em [`engine_price.hpp`](../../include/qf/xasset/gmc/engine_price.hpp) (a derivada manual de cada fluxo);
3. `sweep_collateral`, em [`engine_work.hpp`](../../include/qf/xasset/gmc/engine_work.hpp) (a varredura reversa escalar do CSA);
4. `test_generic_mc.cpp` (os testes que garantem que híbrido, fita e bump batem).
