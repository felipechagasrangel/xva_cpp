# 7. O XVA inteiro à mão: 4 cenários, 3 datas

Programa: [`apps/exemplo_a_mao.cpp`](../../apps/exemplo_a_mao.cpp). Ele imprime cada tabela deste capítulo e, no fim, confere as contas com a biblioteca (`compute_xva`, `compute_portfolio_xva`). Também roda no `ctest` com o nome `exemplo`.

```powershell
build/Release/exemplo_a_mao.exe
```

**Para que serve este capítulo.** O `demo_xva` usa 10 mil caminhos, e com isso o mecanismo some atrás do número final. Aqui são **4 cenários e 3 datas**. Cada número pode ser refeito numa planilha, e é isso que eu recomendo: monte a planilha ao lado e confira linha a linha. Quando os seus números baterem com os daqui, você entendeu o algoritmo. O que o código de produção acrescenta é escala: mais cenários, mais datas, mais trades.

**O que o exemplo simplifica, e só isso:**
- Os cenários são **dados** em vez de simulados. Cada um tem probabilidade 1/4.
- O desconto `D(t)` é **o mesmo** nos 4 cenários. No Monte Carlo ele é aleatório (é `1/conta DI` de cada caminho) e fica *dentro* da média: `E[D·max(V,0)]`. Aqui ele sai da média.
- A grade é anual, o que é grossa demais (veja a observação sobre `[0,1)` no passo 3).

Valores em **mil reais**.

---

## Os dados

**Datas:** `t = 0, 1, 2` (datas de exposição) e vencimento `T = 3`. A grade divide `[0, 3]` em três intervalos: `[0,1)`, `[1,2)` e `[2,3)`.

**Desconto:** `D(0) = 1`, `D(1) = 0,90`, `D(2) = 0,81`.

**Netting set A** (contraparte A), MtM `V_A` em cada cenário:

| | cen 1 | cen 2 | cen 3 | cen 4 |
|---|---|---|---|---|
| `V_A(0)` | 0 | 0 | 0 | 0 |
| `V_A(1)` | 300 | 100 | −100 | −300 |
| `V_A(2)` | 500 | −100 | 100 | −500 |

`V(0) = 0` nos quatro cenários: o MtM de hoje é conhecido, e o swap foi fechado na taxa par. Repare que a média de `V_A(t)` é zero em todas as datas. Isso imita a propriedade de martingal do MC neutro ao risco: `E[D(t)V(t)] = V(0)` (com `D` determinístico, `E[V(t)] = 0`). É o primeiro item do checklist do capítulo 6.

**MtM de A na data de margem `t − MPOR`** (só para o CSA, passo 4):

| | cen 1 | cen 2 | cen 3 | cen 4 |
|---|---|---|---|---|
| `V_A(1 − MPOR)` | 260 | 120 | −60 | −320 |
| `V_A(2 − MPOR)` | 450 | −40 | 130 | −480 |

São valores próximos de `V_A(t)`, mas não iguais: o mercado andou durante o MPOR.

**Netting set B** (outra contraparte, sem CSA), usado no passo 6:

| | cen 1 | cen 2 | cen 3 | cen 4 |
|---|---|---|---|---|
| `V_B(1)` | −200 | 50 | 0 | 150 |
| `V_B(2)` | −300 | 100 | −50 | 250 |

**Crédito:** hazard constante, recuperação de 40% (LGD = 60%):

- **A:** λ = 2%
- **B:** λ = 3%
- **nós:** λ = 1%

**Funding:** captação `s_b = 100 bp`, aplicação `s_l = 20 bp`.

---

## Passo 1. Das curvas de crédito às probabilidades

Com λ constante, a sobrevivência é `Q(t) = exp(−λt)`, e a probabilidade de default num intervalo é a diferença das sobrevivências:

```
PD[t, t+1) = Q(t) − Q(t+1)
```

| t | Q_A(t) | Q_B(t) | Q_nós(t) | PD_A[t,t+1) | PD_B[t,t+1) | PD_nós[t,t+1) |
|---|---|---|---|---|---|---|
| 0 | 1,000000 | 1,000000 | 1,000000 | 0,019801 | 0,029554 | 0,009950 |
| 1 | 0,980199 | 0,970446 | 0,990050 | 0,019409 | 0,028681 | 0,009851 |
| 2 | 0,960789 | 0,941765 | 0,980199 | 0,019025 | 0,027833 | 0,009753 |

