# KVA: o custo do capital

O banco precisa deixar capital parado enquanto o derivativo existe. O acionista quer retorno sobre esse dinheiro. O **KVA** é esse retorno, somado até o vencimento e trazido a hoje.

Código: [capital.hpp](../../include/qf/xasset/gmc/capital.hpp). Teste: `tests/test_kva.cpp`. Fica desligado por padrão.

> Os pesos e fatores daqui são os do padrão de Basileia para empresas. A regra local e o modelo aprovado do banco podem ser outros. **Confirme todos com a área de capital antes de usar num preço.**

## 1. A ideia

$$KVA = \gamma \sum_i E[D(t_i)\,K(t_i)]\;Q_C(t_i)\,Q_B(t_i)\;\Delta t_i$$

| Símbolo | O que é | Exemplo |
|---|---|---|
| $K(t)$ | capital exigido na data $t$ | R$ 84 mil |
| $\gamma$ | retorno exigido sobre o capital, ao ano (*hurdle rate*) | 10% |
| $D$ | desconto | |
| $Q_C, Q_B$ | chance de o cliente e de nós estarmos vivos | |

Tem a mesma forma do FVA: um saldo em cada data vezes um custo anual. Muda o saldo (capital, e não caixa) e o custo ($\gamma$, e não o spread de funding).

**$\gamma$ é o retorno acima do que o capital já rende.** Se o capital fica aplicado em CDI e o acionista quer CDI + 10%, use 10%. Usar o retorno total conta o CDI duas vezes.

## 2. Da exposição ao capital

São dois capitais, para dois riscos:

- **Contraparte (CCR):** o cliente quebra e não paga.
- **CVA:** o cliente não quebra, mas o spread dele abre, e o CVA sobe no resultado.

### EAD: quanto estaria em risco

$$EAD = \alpha\,(RC + PFE_{reg}), \qquad \alpha = 1{,}4$$

- **RC** (*replacement cost*): o que ele deve hoje, $\max(V - C, 0)$.
- **PFE regulatório:** quanto pode crescer. É uma tabela sobre o notional, e **não** o PFE de 95% das nossas telas.

Há duas opções no código:

| `CapitalMethod` | EAD | Quando usar |
|---|---|---|
| `Epe` | $1{,}4 \times$ EPE | para entender a mecânica; serve para qualquer produto |
| `AddOn` | $1{,}4 \times (\text{EPE} + AddOn)$ | mais perto do SA-CCR; só produtos simples |

O proxy pela EPE fica baixo num trade ao par com CSA: a EPE é quase zero, e o regulador ainda cobra pelo notional.

### O AddOn

| Trade | Notional ajustado | Fator |
|---|---|---|
| Câmbio | maior fluxo em aberto × câmbio de hoje | 4% |
| Ação | quantidade × preço | 32% |
| Commodity (sem energia elétrica) | quantidade × preço | 18% |
| Juros | saldo × $\dfrac{1-e^{-0{,}05M}}{0{,}05}$ | 0,5% |

Multiplica pelo fator de prazo: $\sqrt{\min(M, 1)}$ sem CSA, ou $1{,}5\sqrt{MPOR}$ com CSA, sendo $M$ o prazo que falta e o MPOR de no mínimo 10 dias úteis. Opções entram pelo delta regulatório.

Comprado e vendido no mesmo par se compensam. Classes diferentes só somam.

### Do EAD ao capital

**Contraparte:** $K_{CCR} = \text{ratio} \times \text{peso} \times EAD$. `ratio` é capital sobre RWA (8%, ou mais com os adicionais).

**CVA (BA-CVA reduzido):**

$$S = \frac{\text{peso}_{CVA}}{\alpha}\;EAD\;\frac{1-e^{-0{,}05M}}{0{,}05}, \qquad K_{CVA} = 0{,}65\sqrt{\Big(\rho\sum S\Big)^2 + (1-\rho^2)\sum S^2}\;\times\frac{\text{ratio}}{8\%}, \quad \rho = 50\%$$

