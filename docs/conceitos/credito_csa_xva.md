# 6. Crédito, netting set, CSA, CVA e FVA

Código:
- [`credit.hpp`](../../include/qf/xasset/credit.hpp): curvas de crédito (hazard, sobrevivência, PD), bootstrap de CDS e curvas de funding
- [`netting.hpp`](../../include/qf/xasset/netting.hpp): `Csa`, `Trade` (com CSA próprio opcional), `NettingSet` (grupos de colateral) e `Portfolio`
- [`xva.hpp`](../../include/qf/xasset/xva.hpp): `netting_set_profile` / `portfolio_profile` (exposição com colateral) e `compute_xva` / `compute_portfolio_xva` (CVA, DVA, FCA, FBA)
- [`brl_swaps.hpp`](../../include/qf/xasset/brl_swaps.hpp): agora aceita trades já iniciados (com fixings)

Demo: `demo_xva`. Exemplo à mão (comece por ele): [capítulo 7](exemplo_a_mao.md). Testes: [`tests/test_xva.cpp`](../../tests/test_xva.cpp), 49 checagens. Dados: [`data/credit_spreads_ilustrativo.csv`](../../data/credit_spreads_ilustrativo.csv). Os spreads desse arquivo são **inventados**; troque-os pelos da mesa.

O capítulo segue a ordem do cálculo:

```
 spreads (debênture, CDS)            trades + fixings + CSA
         │                                    │
         ▼                                    ▼
 CreditCurve: λ(t), Q(t), PD          NettingSet
 SpreadCurve: s_b(t), s_l(t)                  │
         │                   Market XVA ──────┤ (cap. 5: calibração neutra ao risco)
         │                                    ▼
         │                    netting_set_profile:  cubo → V(t) líquido → C(t) pelo CSA
         │                                          → E(t) = V − C,  F(t) = necessidade de caixa
         │                                          → EPE*(t), ENE*(t), E[D F⁺], E[D F⁻]
         │                                    │
         └──────────────► compute_xva ◄───────┘
                            CVA, DVA, FCA, FBA
```

**Portfólio e CSA por trade** estão na §9: vários netting sets num cubo só, CSAs por trade (grupos de colateral) e FVA no líquido do livro.

**A exposição não depende do crédito.** Ela é simulada uma vez, e as curvas de crédito e funding só entram na integral final. Por isso a sensibilidade ao spread sai sem resimular (§7). Isso vale porque assumimos independência entre exposição e default, ou seja, sem *wrong-way risk* (§5.6).

---

## 1. O que é XVA, e por que começar por CVA e FVA

O MtM que a mesa marca (capítulo 5) é o valor **livre de risco** de crédito e financiado a CDI. Isso pressupõe duas coisas:

1. **A contraparte paga sempre.** Ela não quebra.
2. **O caixa custa CDI.** Toda necessidade de caixa é financiada e aplicada à taxa do numerário.

Nenhuma das duas é verdade. Os XVAs são as correções:

| ajuste | o que corrige | sinal para nós |
|---|---|---|
| **CVA** (credit) | a contraparte pode quebrar quando nos deve | custo |
| **DVA** (debit) | nós podemos quebrar quando devemos a ela | benefício (polêmico, §5.4) |
| **FCA** (funding cost) | captar o caixa que a operação consome custa CDI + s_b | custo |
| **FBA** (funding benefit) | aplicar o caixa que a operação gera rende CDI + s_l | benefício |
| FVA = FCA − FBA | | |
| KVA, MVA, ColVA | capital, margem inicial, remuneração do colateral | ColVA: em `generic_mc.hpp` ([adjoint_hibrido.md §6](adjoint_hibrido.md)); KVA: [kva.md](kva.md); MVA: [mva.md](mva.md) |

```
valor ajustado = V(0) − CVA + DVA − FCA + FBA
```

CVA e FVA são os que mais pesam numa carteira de derivativos de balcão sem CSA, que é o caso típico de corporates no Brasil. Os dois usam **a mesma simulação de exposição**. A diferença está no que integra contra ela: probabilidade de default no CVA, spread de funding no FVA.

---

## 2. Curvas de crédito

### 2.1 Hazard rate, sobrevivência e probabilidade de default

O default é modelado como o primeiro salto de um processo de Poisson com intensidade `λ(t)`, a *hazard rate*:

```
P[default em (t, t+dt] | vivo em t] = λ(t) dt
```

Daí saem todas as quantidades:

```
sobrevivência:             Q(t)       = exp(−Λ(t)),     Λ(t) = ∫₀ᵗ λ(u) du
default até t:             PD(t)      = 1 − Q(t)
default em (a, b]:         PD(a, b)   = Q(a) − Q(b)               (visto de hoje)
condicional a vivo em a:   PD(a, b|a) = 1 − Q(b)/Q(a)
densidade do default:      −dQ/dt     = λ(t) Q(t)
```

**Por que `Q = exp(−Λ)`.** Sobreviver a `(t, t+dt]` dado vivo em `t` tem probabilidade `1 − λdt`. Então `Q(t+dt) = Q(t)(1 − λ dt)`, ou seja, `dQ/Q = −λ dt`.

No código ([`CreditCurve`](../../include/qf/xasset/credit.hpp)), `λ` é **constante por faixa**: `λ_i` vale em `[T_{i−1}, T_i)`, e a última faixa se estende para sempre. Então `Λ` é linear por partes e `Q` é exponencial por partes. É a escolha padrão de mercado: cada spread cotado determina uma faixa, e o bootstrap é sequencial.

**Leia a tabela do demo (seção 1)** para a contraparte CORP_A:

```
    prazo  spread zero       lambda         Q(T)    PD acum.(T)      PD no ano
     1.0y         120bp        2.00%       98.02%          1.98%          1.98%
     2.0y         150bp        3.00%       95.12%          4.88%          2.90%
     3.0y         175bp        3.75%       91.62%          8.38%          3.50%
     5.0y         210bp        4.38%       83.95%         16.05%          3.75%
```

Três coisas para notar:

- **O λ da faixa é maior que o spread médio dividido por LGD.** O spread de 2y (150 bp) é uma média dos λ das faixas 0–1 e 1–2. Se a curva de spread sobe, o λ forward da faixa nova sobe mais rápido. É a mesma relação entre taxa zero e taxa forward.
- **"PD no ano" é incondicional:** `Q(T−1) − Q(T)`. Ela pode até cair com o prazo mesmo com λ subindo, porque cada vez há menos sobreviventes para quebrar.
- **`PD(5y) = 16%` é probabilidade neutra ao risco**, não histórica. Ela inclui o prêmio de risco de crédito, e a frequência histórica de default de um emissor com esse spread costuma ser bem menor. O CVA usa a neutra ao risco porque é um preço: é o que custaria comprar proteção (IFRS 13). A PD histórica (de rating) entra em PFE, limite e provisão (IFRS 9), não aqui.

### 2.2 Do spread ao hazard: o "triângulo de crédito"

O caso mais simples é um título zero-cupom arriscado que, no default, paga uma fração `R` do seu **valor de mercado** logo antes do default (*recovery of market value*). Com λ constante:

```
preço arriscado = E[ exp(−∫ (r + λ·LGD) du) ]  =  P(0,T) · exp(−λ·LGD·T)
```

Então o spread zero sobre o livre de risco é exatamente:

```
s = λ · LGD      ⇔      λ = s / LGD                         (triângulo de crédito)
```

**A intuição:** num intervalo `dt` você perde LGD com probabilidade `λdt`. A perda esperada por unidade de tempo é `λ·LGD`, e o spread paga exatamente essa perda.

Com uma curva de spreads zero `s(T)` (spread médio até `T`), o hazard acumulado é `Λ(T) = s(T)·T / LGD`, e o λ de cada faixa sai da diferença:

```
λ_i = [ s_i T_i − s_{i−1} T_{i−1} ] / [ LGD (T_i − T_{i−1}) ]
```

Isso é o que faz `credit_from_zero_spreads`. O teste confere que `zero_spread(T_i)` reproduz os vértices.

**Hazard negativo.** Se o spread cai rápido demais com o prazo, `s_i T_i < s_{i−1} T_{i−1}` e o λ da faixa sai negativo. Por exemplo, 300 bp em 1y e 100 bp em 2y. Isso diria que a probabilidade acumulada de default **diminui** com o tempo, o que é impossível. O código recusa a curva. Na prática, isso aparece com cotações velhas ou ilíquidas misturadas com novas. Corrija os dados; não "conserte" o λ.