Conta de uma linha: `Q_A(1) = e^{−0,02} = 0,980199` e `Q_A(2) = e^{−0,04} = 0,960789`, então `PD_A[1,2) = 0,980199 − 0,960789 = 0,019409`.

**Leitura:** a probabilidade de A quebrar no 2º ano é 1,94%. Ela é um pouco menor que a do 1º ano (1,98%) porque, para quebrar no 2º ano, A precisa ter sobrevivido ao 1º. De onde vêm os λ (spread de debênture ou de CDS) está no capítulo 6, §2.

---

## Passo 2. Exposição sem colateral: EPE e ENE

Quando a contraparte quebra, nós **perdemos** o que ela nos deve, `max(V, 0)`. O que nós devemos a ela continua devido, então não é ganho. Por isso a exposição positiva é a parte positiva de `V`.

| | cen 1 | cen 2 | cen 3 | cen 4 | **EPE** = média de max(V,0) | **ENE** = média de max(−V,0) |
|---|---|---|---|---|---|---|
| t = 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| t = 1 | 300 | 100 | −100 | −300 | (300 + 100 + 0 + 0)/4 = **100** | (0 + 0 + 100 + 300)/4 = **100** |
| t = 2 | 500 | −100 | 100 | −500 | (500 + 0 + 100 + 0)/4 = **150** | (0 + 100 + 0 + 500)/4 = **150** |

Descontando, `EPE*(t) = D(t)·EPE(t)`:

- `EPE*(1) = 0,90 × 100 = 90`
- `EPE*(2) = 0,81 × 150 = 121,5`
- o mesmo para o `ENE*`

**Pontos para fixar:**
- **A média de `V` é zero, mas a EPE não.** O `max` corta os cenários negativos, e é isso que torna o CVA uma *opção* vendida para a contraparte: ela "exerce" (quebra) quando nos deve.
- **A EPE cresce com o tempo** (100 → 150) porque a incerteza sobre `V` cresce. Num swap real ela depois cai, porque o swap vai amortizando até vencer (a "corcova" do capítulo 5).
- **O máximo é tirado cenário a cenário, e só depois se faz a média.** Inverter a ordem dá `max(E[V], 0) = 0`. Esse é o erro conceitual mais comum.

---

## Passo 3. CVA e DVA

**Fórmula** (capítulo 6, §5.1): a perda esperada é a soma, em cada intervalo, de *quanto perderíamos* vezes *a chance de o default cair naquele intervalo*:

```
CVA = Σ_i  LGD_A × EPE*(t_i) × PD_A[t_i, t_{i+1})   [× Q_nós(t_i), no bilateral]
```

| intervalo | EPE* | PD_A | Q_nós(t) | CVA unilateral | CVA bilateral |
|---|---|---|---|---|---|
| [0,1) | 0,00 | 0,019801 | 1,000000 | 0,000000 | 0,000000 |
| [1,2) | 90,00 | 0,019409 | 0,990050 | 1,048099 | 1,037670 |
| [2,3) | 121,50 | 0,019025 | 0,980199 | 1,386916 | 1,359453 |
| **soma** | | | | **2,435014** | **2,397123** |

As contas das linhas:

- **[1,2):** `0,6 × 90 × 0,019409 = 1,048099`. Bilateral: `× 0,990050 = 1,037670`.
- **[2,3):** `0,6 × 121,5 × 0,019025 = 1,386916`. Bilateral: `× 0,980199 = 1,359453`.

Ou seja, **CVA ≈ R$ 2.435**: o valor que a mesa deduz do MtM por causa do risco de A.

**Unilateral x bilateral.** O fator `Q_nós(t)` aparece porque, se nós quebrarmos antes de A, o default de A não nos custa mais nada: o "primeiro a quebrar" encerra tudo. Esse fator reduz o CVA em 1,6% aqui.