| Rating | Peso de crédito | Peso de CVA |
|---|---|---|
| AAA, AA | 20% | 5% |
| A | 50% | 5% |
| BBB | 75% | 5% |
| BB | 100% | 12% |
| B, CCC | 150% | 12% |
| Sem rating | 100% | 12% |

**De BBB para BB o capital de CVA mais que dobra.** É o degrau entre grau de investimento e o resto.

## 3. O capital de CVA não se soma por cliente

A raiz dá desconto por diversificação. Três clientes iguais, que sozinhos custariam R$ 7,6 mil cada (22,8 mil), juntos custam R$ 16,1 mil.

Cada netting set recebe a sua parte no total (alocação de Euler), e as partes somam o número exato. `cva_alone` mostra quanto custaria sozinho. Duas consequências:

- A parte de um cliente **muda quando os outros mudam**.
- Rodar cada netting set separado, em máquinas diferentes, dá o valor sem diversificação. A raiz pede as somas do banco inteiro. Grave $S$ por data e junte no fim.

## 4. Exemplo à mão

Swap pré x CDI de R$ 100 milhões, 3 anos, cliente BBB, sem CSA. Três datas anuais, sem chance de default, $\gamma = 10\%$, ratio 8%, um cliente só.

**Pela EPE.** EPE já descontada, em R$ mil:

| Data | EPE | EAD = 1,4 × EPE | $K_{CCR}$ = 8% × 75% × EAD | Duração do que falta | $K_{CVA}$ = 0,65 × 5% × EPE × duração |
|---|---|---|---|---|---|
| 0 | 400 | 560 | 33,6 | 2,7858 | 36,2 |
| 1 | 1.000 | 1.400 | 84,0 | 1,9033 | 61,9 |
| 2 | 500 | 700 | 42,0 | 0,9754 | 15,9 |
| Soma | | | 159,6 | | 113,9 |

$KVA_{CCR} = 10\% \times 159{,}6 = $ **R$ 15.960** e $KVA_{CVA} = 10\% \times 113{,}9 = $ **R$ 11.392**. Total: R$ 27.352.

**Com o AddOn.** Na data 0: $0{,}5\% \times 100 \text{ mi} \times 2{,}7858 = $ R$ 1,393 milhão, e

$$EAD = 1{,}4 \times (0{,}4 + 1{,}393) = 2{,}51 \text{ milhões}$$

O AddOn das outras datas é descontado a 10% ao ano, porque a EPE já vem descontada. O resultado é **R$ 38.248** de CCR e **R$ 30.596** de CVA: R$ 68.843, duas vezes e meia o proxy. Os dois casos estão no teste.

## 5. Por que é barato

O KVA usa perfis que a simulação do CVA já produziu. Num caso de 25 anos levou 0,9 ms, contra 334 ms da simulação.

Mudar $\gamma$, o ratio, o rating ou a curva de crédito é refazer uma soma: chame `kva(...)` de novo, sem simular. O teste confere contra a rodada completa.

```cpp
cfg.capital.cost = 0.10;
cfg.capital.ratio = 0.105;
cfg.capital.weights = {corporate_weights("BBB"), corporate_weights("BB")};  // um por netting set
cfg.capital.method = CapitalMethod::AddOn;
cfg.capital.classes = {{"USDBRL", SupervisoryClass::Fx}};                   // a classe de cada ativo

auto r = GenericEngine(market, sets, funding, cfg).run();
r.kva.total();          // CCR + CVA
r.total_with_kva();     // r.total() não muda
```

```powershell
.\build\Release\demo_generic_mc.exe --kva 0.10 --ead addon
```

**O capital pode subir no meio do caminho.** No relatório do demo ele dá um salto no ano 4. Até ali, dois contratos de dólar se compensam: um vale +2,7 milhões, e o outro, −2,4 milhões. O segundo vence, o primeiro fica sozinho, e a exposição e o capital sobem. O mesmo degrau aparece na EPE e no CVA.

## 6. Discussões

