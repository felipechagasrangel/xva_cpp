# 8. Replicando no trabalho: HJM, grade mensal e 25 anos

Este capítulo é um **guia de tradução**: o que neste projeto vale igual no seu sistema, o que muda quando o modelo é HJM com grade mensal até 20–25 anos, e em que ordem implementar e testar. A §10 traz um HJM gaussiano implementado aqui ([`hjm.hpp`](../../include/qf/xasset/hjm.hpp), `demo_hjm`, `tests/test_hjm.cpp`), com os resultados medidos.

Leia depois do [capítulo 7](../conceitos/exemplo_a_mao.md) (o exemplo à mão) e do [capítulo 6](../conceitos/credito_csa_xva.md) §3–§6 e §9.

**Uma ressalva honesta.** Eu não conheço o seu sistema, e "HJM" cobre modelos bem diferentes: gaussiano ou não, 1 ou vários fatores, markoviano ou não. Por isso o guia mostra **as perguntas que decidem cada escolha** (§8), em vez de supor uma resposta.

---

## 1. O mapa: o que é igual e o que muda

| componente | neste projeto | no seu sistema (HJM mensal) | muda? |
|---|---|---|---|
| Curvas de crédito, Q, PD | `CreditCurve` | idem | **não** |
| Integração CVA/DVA/FCA/FBA | `compute_xva` | idem | **não** |
| Netting, CSA, grupos de colateral | `NettingSet`, `Csa`, laço em `profile_sets` | idem | **não** (mas veja o MPOR, §4) |
| Portfólio, FVA no líquido | `compute_portfolio_xva` | idem | **não** |
| Modelo de juros | Hull-White 1F por curva | HJM (curva forward inteira) | **sim** |
| Discretização no tempo | transição **exata**, passo de qualquer tamanho | Euler, ou exata se o HJM for gaussiano (§3) | **sim** |
| Estado guardado por data | `x` e `∫x`, 2 números por curva | a curva forward em cada vértice | **sim**: é a RAM (§5) |
| Preço de um título em t | fórmula `A·e^{−B·x}` | integral da forward simulada | **sim**, e fica mais simples |
| MPOR (datas `t − 10du`) | datas extras na grade, grátis | não cabe na grade mensal | **sim** (§4) |

**A metade de baixo da exposição muda, e a de cima não.** É a separação do capítulo 7, passo 7:

```
 [MUDA]     cenários (HJM) → curva em cada data → MtM de cada trade
 ─────────────────────────────────────────────────────────────────────────
 [IGUAL]    → netting → colateral (CSA) → E, F por caminho → médias por data
            → integração com crédito e funding → CVA, DVA, FCA, FBA
```

Tudo que está abaixo da linha pode ser portado deste projeto quase linha a linha, com os testes. Tudo que está acima é onde estão as decisões do seu modelo.

---

## 2. HJM em uma página

O HJM modela a **curva forward inteira**. Para cada vencimento T:

```
df(t, T) = α(t, T) dt + σ(t, T)·dW(t)          (σ e dW podem ser vetores: vários fatores)

r(t)    = f(t, t)                               a taxa curta é o primeiro ponto da curva
P(t, T) = exp( −∫_t^T f(t, u) du )              o título sai direto da curva simulada
```

**A condição de não-arbitragem.** Na medida neutra ao risco, com a conta DI como numerário, o drift **não é livre**:

```
α(t, T) = σ(t, T) · ∫_t^T σ(t, u) du
```

Você escolhe só a vol `σ(t,T)`, e o drift sai dela. Errar o drift (ou discretizá-lo mal, §3) quebra a propriedade de martingal: os títulos descontados passam a ter tendência, e o forward do Monte Carlo deixa de bater com a curva de hoje.

**O Hull-White é um HJM.** Com `σ(t, T) = σ·e^{−a(T−t)}`, o HJM vira exatamente o Hull-White 1F deste projeto. Duas consequências práticas:

1. **Teste de validação gratuito.** Rode o seu HJM com essa vol e compare a EPE com a do `demo_xva` (ou com a fórmula fechada do capítulo 6, §5.3). Elas têm de bater, dentro do erro de Monte Carlo.
2. **Vol separável ⇒ markoviano.** Quando `σ(t,T)` se fatora como `g(T)/g(t) × h(t)`, a curva inteira em t é função de **poucas variáveis de estado** (Cheyette / Ritchken-Sankarasubramanian). Aí você volta a guardar 1–2 números por fator, como aqui.