**O intervalo [0,1) contribui com zero, e isso é erro de discretização.** A regra usa a EPE do **início** do intervalo (ponto da esquerda). Em `t = 0` a exposição é zero, porque o swap está no par, então todo o 1º ano conta como "sem exposição". Mas A pode quebrar no mês 11, quando o swap já valerá algo. Com a grade mensal do `demo_xva`, esse viés vira 1/12 do problema (capítulo 6, §5.2). **Moral: com grade grossa, use o ponto médio ou a média das duas pontas, ou refine a grade.**

**DVA:** é o espelho do CVA, com o nosso default e o que *nós* devemos:

```
DVA = Σ_i LGD_nós × ENE*(t_i) × PD_nós[t_i, t_{i+1}) × Q_A(t_i)
[1,2):  0,6 × 90    × 0,009851 × 0,980199 = 0,521421
[2,3):  0,6 × 121,5 × 0,009753 × 0,960789 = 0,683133
                                       DVA = 1,204554
```

O DVA sai menor que o CVA, mesmo com `ENE* = EPE*`, só porque nós (1%) somos melhores crédito que A (2%). O paradoxo do DVA e a dupla contagem com o FBA estão no capítulo 6, §5.4 e §6.5.

---

## Passo 4. CSA: o colateral caminho a caminho

**Os termos:** threshold 100 dos dois lados, MTA 50, sem independent amount. O colateral em `t` é chamado com base em `V(t − MPOR)`:

```
exigido(V) = max(V − 100, 0) − max(−V − 100, 0)        (+ = nós recebemos)
chamada:    delta = exigido − colateral atual
            se |delta| < 50 (MTA) → nada acontece
            senão                 → colateral atual += delta
```

| cen | t | V_lag | exigido | antes | delta | decisão | C | E = V − C |
|---|---|---|---|---|---|---|---|---|
| 1 | 1 | 260 | 160 | 0 | 160 | transfere | 160 | 300 − 160 = **140** |
| 1 | 2 | 450 | 350 | 160 | 190 | transfere | 350 | 500 − 350 = **150** |
| 2 | 1 | 120 | 20 | 0 | 20 | \|delta\| < MTA | 0 | 100 − 0 = **100** |
| 2 | 2 | −40 | 0 | 0 | 0 | nada a chamar | 0 | **−100** |
| 3 | 1 | −60 | 0 | 0 | 0 | nada a chamar | 0 | **−100** |
| 3 | 2 | 130 | 30 | 0 | 30 | \|delta\| < MTA | 0 | 100 − 0 = **100** |
| 4 | 1 | −320 | −220 | 0 | −220 | transfere | −220 | −300 + 220 = **−80** |
| 4 | 2 | −480 | −380 | −220 | −160 | transfere | −380 | −500 + 380 = **−120** |

Como ler as linhas:

- **Cenário 1, t = 1:** `exigido(260) = 260 − 100 = 160`. A entrega 160.
- **Cenário 1, t = 2:** a chamada parte do que já está em carteira (160) e pede mais 190. É por isso que o colateral é **dependente do caminho** e o laço é sequencial no código.
- **Cenário 2, t = 1:** o exigido é 20, abaixo do MTA de 50, então não há chamada.
- **Cenário 4:** nós devemos, e por isso **nós entregamos** colateral (C negativo).

**De onde vem a exposição que sobra.** Toda exposição colateralizada se decompõe em três partes:

```
E = V − C = (V − V_lag)          movimento do mercado no MPOR
          + (V_lag − exigido)    threshold (o que o CSA deixa descoberto de propósito)
          + (exigido − C)        efeito do MTA (a chamada que não aconteceu)
```

| cen, t | MPOR | threshold | MTA | E |
|---|---|---|---|---|
| 1, 1 | 300 − 260 = 40 | 260 − 160 = 100 | 0 | 140 |
| 2, 1 | 100 − 120 = −20 | 120 − 20 = 100 | 20 − 0 = 20 | 100 |
| 3, 2 | 100 − 130 = −30 | 130 − 30 = 100 | 30 − 0 = 30 | 100 |
| 4, 1 | −300 + 320 = 20 | −320 + 220 = −100 | 0 | −80 |