- **Contábil ou econômico?** Em geral o KVA entra no preço mínimo do negócio e no retorno da mesa, e não no balanço. Por isso está fora de `total()`.
- **Sobra com o FVA.** O capital também financia a posição. Se ele cobre parte do caixa, cobrar FVA sobre tudo conta uma parte duas vezes. Aqui não há esse desconto.
- **Sobra com o CVA.** Alguns bancos abatem o CVA já cobrado do EAD. Aqui não.
- **$Q_B$ entra?** Com a nossa quebra, o capital não é mais remunerado. Quem calcula para o acionista que fica costuma tirar. Aqui segue `survival_weighting`, igual aos outros VAs.
- **O DVA** não reduz capital.

## 7. O que não cobre

- **SA-CCR completo** (task 24b): o multiplicador que reduz o AddOn de quem nos deve pouco (aqui é 1, o pior caso), faixas de prazo nos juros, e o RC mínimo do CSA, que considera threshold + MTA. **Com threshold alto, o capital daqui sai baixo.**
- **AddOn de CDS, cap/floor, média, barreira, lookback, razão e IPCA com reset:** param com erro. Use `Epe`.
- **Swap cambial** conta só o câmbio, e não os juros.
- **Câmbio e preços futuros do AddOn:** usa os de hoje.
- **Trade longo num netting set curto:** o prazo $M$ do CVA é o do trade mais longo, e não a média ponderada. É conservador.
- **Salto do dólar no default:** se o netting set usa, a EPE daqui é a do default, maior que a de um dia comum.
- **Gregas do KVA** às curvas e vols: só por bump.
- **KVA no explain:** a aba Capital mostra a variação de um dia para o outro, sem separar por causa.

## 8. Nas telas

`capital_view.hpp` calcula o KVA depois das simulações, só com as EPEs que elas já deram. Não muda nenhum outro número.

**Carteira, aba Capital.** KVA, capital e RWA de hoje, por netting set e no tempo. O capital de CVA é calculado com **todas as contrapartes de todas as carteiras juntas**, e cada netting set recebe a sua parte. A coluna "se sozinho" mostra quanto seria sem essa diversificação.

A Visão geral mostra o KVA na fileira dos VAs, fora do "Total a deduzir do MtM", e ao lado o "Total com KVA".

**Cotação, tela do trader.** KVA incremental e "Total com KVA" na fileira dos VAs. O quadro Custo do capital abre o antes e o depois. Aqui o capital de CVA supõe que o cliente é o único do banco, porque a cotação não simula os outros. Por isso ele sai **maior** que na aba Capital: use como teto. O Sales não vê o KVA, e a aprovação do FVA não mudou.

**Custo e capital/RWA** são campos da tela (10% e 8% de início). O KVA é proporcional aos dois, então muda na hora, sem recalcular. Nada disso é gravado.

**Qual exposição é usada:**

| Caso | O que acontece |
|---|---|
| Todos os trades têm regra no AddOn | SA-CCR simplificado |
| Algum não tem (barreira, CDS, cap...), ou um ativo está sem classe em `Snapshot::asset_classes` | o netting set inteiro vai pela EPE, e a tela diz qual trade ou ativo |
| Rating sem peso de risco | sem número e fora dos totais, com aviso |

Na cotação, antes e depois usam sempre o mesmo método: se o trade novo obriga a EPE, o "antes" também vai por ela. Senão a diferença misturaria o trade com a troca de método.

## Exercícios

1. No exemplo, qual seria o KVA de CCR com $\gamma$ de 12% e ratio de 10,5%? (Resposta: $15.960 \times 1{,}2 \times 10{,}5/8 = $ R$ 25.137.)
2. Um NDF de US$ 1 milhão, câmbio 5,40, 2 anos, sem CSA, ao par. Qual o EAD de hoje com o AddOn? (Resposta: $1{,}4 \times 4\% \times 5{,}4 \text{ mi} = $ R$ 302 mil. Pela EPE seria zero.)
3. O cliente cai de BBB para BB. Quanto sobe cada capital? (Resposta: CCR, 1/3 a mais. CVA, 2,4 vezes, se ele for o único.)