**Vocabulário:** o HJM "gaussiano" tem `σ(t,T)` determinística, e então as forwards são normais. O HJM "lognormal", CEV ou com vol estocástica tem `σ` dependente do estado, e as forwards não são normais.

---

## 3. Discretização: o que a grade mensal estraga, e como consertar

### 3.1 Se o HJM é gaussiano: dá para não discretizar

Com `σ(t,T)` determinística, os incrementos da curva forward num passo de **qualquer** tamanho são normais, com média e covariância calculáveis. É a mesma ideia do capítulo 4: lá o par `(x, ∫x)` é sorteado exatamente. No HJM gaussiano, o vetor que precisa ser sorteado exatamente em cada passo é:

```
( f(t_{i+1}, T_1), …, f(t_{i+1}, T_m),  ∫_{t_i}^{t_{i+1}} r(u) du )
```

O último termo dá a conta DI exata no mês. Assim o passo mensal **não tem viés nenhum**, e a grade só decide onde você enxerga a exposição.

**Cuidado com o cálculo da covariância** em passos curtos: as datas do MPOR têm ~0,04 ano. Este projeto quebrou exatamente aí. A fórmula fechada da covariância perdia todos os dígitos por cancelamento, e a Cholesky falhava. A correção foi integrar numericamente, com quadratura de Gauss-Legendre (capítulo 4, "Cholesky"). Se o seu sistema tiver a fórmula fechada, teste com passos de 10⁻³ ano e reversão à média pequena.

### 3.2 Se é Euler: use o drift discreto

Com vol dependente do estado não há transição exata. Com Euler mensal aparecem dois erros:

1. **O drift contínuo `σ∫σ`, aplicado num passo de um mês, não mantém os títulos descontados como martingais na grade.**
2. **A conta DI vira `Σ r(t_i)·h`**: a taxa fica congelada no mês.

**A solução padrão é o drift discreto** (Glasserman, *Monte Carlo Methods in Financial Engineering*, §3.6). Em vez de discretizar o modelo contínuo, você define um modelo **discreto** que é livre de arbitragem *exatamente na grade*. A derivação é curta e vale fazer à mão.

**A grade.** Datas `t_i = i·h`. Forwards `f(t_i, t_j)` para `j ≥ i`, cada uma válida no intervalo `[t_j, t_{j+1})`.

**Título e numerário discretos:**

```
P(t_i, t_k) = exp( −h Σ_{j=i}^{k−1} f(t_i, t_j) )
B(t_n)      = exp(  h Σ_{i=0}^{n−1} f(t_i, t_i) )        (a conta DI na grade)
```

**Passo de Euler** (1 fator, para simplificar), com `σ_j = σ(t_i, t_j)` e `Z ~ N(0,1)`:

```
f(t_{i+1}, t_j) = f(t_i, t_j) + μ_j h + σ_j √h Z
```

**A condição.** Queremos que o título descontado `P/B` seja martingal de `t_i` para `t_{i+1}`, para todo vencimento `t_k`. A razão entre `P(t_{i+1}, t_k)/B(t_{i+1})` e `P(t_i, t_k)/B(t_i)` é:

```
exp( −h Σ_{j=i+1}^{k−1} [ f(t_{i+1}, t_j) − f(t_i, t_j) ] )
  = exp( −h² Σ_{j=i+1}^{k−1} μ_j  −  h^{3/2} (Σ_{j=i+1}^{k−1} σ_j) Z )
```

A esperança disso é `exp( −h² Σ μ_j + ½ h³ (Σ σ_j)² )`. Ela vale 1 para todo k se, e só se:

```
μ_j = (h/2) · [ (Σ_{l=i+1}^{j} σ_l)²  −  (Σ_{l=i+1}^{j−1} σ_l)² ]
```

Com vários fatores, troque os quadrados por normas de vetores. Quando `h → 0`, isso tende a `σ_j · Σ σ_l h ≈ σ(t,T)∫σ`, ou seja, ao drift contínuo.

**O que isso garante:** `E[P(t_i, t_k)/B(t_i)] = P(0, t_k)` **exatamente**, para qualquer `h`, inclusive mensal. A curva de hoje é reprecificada sem viés de discretização. O erro que sobra está na *dinâmica* (vols e correlações ao longo do mês), não no *nível*. Para exposição, isso é o que importa.