**A escolha de recuperação importa menos do que parece.** Com o spread fixo, `λ = s/LGD`. Subir a recuperação de 40% para 60% aumenta λ em 50% mas reduz LGD em 33%. O CVA, que é aproximadamente `LGD × Σ EPE·λ·dt ≈ Σ EPE·s·dt`, quase não muda. O que importa é o spread. A recuperação volta a importar quando ela não é a mesma do título que gerou o spread. Exemplo: o spread é de uma debênture sênior, mas o derivativo é *pari passu*, ou tem garantia.

### 2.3 CDS: pernas, spread par e bootstrap

Num CDS de prazo `T`, quem compra proteção paga um prêmio `s` por ano, trimestralmente, enquanto não houver default. Em troca, recebe LGD × nocional no default. Com λ e juros determinísticos:

```
perna de prêmio   = s · RPV01,
                    RPV01 = Σ_j Δ_j P(t_j) [ Q(t_j) + ½ (Q(t_{j−1}) − Q(t_j)) ]
                                             └─ vivo em t_j   └─ acrual até o default (meio período)

perna de proteção = LGD · ∫₀ᵀ P(u) (−dQ(u))  ≈  LGD · Σ_k P(u_k^mid) [Q(u_{k−1}) − Q(u_k)]

spread par: s(T) = proteção / RPV01
```

O **bootstrap** (`bootstrap_cds`) acha `λ_1` para que o CDS de 1y tenha valor zero. Depois fixa `λ_1` e acha `λ_2` para o de 2y, e assim por diante. Cada prazo novo só depende da faixa nova, então cada passo é uma equação de uma variável (resolvida por bisseção, porque o valor do CDS para quem compra proteção cresce com λ). O teste confere que a curva reprecifica os cinco spreads com erro de 10⁻¹⁵.

**Por que o triângulo erra ~1,6% num CDS brasileiro.** O teste compara um CDS flat de 150 bp: o bootstrap dá `λ = 2,460%` e o triângulo dá `s/LGD = 2,500%`. O triângulo seria exato com prêmio pago **continuamente**. Com prêmio trimestral pago no fim do período, cada pagamento é descontado meio trimestre a mais do que a proteção, que é paga no momento do default. Isso reduz o RPV01 em aproximadamente `(r + λ)·Δ/2 ≈ (0,14 + 0,025) × 0,25/2 ≈ 2%`. Com o DI a 14%, o erro é dez vezes o de um mercado com juro de 1%. A diferença é pequena, mas sistemática.

### 2.4 Na prática brasileira

- **Há pouco CDS líquido de nome brasileiro.** Existe para o soberano e alguns grandes emissores, quase sempre em dólar. Para corporates, a fonte normal é o **spread de debêntures** (ANBIMA) ou de CCB/CDB. Ele costuma vir como "CDI + x%" ou "% do CDI".
  - **CDI + x% ao ano (252):** o spread zero contínuo é aproximadamente `ln(1+CDI+x) − ln(1+CDI) ≈ x/(1+CDI)`. Para uma debênture com cupons, o certo é fazer o bootstrap a partir do preço, como na §2.3, mas com a perna de "proteção" sendo a perda nos cupons e no principal.
  - **% do CDI (ex.: 110%):** o spread varia com o nível do CDI. Converta usando a curva DI do dia.
- **Curva por rating e setor.** Quando a contraparte não tem papel líquido, use uma curva *proxy* por rating, setor e região. Isso é exigido para CVA regulatório (SA-CVA) e para IFRS 13. A escolha da *proxy* costuma ser o maior risco de modelo do CVA.
- **Nosso próprio crédito** (para DVA e funding): use o spread das nossas emissões (CDB, LF, debêntures) ou a curva de captação da tesouraria. O arquivo de exemplo tem `OWN` (crédito) e `FUND_BORROW` (funding) separados de propósito; §6.5 explica por quê.

### 2.5 O formato do arquivo

```
name,kind,recovery,tenor,spread_bp
CORP_A,ZERO,0.40,1,120          ← spread zero de debênture → triângulo
BANK_CDS,CDS,0.40,1,90          ← spread par de CDS → bootstrap com a curva DI
FUND_BORROW,FUNDING,0,1,50      ← spread de captação sobre o CDI por prazo
```

`load_credit_quotes` lê o arquivo. `CreditQuotes::curve(nome, df)` monta a curva de crédito e `CreditQuotes::funding(nome)` monta a de funding. O spread de funding por prazo é tratado como **spread médio até o prazo**, e a taxa de cada faixa sai pela mesma diferença da §2.2 (sem dividir por LGD). Exemplo: 50 bp em 1y e 60 bp em 2y dão 70 bp na faixa 1–2.

---

## 3. Netting set, trades e CSA

### 3.1 Netting

Um netting set é o conjunto de trades com **uma** contraparte cobertos pelo mesmo acordo de compensação (ISDA, ou o Contrato Global de Derivativos / CGD no Brasil). No default, os valores se somam e só o líquido é devido:

```
com netting:  perda = LGD · max( Σ_k V_k , 0 )
sem netting:  perda = LGD · Σ_k max( V_k , 0 )       (credor perde nos positivos e paga os negativos)
```

Como `max(a + b, 0) ≤ max(a, 0) + max(b, 0)`, o netting **nunca aumenta** a exposição. O ganho é maior quando os trades se compensam. No demo, o CVA cai de **65 mil** (netting não executável) para **39,5 mil** (com netting). No extremo, receber e pagar o mesmo swap zera a exposição líquida, e o teste confere isso. É por isso que **todos os trades do netting set são valorados no mesmo cubo**: a compensação só existe se os cenários forem os mesmos.

`NettingSet::set_netting_enforceable(false)` modela um acordo que um tribunal pode não reconhecer. Isso pesa em jurisdições sem jurisprudência clara, ou com contrapartes como fundos e entes públicos. Nesse caso o CSA também é ignorado, por hipótese.

### 3.2 Trades: o dado e o instrumento

```cpp
struct Trade {
    std::string id, trade_date, book;   // dados do contrato
    Instrument instrument;              // std::variant<SwapDiPre, SwapDiIpca, SwapDiUsd>
    // derivados: type(), direction(), notional(), start(), maturity(), fixed_rate(),
    //            mtm(cubo, sim, passo, pricer), pv_analytic(market)
};
```

O instrumento carrega os termos econômicos (prazo, taxa, nocional, direção) e sabe se valorar num cenário. O `Trade` acrescenta identificação. Usar `std::variant`, e não herança, tem um motivo: o laço de exposição chama `mtm` milhões de vezes, e com `std::visit` o compilador consegue *inline*. Para acrescentar um produto, inclua o tipo no `variant` e implemente `dates()`, `mtm()` e `pv_analytic()`.

**Trades em andamento.** Numa carteira real, quase todo trade já começou: `t0 < 0`, com hoje sendo `t = 0`. O passado não se simula; ele é **dado**. Os swaps agora aceitam dois campos novos:

| campo | o que é | de onde vem |
|---|---|---|
| `cdi_accrued` | fator CDI de `t0` até hoje | sistema de *boletagem* / B3 |
| `index_fixing` | `I(t0)` (IPCA) ou `S(t0)` (PTAX de início) | contrato |

O futuro sai do cubo: `fator CDI(t0, t) = cdi_accrued × β(t)/β(0)`. O MtM hoje tem fórmula fechada, porque o fixing remove a convexidade do *forward-start*:

```
DI x IPCA:  N [ (1+c)^τ · I(0)/I(t0) · P_real(0,T) − fator CDI(t0, 0) ]
DI x USD:   N [ (1 + c·dc/360) · S(0)/S(t0) · P_cupom(0,T) − fator CDI(t0, 0) ]
DI x Pré:   N [ (1+K)^τ · P_DI(0,T) − fator CDI(t0, 0) ]
```

O teste confere duas coisas para os três swaps em andamento: o MtM do cubo em `t = 0` bate com a fórmula, e o preço MC (média do payoff descontado) também.