Essa decomposição é **a** ferramenta para explicar um CVA colateralizado:

- **Com threshold 0 e MTA 0**, só sobra o termo do MPOR. Daí vem a regra de bolso `EPE ≈ 0,4·σ·√MPOR` do capítulo 6, §3.6.
- **Com threshold grande**, ele domina. É o caso do NS-002 no `demo_xva`.

**EPE colateralizada:**
- `t = 1`: (140 + 100 + 0 + 0)/4 = **60** (contra 100 sem CSA)
- `t = 2`: (150 + 0 + 100 + 0)/4 = **62,5** (contra 150)

Descontada: `54,00` e `50,625`.

```
CVA com CSA = 0,6 × 54,00   × 0,019409 × 0,990050
            + 0,6 × 50,625  × 0,019025 × 0,980199   = 1,189041     (sem CSA: 2,397123, ou seja −50%)
```

**Atenção ao cenário 4.** Nós entregamos 380, e `V = −500`, então a exposição é negativa e não há problema. Mas se o mercado virasse dentro do MPOR e `V` subisse para −300, nós teríamos entregue 380 para dever 300: a contraparte ficaria com 80 nossos. Se ela quebrasse nesse momento, perderíamos esses 80. **Colateral entregue também é exposição**, e por isso `E = V − C` usa o `C` com sinal. É também por isso que, no `demo_xva`, um CSA assimétrico pode dar um CVA maior que não ter CSA nenhum.

---

## Passo 5. FVA: o custo de financiar o que não é colateralizado

**A hipótese de funding.** A mesa faz o hedge do trade com A num trade espelhado com outro banco, sob um CSA perfeito. Quando `V_A > 0`, o hedge vale `−V_A`, e nós precisamos **entregar** `V_A` de colateral ao banco do hedge. Se A nos entregou `C`, só precisamos captar a diferença:

```
F = V − C        (necessidade de caixa; com reuso, o colateral de A financia o hedge)
F > 0: captamos a s_b      F < 0: sobra caixa, aplicamos a s_l
```

Com reuso, `F = E` do passo 4. Então:

```
FCA = Σ s_b × E[D F⁺](t_i) × Q_A(t_i) Q_nós(t_i) × Δt
FBA = Σ s_l × E[D F⁻](t_i) × Q_A(t_i) Q_nós(t_i) × Δt
```

O peso `Q_A·Q_nós` diz que o funding só existe enquanto os dois estão vivos.

| intervalo | E[DF⁺] | E[DF⁻] | Q_A Q_nós | FCA | FBA |
|---|---|---|---|---|---|
| [0,1) | 0,00 | 0,00 | 1,000000 | 0,000000 | 0,000000 |
| [1,2) | 54,00 | 40,50 | 0,970446 | 0,524041 | 0,078606 |
| [2,3) | 50,625 | 44,55 | 0,941765 | 0,476768 | 0,083911 |
| **soma** | | | | **1,000809** | **0,162517** |

As contas da linha [1,2):

- `E[DF⁻](1) = 0,9 × (0 + 0 + 100 + 80)/4 = 40,5`
- `FCA = 0,01 × 54 × 0,970446 × 1 = 0,524041`
- `FBA = 0,002 × 40,5 × 0,970446 = 0,078606`

**FVA = FCA − FBA = 0,838.**

**Por que o FVA não é simplesmente `s × E[D F] × Δt`.** Se `s_b = s_l = s`, então `FCA − FBA = s × (E[DF⁺] − E[DF⁻]) = s × E[DF]`, que é linear e não depende da volatilidade (capítulo 6, §6.2). Aqui, com `s_b ≠ s_l`, captar custa mais do que aplicar rende. A diferença é uma opção, e por isso o FVA aparece mesmo com `E[V] = 0`.

---

## Passo 6. Portfólio: o CVA soma, o funding não

Agora o livro tem A e B. Para isolar o efeito de funding, **A fica sem CSA** neste passo, então `F_A = V_A` e `F_B = V_B`.

**CVA:** cada netting set tem o seu próprio evento de default, então a esperança soma:

```
CVA_portfólio = CVA_A + CVA_B = 2,397123 + 1,926858 = 4,323980
```