**O drift discreto acerta o nível, não a dinâmica.** Ele garante a média de cada título descontado. A variância depende de como a vol é discretizada no passo, e o Euler puro (vol do início do passo) subestima a EPE em ~2% com passo mensal. A §10.3 mostra como acertar também a variância.

**Requisito prático:** o drift discreto supõe que **os vértices da curva estão na mesma grade das datas**, ou seja, forwards mensais até o fim do prazo mais longo. Com vértices esparsos (1m, 3m, 6m, 1a, 2a…), a interpolação entre eles quebra a exatidão. Teste para saber se o erro importa: `E[1/B(t_n)]` contra `P(0, t_n)` em todos os n.

### 3.3 Passo de simulação ≠ grade de exposição

Esta é a decisão de arquitetura mais útil do capítulo:

> **A grade em que o modelo anda e a grade em que a exposição é guardada não precisam ser a mesma.**

Você pode simular com subpassos semanais (precisão do Euler) e **guardar só as datas mensais** (RAM). Ou simular mensalmente com transição exata e guardar só as datas trimestrais depois de 5 anos. O custo de CPU segue o passo de simulação; o de RAM segue a grade guardada.

Neste projeto isso já acontece em parte. O cubo é simulado na grade de `product_grid`: datas de exposição, datas `t − MPOR`, datas de fluxo e trocas de faixa de vol. A exposição é medida só num subconjunto dela (`make_xgrid(…, max_dt)`).

### 3.4 Grade não uniforme

Grade mensal uniforme até 25 anos dá 300 datas, e a maior parte delas está onde a exposição pesa pouco no CVA. A contribuição de cada intervalo é `EPE*(t) × PD[t, t+Δt)`, e o desconto e a sobrevivência reduzem o peso das datas longas. Uma grade comum de mercado:

| faixa | passo |
|---|---|
| 0–1 mês | semanal (ou diário nas 2 primeiras semanas) |
| 1 mês–2 anos | mensal |
| 2–10 anos | trimestral |
| 10–25 anos | semestral |

Isso dá ~100 datas, com precisão igual ou melhor onde importa. Use **ponto médio ou trapézio** em vez do ponto da esquerda (capítulo 7, passo 3): o viés do ponto da esquerda cresce com o tamanho do passo.

**São três grades, e cada uma pode mudar sozinha:**

| Grade | Refinar no começo | Espaçar no fim |
|---|---|---|
| **Exposição** (onde se apreça) | barato, e melhora CVA de trade curto e CSA | o maior ganho de tempo, sem tocar no HJM |
| **Passo** (onde se sorteia) | necessário para apreçar entre os meses | trava a taxa curta pelo passo inteiro: evite |
| **Baldes da curva** | único jeito de a taxa andar dentro do mês | quebra o deslocamento do Musiela e muda o drift |

Comece pela primeira: evolua mês a mês e apreça só em algumas datas. O Musiela, o drift e a conta do numerário ficam como estão. Para mexer nos baldes, guarde as forwards por **data de vencimento**, e some o drift com o tamanho de cada balde.

**Ancore a grade em datas de calendário, não em prazos.** Se "trimestral depois de 2 anos" for contado de hoje, as datas mudam todo dia, e o explain mostra essa troca como se fosse passagem do tempo. Base e bumps usam sempre a mesma grade.

**As datas que precisam estar na grade, independentemente do passo:**
- **datas de fluxo dos trades**, para pegar o degrau da exposição em cada pagamento;
- **o par `(t, t − MPOR)` para cada data de exposição**, se houver CSA (§4);
- **datas de exercício**, se houver opcionalidade.

---

## 4. MPOR numa grade mensal

O colateral em `t` depende de `V(t − MPOR)`, com MPOR = 10 dias úteis ≈ 0,04 ano. Numa grade mensal, `t − MPOR` não existe. **A exposição colateralizada é feita só do movimento dentro do MPOR** (capítulo 7, passo 4), então errar aqui erra o CVA colateralizado inteiro.

Há três abordagens, da mais exata para a mais aproximada.

**(a) Datas defasadas na grade.** Para cada data de exposição `t_i`, inclua `t_i − MPOR` no caminho. É o que este projeto faz. A grade quase dobra, mas os passos extras são curtos.
- *Com transição exata* (HW, HJM gaussiano): não há problema.
- *Com Euler e drift discreto*: o passo curto não está na grade de vértices mensais (§3.2). Você precisa de um passo de tamanho diferente, e aí a exatidão do drift discreto vale só aproximadamente.