No demo, os fixings saem da série histórica: PTAX e IPCA da data de início, e CDI acumulado mês a mês. **O CDI acumulado assim é aproximado**, porque usa a taxa do fim de cada mês para o mês seguinte. Na produção, esse número vem do sistema, com o fator diário exato.

### 3.3 CSA: cada parâmetro

O CSA (Credit Support Annex) diz quanto colateral cada lado entrega em função do MtM líquido `V`. A convenção de sinal em todo o código é **`C > 0` = colateral que NÓS recebemos**.

```
exigido(V) = max(V − TH_cpty, 0) − max(−V − TH_own, 0) + IA
```

| parâmetro (`Csa`) | significado | efeito |
|---|---|---|
| `threshold_cpty` | a contraparte só entrega o que passar disso | exposição sem colateral até TH |
| `threshold_own` | nosso threshold | idem, do nosso lado (afeta DVA e funding) |
| `independent_amount` | colateral fixo, independente de V (+ recebemos) | colchão contra o MPOR |
| `mta_cpty`, `mta_own` | chamadas menores que isso não acontecem | colateral "atrasa" até MTA |
| `rounding` | arredonda cada transferência | ruído pequeno |
| `mpor_days` | *margin period of risk* (dias úteis) | o risco que sobra com colateral perfeito |
| `margin_frequency_days` | periodicidade das chamadas | colateral velho entre uma chamada e outra (ver §3.5) |
| `rehypothecation` | o colateral recebido pode ser reusado | não afeta CVA, afeta muito o FVA (§6.3) |
| `currency` | moeda do colateral | só BRL a CDI aqui |

**O MPOR é o parâmetro mais importante.** Com threshold e MTA zero, o colateral parece eliminar o risco. Mas, quando a contraparte quebra, passa um tempo entre a última chamada de margem honrada e o fechamento das posições. Nesse tempo, o MtM continua andando, e é isso que sobra:

```
E(t) = V(t) − C(t),   C(t) = colateral exigido por V(t − MPOR)
```

Dez dias úteis é o padrão para bilaterais (Basileia exige 10 para netting sets comuns, 20 para grandes ou com disputas, e 5 para câmaras).

### 3.4 O modelo de colateral no código

Em `netting_set_profile`, o algoritmo por caminho é:

```
(com um CSA só; com vários CSAs, o mesmo laço roda por grupo de colateral: §9.2)
held = saldo de colateral hoje (NettingSet::collateral_balance) ou exigido(V(0))
para cada data de exposição t_i, em ordem:
    se t_i − MPOR > 0:
        V_lag = Σ_{k vivo em t_i} V_k(t_i − MPOR)          ← MtM na última chamada honrada
        held  = csa.call(held, V_lag)                      ← aplica MTA e rounding
    E = V(t_i) − held
    F = E                         (com reuso)
        V(t_i) − min(held, 0)     (sem reuso: o colateral recebido não financia nada)
```

E `Csa::call(held, v)` faz:

```
delta = exigido(v) − held
se 0 < delta < MTA_cpty  → não acontece (a contraparte entregaria pouco)
se −MTA_own < delta < 0  → não acontece (nós entregaríamos/devolveríamos pouco)
senão                    → held += round(delta)
```

O MTA torna o colateral **dependente do caminho**, porque o que se chama hoje depende do que já está em carteira. Por isso o laço é sequencial dentro de cada caminho.

**Por que só os trades "vivos em t" entram em `V_lag`.** Sem esse cuidado, um trade que vence dentro do MPOR cria um "pico" artificial. Suponha que nós devíamos 1,2 MM no T2 e tínhamos entregue esse colateral. Em `t` = vencimento, o T2 liquida e sai de `V(t)`. Mas `C(t)` ainda reflete `V(t − MPOR)`, que inclui o T2. Resultado: uma exposição de +1,2 MM que não existe, porque na liquidação o colateral volta. Pior, a regra do ponto da esquerda (§5.2) espalha esse pico, que dura no máximo 10 dias, por todo o intervalo da grade. A primeira versão deste código tinha esse problema: o CVA com CSA ia de 14 mil (grade de 6 meses) a 4 mil (grade de 2 semanas) sem convergir. O teste de regressão `CVA com CSA, trade vencendo no meio` pega isso.

Essa é uma **escolha de modelo**: assumimos que fluxos de caixa e colateral se acertam juntos na liquidação. O modelo "Classical+" de Andersen, Pykhtin e Sokol é mais realista: no MPOR, nós continuamos pagando os nossos fluxos e a contraparte para de pagar os dela, e aí os picos são parcialmente reais. É o exercício 6.

### 3.5 A frequência da margem escolhe a grade

A simulação anda na frequência com que o CSA chama margem. No motor genérico, `GridKind::FromCsa` decide sozinho:

| O CSA chama | Grade | Dias úteis entre datas |
|---|---|---|
| todo dia | diária | 1 |
| toda semana | semanal | 5 |
| a cada quinzena | quinzenal | 10 |
| todo mês, ou não há CSA | mensal | 21 |

- Toda data da grade tem chamada, com o MtM de `t − MPOR`.
- A semanal e a quinzenal têm também as datas mensais: as curvas andam em baldes de 21 dias, e os perfis de EPE e PFE saem por mês. Essas datas também têm chamada.
- Com mais de um CSA no netting set, vale a menor frequência. O CSA mais lento segue o próprio calendário, e o colateral dele fica parado entre as chamadas.
- A cotação e o `calcular_carteira` usam essa regra. As carteiras de demonstração têm CSA mensal. O motor dos capítulos 5 e 6 (`demo_xva`) ignora a frequência e chama em toda data da grade.

**Os CVAs ficam próximos.** Em toda grade, a exposição encontra um colateral com a idade do MPOR (três trades, até 3 anos, threshold de 100 mil, 4.000 cenários):

| CSA e grade | CVA |
|---|---|
| diária | 5.061 |
| semanal | 4.992 |
| quinzenal | 4.916 |
| mensal | 4.776 |

**O que essa escolha não vê.** Entre duas chamadas o colateral envelhece, e a exposição cresce com a raiz do tempo. Uma grade só com as datas de chamada nunca olha esses dias. Para medir, rode o mesmo CSA com `GridKind::Daily`, que mostra os dias entre as chamadas (threshold e MTA zero, 4.000 cenários):

| CSA, sempre na grade diária | CVA | Sobre o diário |
|---|---|---|
| diário | 4.610 | 1 |
| semanal | 4.967 | 1,08 |
| mensal | 6.395 | 1,39 |
| sem CSA (grade mensal) | 23.820 | 5,2 |

Com MPOR de 10 dias, o colateral do CSA mensal tem de 10 a 30 dias, e a média de `√(d/10)` é 1,39. Um atalho para incluir esse efeito sem a grade diária: somar meio intervalo de chamada ao MPOR. Na grade mensal, com MPOR de 20 dias, o CVA vai de 4.295 para 6.119.

**Trade que vence entre duas chamadas.** O colateral dele volta no dia, como em §3.4: o motor refaz a última chamada só com os trades vivos. Sem isso, o saldo dele sobra até a próxima chamada. Numa versão anterior deste código, o CVA do CSA mensal saía 8.364 em vez de 6.395, quase todo o excesso nos dois meses em que um trade vencia. Como achar esse tipo de erro: rode cada trade sozinho (dava 1,39 em todos) e depois olhe a razão das EPEs mês a mês.

**Custo.** Um swap pré x CDI, com 5.000 cenários e 14 threads. O tempo é o do preço com PFE e gregas, sem o estresse:

| Grade | 5 anos: datas | tempo | 20 anos: datas | tempo |
|---|---|---|---|---|
| mensal | 60 | 0,1 s | 239 | 0,6 s |
| quinzenal | 180 | 0,15 s | 717 | 1,3 s |
| semanal | 300 | 0,2 s | 1.195 | 2,5 s |
| diária | 1.260 | 0,9 s | 5.019 | 15 s |

### 3.6 Regra de bolso: quanto o CSA reduz a exposição

Seja `σ_V` a vol absoluta (em BRL por √ano) do MtM líquido. Num período `Δ`, `ΔV ≈ σ_V √Δ · Z`, e com média zero:

```
E[max(ΔV, 0)] = σ_V √Δ · E[max(Z,0)] = σ_V √Δ / √(2π) ≈ 0,4 · σ_V √Δ
```