(o `CVA_B` é calculado como no passo 3, com λ = 3% e a EPE de B)

**Funding:** a tesouraria capta o **líquido**:

| cen | t | F_A | F_B | F_port = F_A + F_B | max(F_port, 0) |
|---|---|---|---|---|---|
| 1 | 1 | 300 | −200 | 100 | 100 |
| 2 | 1 | 100 | 50 | 150 | 150 |
| 3 | 1 | −100 | 0 | −100 | 0 |
| 4 | 1 | −300 | 150 | −150 | 0 |
| 1 | 2 | 500 | −300 | 200 | 200 |
| 2 | 2 | −100 | 100 | 0 | 0 |
| 3 | 2 | 100 | −50 | 50 | 50 |
| 4 | 2 | −500 | 250 | −250 | 0 |

Comparando o portfólio com a soma dos isolados:

```
t = 1:  E[D F_port⁺] = 0,9  × (100 + 150 + 0 + 0)/4 = 56,25    vs   E[D F_A⁺] + E[D F_B⁺] = 90 + 45     = 135
t = 2:  E[D F_port⁺] = 0,81 × (200 + 0 + 50 + 0)/4  = 50,625   vs                           121,5 + 70,875 = 192,375
```

No cenário 1, A precisa de 300 de caixa e B libera 200: a tesouraria capta só 100. Caminho a caminho vale `max(a + b, 0) ≤ max(a, 0) + max(b, 0)`, então o FCA do portfólio **nunca** passa da soma.

```
FCA isolado:  A 2,017645 + B 1,086614 = 3,104259      (peso Q_contraparte × Q_nós)
FCA portfólio = 0,01 × (56,25 × 0,990050 + 50,625 × 0,980199) = 1,053129      (peso Q_nós, cap. 6 §9.5)
```

A compensação derruba o FCA em 66%.

**Quem paga o FCA do portfólio? Alocação de Euler.** Cada netting set "paga" a sua parte de `F_port` nos cenários em que o portfólio capta (`F_port > 0`):

```
aloc_A(t) = E[D F_A 1{F_port > 0}]
t = 1:  A = 0,9  × (300 + 100)/4 = 90       B = 0,9  × (−200 + 50)/4 = −33,75     soma 56,25  ✓
t = 2:  A = 0,81 × (500 + 100)/4 = 121,5    B = 0,81 × (−300 − 50)/4 = −70,875    soma 50,625 ✓
FCA alocado:  A 2,081986,  B −1,028858,  soma 1,053129 = FCA do portfólio ✓
```

As linhas `soma` fecham porque `F_A·1{F_port>0} + F_B·1{F_port>0} = F_port·1{F_port>0} = F_port⁺`. Isso vale para qualquer função "homogênea de grau 1", e é por isso que a alocação de Euler sempre fecha.

Dois resultados surpreendem:

- **B recebe alocação negativa.** Ele é um *fornecedor* de funding: o portfólio capta menos porque B existe. Num sistema de preços, isso vira um crédito para a mesa que trouxe B.
- **A recebe 2,082, mais que o seu FCA isolado (2,018).** Aqui toda vez que A é positivo o portfólio também é, então a parte de A é a sua EPE inteira. A diferença está no peso: o portfólio usa só `Q_nós`, e o isolado usa `Q_A·Q_nós`. É o atalho do capítulo 6, §9.5, visto num número.

---

## Passo 7. A conferência com a biblioteca

O programa monta, com as médias calculadas acima, um `NettingSetProfile` à mão: `t`, `epe_disc`, `ene_disc`, `fund_pos_disc`, `fund_neg_disc`. Depois chama as funções de produção:

```
[ OK ] CVA de A, unilateral          a mão 2,435014   biblioteca 2,435014
[ OK ] CVA de A, bilateral           a mão 2,397123   biblioteca 2,397123
[ OK ] CVA de A com CSA              a mão 1,189041   biblioteca 1,189041
[ OK ] FCA do portfólio              a mão 1,053129   biblioteca 1,053129
... (14 conferências)
```

**Esta é a lição para replicar no trabalho.** O cálculo de XVA tem duas metades que **não se conhecem**:

1. **Exposição** (a parte cara). Cenários → `V` por trade → netting → colateral → `E` e `F` por caminho → **médias descontadas por data**. Isso é o `portfolio_profile`. É aqui que entram o seu HJM, a grade mensal, o MPOR e os CSAs.
2. **Integração** (a parte barata). Médias por data × curvas de crédito e funding → CVA, DVA, FCA, FBA. Isso é o `compute_xva`. São 30 linhas de código e dá para conferir com este capítulo.

Se você separar as duas assim, consegue testar a segunda com uma planilha (este capítulo) antes de a primeira existir. Também consegue trocar o modelo da primeira (HW por HJM) sem tocar na segunda.

| passo | função na biblioteca | arquivo |
|---|---|---|
| 1. Q, PD | `CreditCurve::survival`, `default_prob` | [credit.hpp](../../include/qf/xasset/credit.hpp) |
| 2. EPE, ENE | dentro de `detail_xva::profile_sets` | [xva.hpp](../../include/qf/xasset/xva.hpp) |
| 3. CVA, DVA | `compute_xva` | [xva.hpp](../../include/qf/xasset/xva.hpp) |
| 4. colateral | `Csa::required`, `Csa::call`, laço em `profile_sets` | [netting.hpp](../../include/qf/xasset/netting.hpp) |
| 5. FCA, FBA | `compute_xva` | [xva.hpp](../../include/qf/xasset/xva.hpp) |
| 6. portfólio | `F_port` em `profile_sets`, `compute_portfolio_xva` | [xva.hpp](../../include/qf/xasset/xva.hpp) |

---

## Como montar a planilha

Uma aba por passo, com cenários nas linhas e datas nas colunas:

1. **Dados:** `V_A`, `V_A_lag`, `V_B` (4 × 3 cada), `D`, λ, R, `s_b`, `s_l`.
2. **Crédito:** `Q(t) = EXP(−λ*t)`, `PD = Q(t) − Q(t+1)`.
3. **Exposição:** `MAX(V; 0)`, `MAX(−V; 0)`. Média por coluna e vezes `D`.
4. **CVA:** uma linha por intervalo, `LGD * EPE* * PD * Q_nós`. Some.
5. **CSA:** uma coluna por data, com `exigido`, `delta`, `SE(ABS(delta) < MTA; antes; antes + delta)` e `E`. O `antes` da data 2 é o `C` da data 1 (a dependência do caminho).
6. **Funding e portfólio:** `F_port = F_A + F_B`, `MAX(F_port; 0)` e `F_A * (F_port > 0)` para a alocação.

---

## Exercícios (refaça na planilha e confira no programa)

1. **MTA zero.** Com `mta = 0`, os cenários 2 (t=1) e 3 (t=2) passam a chamar colateral. Recalcule a EPE colateralizada e o CVA. Qual termo da decomposição do passo 4 sumiu?
2. **Threshold, MTA e MPOR zero** (`V_lag = V`). Mostre que `E = 0` em todos os cenários e que CVA = FCA = 0. Depois volte o MPOR (os `V_lag` da tabela) e mostre que só sobra o termo "movimento no MPOR".
3. **Spreads iguais.** Faça `s_l = s_b = 100 bp` e desligue os pesos de sobrevivência. Mostre que o FVA do portfólio fica igual à soma dos FVAs isolados (o FVA vira linear). O benefício da compensação some.
4. **Ponto médio.** Recalcule o CVA do passo 3 usando a média das EPEs das duas pontas de cada intervalo, com `EPE*(3) = 0`, porque no vencimento não há mais exposição. Quanto muda em relação ao ponto da esquerda, e por quê?
5. **Mesma contraparte.** Suponha que B fosse um segundo netting set **da própria A** (dois ISDAs com a mesma empresa). O CVA muda? E se os dois fossem um netting set só? Calcule o CVA de `max(V_A + V_B, 0)` com a curva de A e compare.
6. **Seu caso no trabalho.** Troque os 4 cenários por 4 caminhos reais do seu gerador HJM, em 3 datas mensais, para um trade simples. Faça a conta à mão e compare com o sistema. É o teste de integração mais barato que existe.