**(b) Ponte browniana.** Simule só a grade mensal. Para cada `t_i`, sorteie o estado em `t_i − MPOR` **condicionado** aos estados em `t_{i−1}` e `t_i`. Num modelo gaussiano, essa distribuição condicional é normal, com média e variância fechadas (a ponte). O caminho principal não muda, e o custo é um sorteio e uma reprecificação extra por data.
- Na ordem que importa, este é o melhor custo/benefício para grades grossas.

**(c) Escalonamento** (aproximação de mercado). Calcule `V` só nas datas mensais e aproxime o movimento no MPOR pela regra `σ_V √MPOR`, usando a variação condicional de `V` entre datas vizinhas. É barato e serve para a ordem de grandeza. Falha com MTA, threshold e trades vencendo dentro do MPOR.

**As armadilhas que valem em qualquer abordagem** (todas apareceram neste projeto):
- **Só os trades vivos em t entram em `V(t − MPOR)`.** Sem isso, cada vencimento cria um "pico" falso de exposição, e o CVA colateralizado não converge na grade (capítulo 6, §3.4, com o teste de regressão).
- **A grade é a frequência das chamadas de margem.** Com MTA > 0, chamar só uma vez por mês subestima o número de chamadas reais (diárias). Ajuste o MTA ou documente (capítulo 6, §3.5).
- **O ponto da esquerda com CSA:** em `t = 0` a exposição colateralizada é ~0, e o 1º intervalo inteiro fica sem exposição. Isso pesa muito mais com passo mensal do que com passo semanal. Use grade fina no começo (§3.4).

---

## 5. RAM: onde ela vai, e como não estourar

**A conta.** Com 10 mil cenários, 300 datas e 8 bytes por número:

| o que se guarda por data | números por data | RAM |
|---|---|---|
| este projeto: desconto + 3 curvas HW + 2 spots | 6 | 144 MB |
| HJM com 3 curvas × 40 vértices + 2 spots | 122 | 2,9 GB |
| HJM com 3 curvas × 300 vértices mensais (drift discreto) | 902 | 21,6 GB |

É por isso que a grade mensal "estoura". O problema não é o número de datas; é **guardar o cubo inteiro**. Há quatro saídas, que se combinam.

**1. Não guardar o cubo: processar por lote de caminhos.** A exposição só precisa de **médias por data**: EPE, ENE, E[D F⁺], E[D F⁻] e colateral médio. Então a ordem dos laços é:

```
para cada lote de caminhos (ex.: 500):
    simule o lote em todas as datas               ← RAM: lote × datas × estado
    para cada caminho do lote:
        para cada netting set:
            para cada data (em ordem: o colateral depende do caminho):
                V = Σ MtM dos trades;  C = regra do CSA;  E, F
                acumule D·max(E,0), D·max(−E,0), D·max(F,0), …  em somadores por data
    descarte o lote
divida os somadores por N
```

A RAM fica proporcional ao **lote**, não a N. É a mesma ideia do capítulo 4, "RAM com o cubo: o lote é o botão". Este projeto ainda gera o cubo inteiro em `portfolio_profile`; a mudança para lotes é local nessa função.

**2. Guardar o estado reduzido.** Se o HJM é markoviano (§2), guarde as poucas variáveis de estado e reconstrua `P(t, T)` no apreçador. Se não for, ao menos guarde só os vértices de que os trades precisam.

**3. Separar o passo de simulação da grade guardada** (§3.3).

**4. O PFE é o único que pede um valor por caminho.** O quantil precisa da distribuição, não só da média. As opções:
- guardar `max(E, 0)` por caminho, data e netting set (é o que este projeto faz; ver o capítulo 6, §9.3);
- usar um **quantil em streaming** (algoritmo P², ou um histograma por data com faixas adaptativas);
- calcular o PFE num job separado, com menos caminhos e só para os netting sets com limite.

**Paralelismo.** Lotes de caminhos são independentes. Dê uma semente por caminho, não por lote (como o `rng.hpp` faz), para que o resultado não dependa do número de threads.

---

## 6. O MtM dentro do cenário