- **Sem CSA**, `Δ = t`. A EPE cresce como `0,4 σ_V √t` (enquanto o trade não amortiza).
- **Com CSA perfeito**, `Δ = MPOR`. A EPE colateralizada fica **constante**, em `0,4 σ_V √MPOR`.

A razão entre as duas é `√(MPOR/t)`. Para MPOR = 10 du ≈ 0,04 ano e t = 2 anos, isso dá `√0,02 ≈ 14%`. O teste mede **14,3%** no pico do DI x USD 2y. Pelo mesmo motivo, MPOR de 20 du deve dar `√2 ≈ 1,41×` o CVA de 10 du. O demo mede `3.315 / 2.296 = 1,44`.

---

## 4. O perfil de exposição

`netting_set_profile(ns, mercado_simulação, mercado_apreçamento, cfg)` devolve, em cada data `t_i`:

| campo | definição | usa |
|---|---|---|
| `ee`, `pfe` | `E[max(E,0)]` e o quantil 97,5% de `max(E,0)` | PFE/limite (simulação na medida real) |
| `epe_disc` | `E[D(t) max(E,0)]` | CVA |
| `ene_disc` | `−E[D(t) min(E,0)]` (≥ 0) | DVA |
| `fund_pos_disc`, `fund_neg_disc` | `E[D max(F,0)]`, `−E[D min(F,0)]` | FCA, FBA |
| `epe_disc_uncollat` | igual a `epe_disc`, sem CSA | comparação |
| `epe_disc_standalone` | `Σ_k E[D max(V_k,0)]` | o ganho do netting |
| `collateral_mean` | `E[C]` | |
| `mean_v_disc` | `E[D(t) V(t)]` | conferência: é `V(0)` até o 1º vencimento |

A escolha de medida é a do capítulo 5: **PFE** simula na medida real com vol histórica, e **XVA** simula na neutra ao risco com vol implícita. Nos dois casos, o MtM futuro sai do modelo neutro ao risco. O demo roda as duas.

**Lendo o perfil do demo (seção 3).** Os degraus são os vencimentos:

```
       t |     EE (PFE)    PFE 97,5% |         EPE*         ENE*  EPE* s/ net |       E[D V]
    0.43 |        39198       504575 |       120991       502443      1876718 |      -381452
    0.57 |       291301      2240372 |       709835       646281      1852953 |        63554   ← T5 (paga USD) venceu
    1.00 |      1431998      2281845 |      1259908          144      1669162 |      1259763   ← T2 (recebe USD, −1,2MM) venceu
    2.08 |      1322912      3276183 |      1019556        65816      1198793 |       953739   ← T1 venceu
    2.51 |       257273      1252865 |       232652       244696       232652 |       -12045   ← T3 venceu; só sobra T4
```

- **`E[D V]` salta nos vencimentos.** Isso não é erro. Quando um trade liquida, o fluxo sai do netting set, então `E[D(t)V(t)] = V(0)` só vale antes do primeiro vencimento (o teste confere isso).
- **Depois que o T2 vence, a ENE* praticamente some** (144 BRL). O que sobra no netting set vale muito a nosso favor em quase todos os cenários.
- **A coluna "s/ net" é muito maior que a EPE* no início.** São trades que se compensam (recebe USD contra paga USD, recebe pré contra paga pré).

---

## 5. CVA

### 5.1 Derivação

Seja `τ` o momento do default da contraparte. A perda descontada é:

```
perda = LGD · max(E(τ), 0) · D(τ) · 1{τ ≤ T}
```

O CVA é o valor esperado na medida neutra ao risco. Condicionando em `τ`, que tem densidade `λ(t)Q_C(t)`:

```
CVA = LGD ∫₀ᵀ E[ D(t) max(E(t),0) | τ = t ] · λ(t) Q_C(t) dt
```

**Hipótese de independência** (sem wrong-way risk): a exposição não depende de quando a contraparte quebra. Então a esperança condicional vira a incondicional, `EPE*(t)`, e:

```
CVA = LGD ∫₀ᵀ EPE*(t) dPD_C(t)  ≈  LGD Σ_i EPE*(t_i) [Q_C(t_i) − Q_C(t_{i+1})]
```

**Por que a EPE é descontada e não a perda média em BRL futuro.** `D(t)` está dentro da esperança, então juros e exposição correlacionados são tratados certo. Um DI x Pré recebendo pré vale mais justamente quando os juros caem e `D(t)` sobe. Calcular `E[max(V,0)] · P(0,t)` seria outra coisa.

### 5.2 Discretização no tempo

`compute_xva` usa o **ponto da esquerda**: `EPE*(t_i)` vale para todo `[t_i, t_{i+1})`. Os erros:

- **Sem CSA**, a EPE varia suavemente, e o erro é `O(max_dt)`. A seção 6 do demo mostra 39.187 (6 meses), 39.290 (3 meses), 39.544 (1 mês) e 39.562 (2 semanas).
- **Com CSA**, `EPE*(0) = 0`, porque o colateral de hoje cobre `V(0)`. Ela salta para o nível do MPOR logo depois. Com uma grade grossa, o primeiro intervalo inteiro entra com exposição zero, e isso **subestima** o CVA (2.178 com 6 meses, 2.327 com 2 semanas). Use `max_dt` de 1 mês ou menos com CSA.

**Uma armadilha que o teste pega:** o CVA de um único trade, sem CSA, calculado por `compute_xva` bate até a 4ª casa com o `cva()` do capítulo 5. Esses dois cálculos usam a mesma grade e a mesma regra, então a concordância é exata **por construção**. Isso não prova que a discretização está certa; só prova que os dois códigos são consistentes. O que prova a exatidão é o teste contra a fórmula fechada (§5.3).

### 5.3 O teste contra fórmula fechada (DI x Pré no Hull-White)

Para um DI x Pré que começa hoje, recebendo pré, `D(t)V(t) = N[A·X − 1]`, com `A = (1+K)^τ` e `X = D(t)P(t,T)`. No HW, `ln X` é normal (soma de `∫x` e `x`, ambos gaussianos), com `E[X] = P(0,T)`. Para a variância:

```
ln X = −I(t) − B(T−t) x(t) + determinístico
I(t) + B(T−t) x(t) = σ ∫₀ᵗ [B(t−u) + B(T−t) e^{−a(t−u)}] dW_u = σ ∫₀ᵗ B(T−u) dW_u
Var[ln X] = σ² ∫₀ᵗ B(T−u)² du
```

(A identidade do meio é `B(t−u) + B(T−t)e^{−a(t−u)} = B(T−u)`; confira expandindo `B(x) = (1−e^{−ax})/a`.) Daí:

```
EPE*(t) = N [ A P(0,T) Φ(d₁) − Φ(d₂) ],   d₁ = [ln(A P(0,T)) + v/2]/√v,  d₂ = d₁ − √v
```

É o Black de uma call sobre `X` com strike `1/A`. O teste compara a EPE* do Monte Carlo com essa fórmula em todas as datas da grade: o erro máximo é 1,1% com 40 mil caminhos, e o CVA erra 0,7%.

### 5.4 Bilateral: DVA e a ponderação por sobrevivência

O DVA é o espelho do CVA: a perda que a contraparte tem se **nós** quebrarmos, que para nós é um ganho.

```
DVA = LGD_B Σ_i ENE*(t_i) [Q_B(t_i) − Q_B(t_{i+1})] · Q_C(t_i)
```

**Primeiro a quebrar** (`survival_weighting = true`). Só perdemos com o default da contraparte se ainda estivermos vivos, então o CVA é multiplicado por `Q_B(t_i)` e o DVA por `Q_C(t_i)`. Com isso, `CVA − DVA` é o valor bilateral consistente. No demo, desligar a ponderação sobe o CVA de 39.544 para 40.305 (+2%, o efeito do nosso PD de ~4% em 3 anos).

**O paradoxo do DVA.** A seção 7 do demo mostra que **piorar o nosso crédito** em 10 bp aumenta o DVA em 704 BRL. Contabilmente, isso é lucro. É verdadeiro como preço: a contraparte aceitaria pagar menos por esse benefício. Mas não é um lucro que se possa realizar ou proteger, porque não dá para vender proteção sobre si mesmo. Por isso:

- **Basileia exclui o DVA do capital.**
- **Muitas mesas não o repassam ao cliente.**
- **IFRS 13 exige que ele seja contabilizado.**