No HJM, o apreçamento em t fica **mais simples** que aqui: a curva simulada já é a curva de desconto e de projeção daquele cenário.

```
P(t, T) = exp( −Σ_j f(t, t_j) h )         (soma dos vértices entre t e T)
```

Os pontos que dão trabalho:
- **Fluxos entre datas da grade.** Um swap que paga dia 15 numa grade de fim de mês: o MtM em t precisa excluir o que já foi pago e incluir o que vai pagar. Coloque as datas de fluxo na grade (§3.4), ou trate o fluxo "dentro do mês" com cuidado explícito.
- **CDI acumulado.** A perna DI de um swap em andamento precisa do fator acumulado de `t0` até `t`. Até hoje, ele vem da série histórica (os fixings deste projeto, capítulo 6, §3.2). De hoje até `t`, é o próprio numerário do cenário, `B(t)/B(0)`. O DI é o numerário, então essa perna é quase de graça (capítulo 4, "Os swaps").
- **Medidas.** A exposição de XVA é apreçada na medida neutra ao risco. A PFE é **simulada** na medida real, mas o MtM dentro de cada cenário continua neutro ao risco (capítulo 5, §6). Se o seu sistema usa o mesmo gerador para os dois, saiba qual dos dois números você está olhando.

---

## 7. A ordem de implementação, com o teste de aceite de cada passo

Cada passo só começa quando o anterior passa no teste. Os testes vêm deste projeto: o arquivo e o nome do `check` estão entre parênteses.

| # | o que implementar | teste de aceite |
|---|---|---|
| 1 | integração CVA/DVA/FCA/FBA a partir de um perfil | bate com o capítulo 7 até a 6ª casa (`exemplo_a_mao`, passo 7) |
| 2 | curvas de crédito | reprecifica os spreads de entrada; sem hazard negativo (`test_xva`, "Curvas de credito") |
| 3 | gerador HJM | `E[1/B(t_n)] = P(0,t_n)` e `E[P(t_i,T)/B(t_i)] = P(0,T)` dentro de 3 erros-padrão, para todos os prazos até 25 anos |
| 4 | gerador com vol de Hull-White | EPE de um DI x Pré bate com a fórmula fechada (capítulo 6, §5.3, `test_xva`, "EPE do DI x Pre"), o que valida o HJM inteiro contra o caso conhecido |
| 5 | MtM nos cenários | `V(0)` do cubo = preço de hoje, inclusive trades em andamento; `E[D(t)V(t)] = V(0)` antes do 1º fluxo (`test_xva`, "Netting") |
| 6 | netting | trades espelhados dão EPE zero; EPE líquida ≤ soma das isoladas (`test_xva`, "Netting") |
| 7 | CSA | CSA perfeito dá exposição zero; threshold infinito = sem CSA; razão ~√(MPOR/t); MTA aumenta a EPE (`test_xva`, "CSA") |
| 8 | CSA com trade vencendo | CVA colateralizado converge ao refinar a grade (`test_xva`, "Regressoes") |
| 9 | FVA | `s_b = s_l = s`: FVA = `s·V(0)·T` (`test_xva`, "FVA com spread simetrico") |
| 10 | portfólio | CVA soma por netting set; FCA do portfólio ≤ soma; espelhados dão FCA zero (`test_xva`, "Portfolio") |
| 11 | convergência | CVA estável ao dobrar N e ao refinar a grade; duas sementes dentro do erro |

**Por que essa ordem.** Os passos 1–2 não dependem do modelo, então você valida a contabilidade do XVA antes de ter um único cenário. O passo 4 é o teste mais forte do modelo: um caso em que a resposta é conhecida. Do 6 em diante, cada teste é uma **propriedade** (zero, igualdade, desigualdade), e não um número de referência. Por isso eles valem para qualquer modelo.

---

## 8. Perguntas para levar à equipe

Antes de replicar ou de mudar algo, descubra como o sistema atual responde cada uma. Cada resposta decide uma seção deste capítulo.

**Modelo**
1. A vol do HJM é determinística (gaussiano) ou depende do estado? Quantos fatores? → §2, §3.1 x §3.2
2. A vol é separável (o modelo é markoviano)? → §2, §5
3. O drift é o contínuo discretizado ou o discreto? O teste `E[1/B] = P(0,·)` passa até 25 anos? → §3.2
4. Os vértices da curva simulada estão na mesma grade das datas? → §3.2

**Grade e memória**
5. O passo de simulação é igual à grade de exposição? → §3.3
6. A grade é uniforme? As datas de fluxo dos trades estão nela? → §3.4
7. O cubo é guardado inteiro, ou a exposição é acumulada por lote? → §5
8. Como o PFE é calculado (quantil exato, streaming, job separado)? → §5

**Colateral**
9. Como o MPOR é tratado na grade mensal: datas extras, ponte ou escalonamento? → §4
10. Trades que vencem dentro do MPOR entram no colateral? → §4
11. Com que frequência o modelo faz as chamadas de margem, comparada com o contrato? → §4

**XVA**
12. A integração usa ponto da esquerda, ponto médio ou trapézio? → §3.4
13. O CVA é ponderado pela nossa sobrevivência (bilateral)? E o FVA? → capítulo 6, §5.4
14. O FVA é calculado por netting set ou no líquido do livro? Como é alocado? → capítulo 6, §9.5 e §9.7
15. Qual é a política de DVA e FBA (dupla contagem)? → capítulo 6, §6.5
16. Há wrong-way risk modelado? → capítulo 6, §5.6

---

## 9. Exercícios

1. **HJM gaussiano neste projeto.** *Resolvido na §10.* Implemente um HJM de 1 fator com drift discreto (§3.2), vértices mensais e vol `σ·e^{−a(T−t)}`. Compare (a) `E[1/B(t_n)]` com a curva de hoje, (b) a EPE de um DI x Pré 5y com a do Hull-White e (c) o tempo e a RAM. A minha previsão era que (b) bateria dentro do erro de Monte Carlo. **Ela estava errada** para o Euler puro: a EPE sai 2,3% baixa com passo mensal. Ver a §10.3, que é a parte mais útil do exercício.
2. **Drift contínuo x discreto.** *Resolvido na §10.2.* Troque o drift discreto pelo contínuo e meça o erro em `E[1/B(25a)]` com `h` = 1 mês e 1 semana. Qual é a ordem do erro em `h`?
3. **Exposição por lote.** Mude `portfolio_profile` para gerar o cubo em lotes de 500 caminhos e acumular as médias (§5). Confirme que o resultado é idêntico (mesma semente por caminho) e meça a RAM com 50 mil caminhos.
4. **Ponte browniana para o MPOR.** No Hull-White deste projeto, troque as datas `t − MPOR` da grade pela ponte (§4b): sorteie `x(t − MPOR)` condicionado a `x(t_{i−1})` e `x(t_i)`. Compare o CVA colateralizado com o atual, com grade mensal e trimestral.
5. **Grade não uniforme.** Com o portfólio do `demo_xva`, compare o CVA e o FCA com grade mensal uniforme (300 datas até 25 anos, se os trades forem longos) e com a grade da §3.4. Use o ponto médio nas duas.

---

## 10. O HJM implementado: resultados medidos

Código: [`include/qf/xasset/hjm.hpp`](../../include/qf/xasset/hjm.hpp) (`GaussianHjm1F`). Demo: `demo_hjm`. Testes: [`tests/test_hjm.cpp`](../../tests/test_hjm.cpp), 11 checagens, no `ctest` como `hjm`. Os números abaixo são do `demo_hjm` com 20 mil pares antitéticos, no mercado de exemplo (curva DI com `a = 0,15` e `σ = 1,80%`).

### 10.1 O que foi implementado

**O modelo.** HJM gaussiano de 1 fator:
- forwards em vértices mensais (ou semanais) até 25 anos, na mesma grade do tempo;
- vol `σ(t,T) = σ·e^{−a(T−t)}`, ou seja, **o mesmo modelo** que o Hull-White do capítulo 4, só que simulado pela curva inteira;
- duas opções de drift: `Discrete` (§3.2) e `Continuous`;
- três opções de vol, explicadas na §10.3: `Left`, `StepRms` e `BondRms`.

**Sem cubo.** Cada caminho carrega só o vetor de forwards, e as médias são acumuladas durante a simulação (§5).

**Contas exatas.** O modelo é gaussiano e linear nos choques, então três quantidades têm fórmula fechada, sem Monte Carlo:
- o nível `E[1/B(t_n)]/P(0,t_n)` (`level_bias_exact`);
- a variância de cada título descontado (`discounted_bond_logvar`);
- a EPE do DI x Pré (`hjm_epe_pre_exact`).