Saiba qual convenção a sua instituição usa antes de comparar números.

### 5.5 Os cenários de CSA do demo

```
  cenario                               CVA        DVA        FCA        FBA        FVA       total
  sem CSA                             39544       4852      15657          0      15657       50350
  sem CSA e sem netting               65118      17106      15657          0      15657       63669
  CSA TH 0, MTA 0, MPOR 10du           2296       1031        937          0        937        2202
    + MTA 500k, rounding 100k          4388       1670       1766          0       1766        4484
  CSA TH 2MM (os dois lados)          35856       4465      14173          0      14173       45564
  CSA assimetrico (TH cpty 5MM)       40140        509      15906          0      15906       55536
  CSA MPOR 20du                        3315       1438       1352          0       1352        3229
  CSA sem reuso do colateral           2296       1031      15946          0      15946       17211
```

- **CSA cheio corta o CVA em 94%.** O que sobra é o risco do MPOR (§3.6).
- **O MTA de 500 mil quase dobra o CVA colateralizado.** Num netting set de 63 MM, 500 mil parece pouco, mas é comparável à variação do MtM em 10 dias.
- **Threshold de 2 MM devolve quase todo o CVA.** O MtM líquido raramente passa de 2 MM, e abaixo disso não há colateral.
- **CSA assimétrico dá CVA *maior* que sem CSA (40.140 > 39.544).** É o resultado mais instrutivo da tabela. Nós entregamos colateral sempre que devemos, e a contraparte só entrega acima de 5 MM. Quando ela quebra, o colateral que **nós** entregamos está com ela. Se, durante o MPOR, o MtM se moveu a nosso favor, perdemos o MtM **e** o colateral entregue a mais. Colateral entregue é exposição (a menos que esteja segregado).
- **"Sem reuso" não muda o CVA, mas faz o FVA voltar quase ao valor sem CSA.** Ver §6.3.

### 5.6 Wrong-way risk (fora do `compute_xva`, modelado em outros módulos)

O `compute_xva` deste capítulo supõe `E(t)` e `τ` independentes. É a hipótese mais forte do capítulo. Ela falha justamente nos casos mais perigosos:

- **Exportador que recebe USD conosco** (nós recebemos BRL pré e pagamos dólar): se o real se valoriza muito, o exportador sofre (mais chance de default) **e** o swap vale a nosso favor (mais exposição). É *wrong-way*.
- **Banco brasileiro que vende proteção de crédito soberano brasileiro.**
- **Garantia correlacionada com a contraparte:** ações da própria empresa, ou títulos do mesmo grupo.

**O que o projeto já tem:**

| Modelo | O que faz | Onde |
|---|---|---|
| Salto do câmbio no default | o dólar pula quando o cliente quebra; está no motor único e na cotação | [salto_cambio_default.md](salto_cambio_default.md) |
| Intensidade estocástica | crédito CIR++ ou gaussiano correlacionado com os juros, com o CVA caminho a caminho | [hjm_multifator_vs_hull_white.md §13](hjm_multifator_vs_hull_white.md) |

**Outra forma, como exercício (o 5):** torne `λ` estocástico, por exemplo `λ(t) = λ₀(t)·exp(β·Z_FX(t) − β²t/2)` com `Z_FX` o choque do câmbio no cubo. Depois calcule `E[D(t) max(E,0) λ(t) Q(t)]` caminho a caminho. O CVA passa a depender de β, que é difícil de calibrar. Na prática se usa um stress ou um multiplicador (o α = 1,4 de Basileia incorpora, entre outras coisas, isso).

---

## 6. FVA

### 6.1 De onde vem o custo de funding

A mesa fecha um swap **sem CSA** com o cliente e faz o hedge no mercado (B3 ou outro banco), **com** margem/CSA. Quando o swap com o cliente vale +V para nós, o hedge vale −V. Pelo hedge, nós entregamos V de margem, mas o cliente não nos entrega nada. Esse caixa tem que ser captado pela tesouraria a **CDI + s_b**. A margem do hedge rende CDI, e o spread `s_b` é o custo. Quando o swap vale −V, recebemos margem do hedge e não entregamos nada ao cliente. Esse caixa é aplicado a **CDI + s_l** (normalmente `s_l ≈ 0`, porque caixa sobrando rende CDI).

```
FCA = ∫₀ᵀ s_b(t) E[D(t) max(F(t), 0)] Q_C(t) Q_B(t) dt
FBA = ∫₀ᵀ s_l(t) E[D(t) max(−F(t), 0)] Q_C(t) Q_B(t) dt
FVA = FCA − FBA
```

`Q_C·Q_B` aparece porque o funding para quando qualquer um dos dois quebra. Esta é a abordagem de "desconto": FVA como integral da exposição de funding contra o spread. É a versão simétrica e simplificada de Burgard e Kjaer.

### 6.2 Uma identidade que explica o FVA

Suponha `s_b = s_l = s`, sem default, sem CSA e com um swap só. Então `FCA − FBA = s ∫₀ᵀ E[D(t) V(t)] dt`. Antes do vencimento, `E[D(t)V(t)] = V(0)` (martingal), e portanto:

```
FVA = s · V(0) · T
```

**Com spreads simétricos, o FVA não depende da volatilidade.** Ele é só o custo de carregar o valor presente `V(0)` durante a vida do trade, que é o mesmo que descontar a CDI + s em vez de CDI. O teste mede 11.375 contra a fórmula 11.229. O que torna o FVA uma opção é a **assimetria** `s_b ≠ s_l`. Com `s_l = 0`, o FCA depende de `E[D max(F,0)]`, que cresce com a volatilidade. Um swap no par (`V(0) = 0`) tem FVA simétrico zero, mas FCA assimétrico positivo.

### 6.3 Exposição de funding e reuso do colateral

```
com reuso:  F = V − C          (o colateral recebido financia a posição)
sem reuso:  F = V − min(C, 0)  (o recebido fica parado; o entregue ainda precisa ser captado)
```

No demo, com CSA e reuso, o FCA cai de 15.657 para 937. Sem reuso, ele volta a 15.946: o CVA é o mesmo, mas o colateral recebido não ajuda o funding. Isso acontece com colateral segregado (IA e margem inicial, que por regra não podem ser reusados), com títulos que não podem ser repassados, ou com depósito em conta vinculada.

**O FVA é calculado no MtM líquido**, mesmo sem netting. O caixa é da tesouraria, não da contraparte, e o funding é fungível entre trades. Por isso o FCA é o mesmo nas linhas "sem CSA" e "sem netting".

### 6.4 Curvas de funding

Há duas escolhas comuns para `s_b(t)`:

1. **A curva de captação da tesouraria** (FTP, *funds transfer pricing*): o que a tesouraria cobra das mesas. É `FUND_BORROW` no arquivo.
2. **Derivada do nosso crédito:** `s_b(t) = λ_B(t)·LGD_B` (`SpreadCurve::from_credit`). É o spread "justo" de um credor que só cobra a perda esperada.

### 6.5 Dupla contagem DVA x FBA

Se `s_b = λ_B·LGD_B`, então o FBA (benefício de aplicar caixa a CDI + s_b) e o DVA (benefício do nosso default) são **o mesmo dinheiro contado duas vezes**. O spread que economizamos ao "tomar emprestado" do cliente é exatamente a compensação pelo nosso risco de default. As convenções de mercado são:

- **CVA + DVA + FCA, sem FBA.** O DVA já é o benefício.
- **CVA + FCA + FBA, sem DVA.** O FBA é o benefício realizável, porque o caixa existe.
- **Separar o spread de funding em parte de crédito e parte de liquidez,** e aplicar DVA à primeira e FBA só à segunda.

O código calcula os quatro; a política escolhe quais somar. `XvaResult::total()` soma todos (`CVA − DVA + FCA − FBA`), e o demo usa FBA = 0 (`s_l = 0`) justamente para evitar essa sobreposição.

### 6.6 O que não está modelado no funding

- **Remuneração do colateral diferente do CDI** (ColVA): colateral em USD, ou em títulos com *haircut*.
- **Margem inicial** (MVA, em [mva.md](mva.md)): o custo de captar a margem inicial bilateral (UMR) ou a da câmara.
- **Funding na medida real.** O FVA é um preço, então usa a medida neutra ao risco, como o CVA.

---

## 7. Sensibilidades