Com elas, o **erro de discretização** fica separado do **ruído de Monte Carlo**. Essa é a primeira lição para o trabalho: monte essas contas exatas para o caso gaussiano do seu modelo. Elas são o único teste capaz de achar um erro de alguns bp em 25 anos (§10.2).

### 10.2 O nível: drift discreto x contínuo

`E[1/B(T)] / P(0,T) − 1` em bp, pela conta exata:

| drift, passo | 1y | 5y | 10y | 15y | 20y | 25y |
|---|---|---|---|---|---|---|
| discreto, mensal | 0,0000 | 0,0000 | 0,0000 | 0,0000 | 0,0000 | 0,0000 |
| contínuo, mensal | −0,005 | −0,41 | −1,83 | −3,95 | −6,46 | **−9,16** |
| contínuo, semanal | −0,003 | −0,10 | −0,44 | −0,94 | −1,53 | −2,17 |
| contínuo, diário | −0,001 | −0,02 | −0,09 | −0,20 | −0,32 | −0,45 |

- **Drift discreto:** zero até o arredondamento (10⁻¹⁶) em todos os prazos, com qualquer passo e qualquer uma das três vols. A derivação da §3.2 funciona.
- **Drift contínuo:** o viés é **O(h)**. Semanal ÷ mensal = 0,237, contra `h_s/h_m` = 0,231 (o teste confere). Ele cresce com o prazo porque cada forward acumula um pequeno erro de drift a cada passo até virar taxa curta.
- **O tamanho do viés depende da discretização da vol.** Com a vol `Left`, o mesmo drift contínuo dava −23 bp em 25 anos; com a `BondRms`, −9 bp.

**A lição mais importante desta seção: o teste de martingal por Monte Carlo não pega esse viés.** Com 20 mil pares antitéticos, o erro-padrão de `E[1/B(25a)]` é **±10,9 bp**, e o viés é de 9 bp:

| Monte Carlo, 20 mil pares | 5y | 10y | 25y |
|---|---|---|---|
| discreto | +0,13 ± 0,40 | +0,99 ± 2,05 | −1,63 ± 10,90 |
| contínuo | −0,27 ± 0,40 | −0,84 ± 2,04 | −10,78 ± 10,89 |

Os dois passam no teste "dentro de 3 erros-padrão". Para pegar um drift errado nos prazos longos você precisa:
- da conta exata, no caso gaussiano;
- ou de uma variável de controle;
- ou de algo como 100 vezes mais caminhos.

Um viés de 9 bp no fator de desconto de 25 anos é pequeno para o CVA. Mas ele é sistemático, e afeta todo produto longo do livro.

### 10.3 A dinâmica: a vol do passo decide a EPE

Com o drift discreto, o MtM do DI x Pré depende só de `X = P(t,T)/B(t)`, que é lognormal com a média certa. A EPE depende então só de `Var[ln X]`. É aí que a escolha da vol do passo aparece.

**Erro de discretização na EPE do DI x Pré 5y, sem ruído de MC** (EPE exata do modelo discreto ÷ fórmula do HW − 1):

| passo | vol | pior data | média das datas |
|---|---|---|---|
| mensal | `Left` (Euler puro) | −2,28% | −2,05% |
| mensal | `StepRms` | −1,66% | −1,43% |
| mensal | `BondRms` | **0,000%** | **0,000%** |
| semanal | `Left` | −0,53% | −0,48% |
| semanal | `BondRms` | 0,000% | 0,000% |

**As três opções:**
- **`Left`, o Euler puro.** Usa a vol do início do passo, `σ(t_i, T)`. A variância de `ln X` fica `Σ_l h·σ²·e^{−2ah}·B(T − t_{l+1})²`. A exata é `Σ_l σ² ∫_{t_l}^{t_{l+1}} B(T−u)² du`. O Euler usa o `B` do fim do passo (o menor do intervalo) e ainda multiplica por `e^{−2ah}`, então subestima nas duas parcelas. O erro é O(h): semanal ÷ mensal = 0,23.
- **`StepRms`.** Usa a raiz da média quadrática da vol no passo, o que deixa exata a variância de **cada forward**. Isso tira só um terço do erro, porque o MtM não depende de uma forward, depende de uma **soma** delas (o título). A variância de uma soma depende de como as parcelas andam juntas, e acertar cada parcela não basta.
- **`BondRms`.** Escolhe as cargas `s_d` para que a variância de cada **título descontado** na grade seja exata:

  ```
  h Σ_{d=1}^{D} s_d = σ · √( (1/h) ∫_{Dh}^{(D+1)h} B(x)² dx )      (o "RMS" de B no intervalo)
  ```

  O choque do passo `l` entra em `ln X(t_n)` com peso `h Σ_{d=1}^{K−1−l} s_d`. Com a escolha acima, a variância total vira `Σ_l σ² ∫_{t_l}^{t_{l+1}} B(T−u)² du`, que é a exata. O drift discreto continua garantindo o nível, porque ele vale para **qualquer** `s`. Resultado: na grade, a distribuição de `D(t)·P(t,T)` é **exatamente** a do Hull-White contínuo. O teste confere isso em 10⁻¹⁴.