A exposição não depende das curvas de crédito e funding. Uma sensibilidade a spread é, portanto, só uma segunda chamada de `compute_xva` com a curva movida, sem nova simulação. É assim que o demo calcula:

```
                                           dCVA       dDVA       dFVA
  spread da contraparte +10bp              2073         -9        -43
  nosso spread +10bp                       -108        704        -43
```

- **CS01 do CVA ≈ 2.073 BRL/10 bp.** Isso bate com a regra `CVA ≈ s̄ × Σ EPE·dt`: com spread médio de ~190 bp, `2.073/39.544 ≈ 10/190`.
- **Os termos cruzados vêm da ponderação por sobrevivência.** A contraparte com mais risco reduz o DVA e o FVA, porque é mais provável que o trade termine antes.
- **Sensibilidades ao mercado** (DI, câmbio, vols) **exigem resimular**. Com AAD, isso seria levar `compute_xva` para dentro do payoff, como no exercício 5 do README. A dificuldade é que `max(·,0)` e o quantil do PFE não são diferenciáveis em todo ponto, mas a EPE é. É o exercício 7 deste capítulo.

---

## 8. Como usar no seu código

```cpp
// mercado XVA (capítulo 5)
const TwoWayCalibration cal = calibrate_two_ways(hist, layout, implied, {PfeDrift::Zero, PfeDrift::RateDifferential});
const Market& m = cal.xva;

// curvas de crédito e funding
const CreditQuotes cq = load_credit_quotes("data/credit_spreads_ilustrativo.csv");
const DiscountFn df = [&](double t) { return df0(m, 0, t); };
const XvaInputs in{cq.curve("CORP_A"), cq.curve("OWN"), cq.funding("FUND_BORROW"), cq.funding("FUND_LEND"), true};

// netting set
NettingSet ns("NS-001", "Corp A S.A.", "CORP_A");
ns.add_trade({"T1", "2024-11-29", "rates", SwapDiPre{-1.99, 2.01, 0.1423, 2e7, true, /*cdi_accrued*/ 1.27}});
ns.add_trade({"T2", "2025-11-28", "fx", SwapDiUsd{-1.0, 1.0, 0.0351, 1.5e7, 0, true, 1.14, /*PTAX t0*/ 5.33}});
Csa csa;  csa.mpor_days = 10;  csa.mta_cpty = csa.mta_own = 5e5;
ns.set_csa(csa);

// exposição (uma simulação) e XVA (barato)
XvaConfig cfg;  cfg.n_sims = 20000;  cfg.max_dt = 1.0 / 12.0;
const NettingSetProfile e = netting_set_profile(ns, m, m, cfg);   // para PFE: (ns, cal.pfe, m, cfg)
const XvaResult x = compute_xva(e, in);
// x.cva, x.dva, x.fca, x.fba, x.fva(), x.cva_i[...] (contribuição por intervalo)
```

**Custo.** `n_sims × n_datas × n_trades` chamadas de `mtm`, o dobro com CSA (o MtM em `t − MPOR`). O demo, com 10 mil caminhos, 5 trades e grade mensal, calcula 17 perfis em ~4 s.

---

## 9. Portfólio, CSA por trade e FVA no líquido

Código: `Portfolio` e `CollateralGroup` em [`netting.hpp`](../../include/qf/xasset/netting.hpp); `portfolio_profile` e `compute_portfolio_xva` em [`xva.hpp`](../../include/qf/xasset/xva.hpp). Demo: seção 8 do `demo_xva`. Testes: `CSA por trade` e `Portfolio` no `test_xva`.

### 9.1 A hierarquia

```
Portfolio  "Livro de derivativos BRL"
 ├── NettingSet NS-001   contraparte Corp A, curva CORP_A, sem CSA
 │     └── Trade T1..T5  (instrumento, nocional, datas, fixings)
 ├── NettingSet NS-002   contraparte Banco X, curva BANK_CDS, CSA do netting set (TH 0)
 │     ├── Trade B1      → cai no CSA do netting set
 │     └── Trade B2      → CSA próprio "CSA-2025" (TH 1 MM)
 └── NettingSet NS-003   contraparte Corp B, curva CORP_A (proxy), sem CSA
       └── Trade C1
```

Cada nível tem um papel diferente no cálculo:

| nível | o que define | onde entra |
|---|---|---|
| **Portfolio** | o conjunto que a tesouraria financia | o **FVA** é calculado no líquido do livro |
| **NettingSet** | o que se compensa **no default** (ISDA/CGD) e qual curva de crédito usar | a **exposição** `max(Σ V_k − Σ C_g, 0)`, o **CVA** e o **DVA** |
| **grupo de colateral (CSA)** | quanto colateral é trocado e com que regra | `C_g(t)` |
| **Trade** | o instrumento e, opcionalmente, um CSA próprio | `V_k(t)` |

O ponto central: **netting e colateral são acordos diferentes**. O netting set diz *o que se soma quando a contraparte quebra*. O CSA diz *quanto colateral foi trocado antes disso*. Na maioria dos casos há um CSA por netting set e os dois coincidem, mas nada obriga isso.

### 9.2 CSA por trade: grupos de colateral

Quando um trade tem um CSA próprio? Exemplos reais:

- **Migração de CSA.** Trades novos sob um CSA novo (por exemplo, com threshold zero por regra regulatória), enquanto os antigos continuam no CSA legado. Ambos estão sob o mesmo ISDA, portanto no mesmo netting set.
- **Margem específica de um trade**, negociada à parte (um trade grande ou estruturado).
- O SA-CCR de Basileia trata isso explicitamente: "netting set com vários *margin agreements*".

No código, cada CSA vira um **grupo de colateral**, que olha só para os seus trades:

```
C_g(t) = regra do CSA g aplicada a V_g(t − MPOR_g),     V_g = Σ_{k em g, vivo em t} V_k
E(t)   = Σ_k V_k(t) − Σ_g C_g(t)                        ← o netting continua sobre TODOS os trades
F(t)   = Σ_k V_k(t) − Σ_g C_g^fund(t)                   C_g^fund = C_g (com reuso) ou min(C_g, 0) (sem reuso)
```

Cada grupo tem o seu threshold, MTA, MPOR (as datas `t − MPOR_g` de todos os grupos entram no cubo), saldo e reuso.

**Regras de associação** (`NettingSet::collateral_groups()`):

1. Um trade com `csa` próprio usa esse CSA. Isso vale **mesmo que o netting set tenha CSA**: o do trade substitui.
2. Um trade sem CSA próprio usa o CSA do netting set, se houver. Senão, ele fica sem colateral, mas continua no netting.
3. Os grupos são identificados pela `key`:
   - CSAs de trade com o mesmo `Csa::id` formam **um** grupo, e os termos precisam ser idênticos. Termos diferentes com o mesmo id geram exceção.
   - Um CSA de trade sem `id` vira um grupo só daquele trade, com chave `trade:<id do trade>`.
   - O CSA do netting set tem chave igual ao seu `id`, ou `ns:<id do netting set>` se não tiver id. Se um trade usar o mesmo id do CSA do netting set, ele entra nesse grupo.
4. O saldo de hoje vem de `set_collateral_balance(key, valor)`. Sem saldo informado, o código assume o exigido em `V_g(0)`. Um saldo para uma chave que não existe gera exceção no `validate()`.
5. **Netting não executável ⇒ nenhum colateral é reconhecido.** É uma simplificação conservadora: onde o ISDA não vale, o colateral também é incerto. Se quiser reconhecê-lo, cada trade vira o seu próprio netting set, com o seu CSA.

**Um CSA ou vários?** Os testes mostram as duas faces:

- **Com threshold e MTA zero**, a regra `exigido(V) = V` é **linear**. Um CSA por trade dá exatamente o mesmo colateral total que um CSA único, porque `Σ_g V_g = V`. O teste confere isso até 3·10⁻¹¹.
- **Com threshold**, vários CSAs deixam **mais** exposição: cada grupo tem o seu threshold, então o descoberto pode chegar a `n × TH`. Também há "anti-netting" de colateral, como no exemplo abaixo.

  Exemplo: o grupo 1 vale +5 MM (a contraparte entrega) e o grupo 2 vale −5 MM (nós entregamos). Com CSA único, `V = 0` e ninguém entrega nada. Com dois CSAs, os dois entregam 5 MM. A exposição líquida é a mesma, `0 − (5 − 5) = 0`, mas **nós entregamos 5 MM que só voltam se a contraparte não quebrar**. Se ela quebrar e o colateral não for segregado, perdemos esse colateral entregue. O modelo trata isso corretamente, porque `E = V − Σ C_g` considera o colateral entregue como exposição.

  O teste com TH = 400k mede: Σ EPE de 6,31 MM com dois CSAs contra 6,02 MM com um.