**Com Monte Carlo** (20 mil pares, mesmos números aleatórios nas colunas HJM):

| t | HW, fórmula | HW, MC exato | HJM `Left` | HJM `BondRms` | HJM semanal `Left` |
|---|---|---|---|---|---|
| 0,5 | 172.486 | +0,58% | −2,24% | −0,41% | −0,95% |
| 2,5 | 326.413 | +0,20% | −2,33% | −0,29% | −0,80% |
| 4,5 | 356.067 | +0,35% | −2,66% | −0,41% | −0,58% |

O erro-padrão é ~0,58% da EPE, então a `BondRms` está dentro do ruído. As colunas HJM usam os mesmos números aleatórios, por isso os desvios delas andam juntos.

No CVA (grade mensal, hazard de 2%, R = 40%): fórmula HW 16.435; HJM `Left` 16.039 (**−2,4%**); HJM `BondRms` 16.379 (−0,3%, ruído).

**Como levar isso para o seu sistema:**
1. **Calibre e discretize olhando para o que o MtM usa.** O que entra no preço são títulos descontados (e, para opções, os seus produtos). A variância que tem de estar certa é a deles, não a de cada forward.
2. **Para um HJM gaussiano com vol determinística qualquer**, a mesma ideia vale. Escolha as cargas de cada passo para casar `Var[ln P(t_n,T)/B(t_n)]` com a integral contínua. Com vários fatores, faça isso fator a fator.
3. **Para vol dependente do estado**, não há casamento exato. Compare a EPE com passo mensal e semanal: se a diferença for de ~2%, ela é do Euler, e você decide se refina a grade (CPU ∝ 1/h²) ou se aceita o viés.
4. **Teste sempre o caso gaussiano contra o Hull-White.** Foi esse teste que mostrou que a minha previsão do exercício 1 estava errada.

### 10.4 Tempo e RAM

25 anos, passo mensal: 300 vértices, 300 datas, 40 mil caminhos, 1 thread.

| | |
|---|---|
| tempo | 2,3 s (57 µs por caminho) |
| RAM do cubo inteiro (caminhos × datas × vértices × 8 B) | **28,8 GB** |
| RAM acumulando por caminho | **9,6 KB** |

- **CPU.** O custo por caminho é ~M²/2 atualizações, porque a curva inteira anda em cada passo. Com passo semanal até 25 anos, M = 1.300, e o custo por caminho é ~19 vezes o mensal. O Hull-White exato deste projeto custa O(passos), já que guarda dois números por curva. **É o argumento a favor de um HJM markoviano** (§2) quando o modelo permite.
- **RAM.** O cubo inteiro é inviável; acumular por caminho não custa quase nada. Com várias curvas e trades, o estado por caminho cresce, mas continua independente do número de caminhos.

### 10.5 Resumo para o trabalho

| pergunta | como testar | o que medimos aqui |
|---|---|---|
| O drift é discreto? | `E[1/B(t_n)] = P(0,t_n)` **pela conta exata** no caso gaussiano | discreto 0; contínuo −9 bp em 25y (mensal) |
| O MC pega um drift errado? | erro-padrão de `E[1/B(25a)]` | não: ±11 bp com 20 mil pares |
| A vol do passo está certa? | EPE do DI x Pré no caso HW contra a fórmula fechada | Euler puro −2,3%; `BondRms` exato |
| O erro é de discretização ou de MC? | conta exata do modelo discreto | separa os dois |
| Cabe na RAM? | acumular por caminho | 9,6 KB x 28,8 GB |