### 9.3 Um cubo para o portfólio inteiro

`portfolio_profile` gera **um único cubo**. Todos os trades de todos os netting sets veem os mesmos cenários. Isso é obrigatório por dois motivos:

1. **Netting dentro do netting set.** É a mesma razão do §3.1.
2. **Compensação de funding entre netting sets.** `max(F_A + F_B, 0)` só faz sentido se `F_A` e `F_B` vêm do **mesmo** cenário. Simulações independentes dariam um número sem significado.

A grade de exposição é a do portfólio: a união das datas de todos os trades, refinada por `max_dt`. A grade de cada netting set é o **prefixo** dela até o seu vencimento. Consequência prática: o CVA de um netting set calculado dentro do portfólio pode diferir um pouco do calculado isolado, porque a grade do portfólio tem mais pontos. É o mesmo efeito de discretização do §5.2. No demo, o NS-001 dá 39.469 no portfólio contra 39.544 isolado (−0,2%). Quando as datas coincidem, o cubo é o mesmo e o resultado é idêntico bit a bit (teste `mesmas datas -> mesmo cubo`).

**Custo e memória.**

- **Chamadas de `mtm`:** são `n_sims × Σ_ns (n_datas_ns × n_trades_ns)`, mais as datas defasadas de cada grupo com CSA.
- **Cubo:** `n_sims × n_passos × (1 + R + M) × 8 B`. Não depende do número de trades, mas o número de passos cresce com a união das datas.
- **PFE:** guarda `max(E, 0)` e `max(V, 0)` por caminho, data e netting set, ou seja `2 × n_sims × n_datas × n_netting_sets × 8 B`. Num livro grande, esse é o termo dominante. Para centenas de netting sets, troque o quantil exato por um quantil em streaming ou calcule a PFE à parte.

### 9.4 CVA e DVA somam por netting set

A perda pelo default de uma contraparte que tem vários netting sets conosco é:

```
perda = Σ_{ns dessa contraparte} LGD · max(E_ns(τ), 0)
```

Os netting sets **não** se compensam entre si: essa é justamente a definição de netting set. Como a esperança é linear,

```
CVA_portfólio = Σ_ns CVA_ns,    cada um com a curva da sua contraparte (NettingSet::credit_curve)
DVA_portfólio = Σ_ns DVA_ns     (o nosso default encerra todos, mas cada ns contribui com o seu ENE*)
```

Isso vale mesmo quando dois netting sets são da **mesma** contraparte, porque a soma de máximos já está na fórmula. O que **não** vale é somar os CVAs de trades isolados (§3.1). A soma por netting set é exata dado o perfil. Quem acopla os netting sets é o *wrong-way risk* e a correlação de defaults no DVA/FCA, que não estão modelados.

O `PortfolioXvaInputs::counterparties` é um mapa *nome da curva → CreditCurve*. Vários netting sets podem usar a mesma curva: no demo, NS-001 e NS-003 usam a `CORP_A` como *proxy*, que é o procedimento usual para contrapartes sem spread observável (§2.4). Se faltar uma curva, a função lança exceção em vez de assumir zero.

### 9.5 FVA: o funding não soma

A tesouraria não capta por netting set, ela capta **o líquido do livro**. O caixa que um netting set libera (`F < 0`, por exemplo colateral recebido e reutilizado) financia o que outro consome. Por isso:

```
F_port(t) = Σ_ns F_ns(t)                          (caminho a caminho, no mesmo cubo)
FCA_port  = Σ_i s_b(t_i) · E[D max(F_port, 0)](t_i) · Q_B(t_i) · Δt_i
FBA_port  = Σ_i s_l(t_i) · E[D max(−F_port, 0)](t_i) · Q_B(t_i) · Δt_i
```

Como `max(Σ F, 0) ≤ Σ max(F, 0)`, o FCA do portfólio é **menor ou igual** à soma dos FCAs isolados, caminho a caminho. O teste confere isso. Com dois swaps espelhados em contrapartes diferentes, o FCA do portfólio é **zero**, enquanto a soma dos isolados dá 8.458.

**Insight: o benefício só existe porque `s_b ≠ s_l`.** Com `s_b = s_l = s`:

```
FCA − FBA = s · (E[D F⁺] − E[D F⁻]) = s · E[D F]      ← linear em F
```

Uma função linear soma, então o FVA do portfólio fica igual à soma dos isolados. É a identidade do §6.2. O "benefício de compensação de funding" é exatamente o valor da **opção** que a assimetria de spreads cria. No demo, `s_l = 0`, que é o caso mais assimétrico, e o benefício é de 9.179 sobre um FVA isolado de 32.921 (28%).

**A ponderação por sobrevivência no FVA do portfólio.** No netting set isolado, o peso é `Q_C · Q_B`: o funding para quando a contraparte ou nós quebramos. No portfólio, o default de **uma** contraparte encerra só o funding do netting set dela. O certo seria

```
E[ D · max( Σ_ns 1{τ_ns > t} F_ns , 0 ) ]
```

e os indicadores de default **não saem** do `max`. Um `Q_C` por netting set não cabe ali sem guardar cada caminho de cada netting set, o que tornaria a exposição dependente do crédito e acabaria com as sensibilidades sem resimular. O código usa **só `Q_B(t)`**, ou seja, trata como se as contrapartes sobrevivessem para fins de funding. Isso superestima um pouco o FCA. A ordem de grandeza do erro é `1 − Q_C` (com 200 bp de spread, ~3% em 1 ano). Para um netting set sozinho, sem ponderação, os dois métodos coincidem exatamente (teste `portfolio de um netting set`). O exercício 11 faz o cálculo exato, sorteando os defaults.

Para usar o FVA somado por netting set (por exemplo, para comparar com uma política que cobra funding por cliente), use `FundingNetting::NettingSet`. O resultado guarda os dois números: `fca/fba` e `fca_standalone/fba_standalone`.

### 9.6 O demo (seção 8, 10 mil caminhos)

| netting set | V(0) | CVA | DVA | FCA isolado |
|---|---|---|---|---|
| NS-001 Corp A, 5 trades, sem CSA | −388.046 | 39.469 | 4.829 | 15.644 |
| NS-002 Banco X, CSA TH 0 + B2 em CSA-2025 (TH 1 MM) | 131.847 | 14.095 | 8.168 | 7.487 |
| NS-003 Corp B, IPCA 6y, sem CSA | −133.761 | 24.267 | 17.761 | 9.791 |
| **portfólio** | −389.960 | **77.831** | **30.758** | soma 32.921 → **líquido 23.743** |

Como ler:

- **NS-002 tem CSA e ainda assim um CVA de 14 mil.** O demo decompõe esse número. Só o B1, com threshold zero, dá 7.280: é o risco de MPOR de um swap de 30 MM e 5 anos (§3.6), que nenhum CSA remove. Pôr o B2 no mesmo CSA leva a 10.803, porque o MPOR passa a valer sobre uma carteira maior. Deixá-lo no CSA-2025, com threshold de 1 MM, leva a 14.095: os 3.292 a mais são o custo do threshold do CSA de trade.
- **O DVA do NS-003 é alto** (17.761) porque o trade nasce contra nós (cupom 20 bp abaixo do par), e o ENE* dura 6 anos.
- **O FVA cai 28% no líquido**, porque os netting sets têm sinais opostos de `V` em boa parte dos cenários (NS-001 e NS-003 negativos, NS-002 positivo).

### 9.7 Alocação: quem paga o FVA?

O FVA do portfólio não é aditivo, então "o FVA do netting set X" deixa de ser um número único. Há três escolhas comuns:

1. **Isolado** (`by_set[j].fca`): soma mais que o total. É justo com quem não se beneficia, mas cobra a mais no agregado.
2. **Incremental**: `FVA(portfólio) − FVA(portfólio sem X)`. É o que deve ir para o preço de um trade novo (é o mesmo argumento do CVA incremental, exercício 8). A soma dos incrementais **não** fecha no total.
3. **Euler / marginal**: `FVA_X = d FVA(portfólio + ε·X)/dε` em ε = 1. Para funções homogêneas de grau 1 (como `max(Σ F, 0)`), a soma fecha exatamente no total. Caminho a caminho, a contribuição de X é `s_b · D · F_X · 1{F_port > 0}`. Exercício 10.

### 9.8 Como usar

```cpp
NettingSet a("NS-001", "Corp A", "CORP_A");
a.add_trade({"T1", "2024-11-29", "rates", SwapDiPre{...}});

NettingSet b("NS-002", "Banco X", "BANK_CDS");
Csa principal;                                   // TH 0, MTA 0, MPOR 10du
Csa novo;  novo.id = "CSA-2025";  novo.threshold_cpty = novo.threshold_own = 1e6;
b.add_trade({"B1", "...", "rates", SwapDiPre{...}});              // usa o CSA do netting set
b.add_trade({"B2", "...", "fx",    SwapDiUsd{...}, novo});        // CSA próprio
b.set_csa(principal);
b.set_collateral_balance("CSA-2025", 2.5e5);    // saldo de hoje no grupo do CSA novo

Portfolio pf("livro");
pf.add(a).add(b);                               // recusa ids repetidos (netting set e trade)

PortfolioXvaInputs in;
in.counterparties.emplace("CORP_A", cq.curve("CORP_A"));
in.counterparties.emplace("BANK_CDS", cq.curve("BANK_CDS", df));
in.own = cq.curve("OWN");  in.borrow = cq.funding("FUND_BORROW");  in.lend = cq.funding("FUND_LEND");
// in.funding = FundingNetting::NettingSet;     // para somar o FVA por netting set

const PortfolioProfile pp = portfolio_profile(pf, m, m, cfg);       // uma simulação
const PortfolioXvaResult r = compute_portfolio_xva(pf, pp, in);    // barato: repita com outras curvas
// r.cva, r.dva, r.fca, r.fba, r.fva(), r.fva_standalone(), r.funding_netting_benefit()
// r.at("NS-002").cva, pp.at("NS-002").epe_disc, ...
```

---

## 10. Limitações, em ordem de importância

1. **Sem wrong-way risk** (§5.6).
2. **Spreads ilustrativos.** Troque o arquivo pelos spreads reais e pela política de *proxy* de crédito.
3. **CSA só nas datas da grade.** O efeito do MTA é aproximado (§3.5).
4. **Sem fluxos no MPOR.** Os trades liquidam com o colateral (§3.4).
5. **Só swaps com troca final.** Trades com fluxos intermediários (NDF com fixings, swaps com pagamentos periódicos) exigem que `mtm` exclua os fluxos já pagos, e que o grid tenha as datas de pagamento.
6. **Colateral só em BRL a CDI.** Não há ColVA nem *haircut*.
7. **Margem inicial só no MVA,** e com o perfil informado ([mva.md](mva.md)). A redução de exposição que a IM recebida traz não está aqui.
8. **Hull-White 1F nas curvas** (limitação do capítulo 5): a vol do DI por prazo não é reproduzida, e isso afeta a exposição de trades longos.
9. **FVA do portfólio pondera só por `Q_B`** (§9.5): ignora que o default de uma contraparte encerra o funding do netting set dela.

---

## 11. Exercícios

1. **Triângulo vs bootstrap.** Com a curva `BANK_CDS`, compare o CVA usando o bootstrap de CDS com o CVA usando o triângulo (`credit_from_zero_spreads` sobre os mesmos spreads). Explique a diferença pela §2.3. Ela muda se o DI cair para 5%?
2. **Recuperação.** Com o spread fixo, varie a recuperação de 20% a 60% e veja o CVA quase não mudar (§2.2). Depois fixe λ e varie a recuperação: aí ele muda linearmente. Qual dos dois experimentos corresponde a "a contraparte tem uma garantia real"?
3. **Independent amount.** Ponha um IA de 1 MM a favor da contraparte entregar (`independent_amount = 1e6`). Quanto o CVA colateralizado cai? E o FVA, se o IA for segregado (`rehypothecation = false`)?
4. **Ordem de grandeza do MPOR.** Verifique a regra da §3.6 para 5, 10, 20 e 40 du. Onde ela deixa de valer, e por quê? (Pense no prazo restante dos trades.)
5. **Wrong-way risk.** Faça `λ` depender do câmbio do cenário (§5.6), com um exportador que recebe pré e paga USD conosco. Mostre o CVA como função de β ∈ [−2, 2].
6. **Classical+.** No MPOR, faça os nossos fluxos serem pagos e os da contraparte não. Isso recria os picos nos vencimentos. Meça o efeito no CVA e discuta qual hipótese é mais conservadora.
7. **CVA com AAD.** Leve `max(V − C, 0)` e a soma do CVA para dentro de um payoff em `Number`, com o `Pricer` também em `Number`, e obtenha a sensibilidade do CVA a todos os 39+ parâmetros numa propagação. Compare com bump num vértice do DI.
8. **Incremental CVA.** Para um trade novo, o CVA **incremental** é `CVA(netting set + trade) − CVA(netting set)`. Mostre que ele pode ser negativo, e explique por que é ele (não o CVA *stand-alone*) que deve ir para o preço ao cliente.
9. **FVA de um swap par.** Com `s_b = 100 bp` e `s_l = 0`, calcule o FCA de um DI x Pré 5y par e mostre que ele cresce com σ do DI. Por que ele seria zero com `s_l = s_b`? (§6.2)
10. **Alocação de Euler.** Guarde, por caminho, `1{F_port > 0}` e calcule a contribuição de cada netting set `s_b Σ_i E[D F_ns 1{F_port>0}] Q_B Δt`. Confira que a soma fecha em `FCA_port` e compare com o isolado e o incremental.
11. **FVA com defaults sorteados.** Para cada caminho, sorteie `τ_ns` da curva de cada contraparte (independente do mercado) e calcule `E[D max(Σ 1{τ_ns > t} F_ns, 0)]`. Meça o viés do atalho `Q_B` só, e veja como ele cresce com o spread das contrapartes.
12. **Migração de CSA.** No NS-002, mova o B2 para o CSA principal (tire o `csa` do trade) e meça a queda do CVA. Depois faça o contrário: ponha o B1 também no CSA-2025. Qual a diferença entre um CSA com TH 1 MM para os dois trades e dois CSAs com TH 1 MM cada?
13. **Mesma contraparte, dois netting sets.** Divida o NS-001 em dois netting sets da mesma Corp A (por exemplo, juros e câmbio, como se fossem dois ISDAs). Quanto o CVA sobe? Esse é o valor de negociar um ISDA único.

---

## 12. Checklist antes de confiar num CVA/FVA

- [ ] **`E[D(t) V(t)] = V(0)` antes do 1º vencimento**, no mercado XVA (`mean_v_disc`). Se falhar, o problema é no modelo ou no `mtm`, não no crédito.
- [ ] **`V(0)` do cubo bate com `pv_analytic`** de cada trade, inclusive os em andamento. Confira os fixings.
- [ ] **A curva de crédito reprecifica os spreads de entrada** (`zero_spread` ou `cds_par_spread`), e não há hazard negativo.
- [ ] **A PD de 1 ano faz sentido** frente ao rating da contraparte (lembre: neutra ao risco > histórica).
- [ ] **O CVA converge na grade** (`max_dt` 1 mês vs 2 semanas), principalmente com CSA.
- [ ] **O erro de Monte Carlo do CVA é pequeno** frente à materialidade: rode com duas sementes.
- [ ] **O CSA está modelado como está assinado**: threshold e MTA de cada lado, IA, moeda e reuso.
- [ ] **Há wrong-way risk evidente?** Exportador/importador com câmbio, garantia correlacionada. Se houver, o número independente é otimista.
- [ ] **A política de DVA/FBA está explícita** (§6.5), sem dupla contagem.
- [ ] **Cada netting set tem a curva certa** e as *proxies* estão documentadas.
- [ ] **Os grupos de colateral (`collateral_groups()`) batem com os contratos**, e os saldos estão informados por grupo.
- [ ] **A política de FVA (líquido x por netting set) e a de alocação estão explícitas.**
