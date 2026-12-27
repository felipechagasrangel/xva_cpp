# Lookback de câmbio

Código: `lookback_on` em [builders.hpp](../../include/qf/xasset/gmc/builders.hpp), preço e adjunto em [engine_path_options.hpp](../../include/qf/xasset/gmc/engine_path_options.hpp), fórmula em [lookback_formula.hpp](../../include/qf/xasset/lookback_formula.hpp), smile em [barrier_smile.hpp](../../include/qf/xasset/barrier_smile.hpp). Testes: `tests/test_lookback.cpp` e `tests/test_fx_options.py`.

Paga sobre o máximo ou o mínimo do período. São quatro:

| | Strike fixo K | Strike flutuante |
|---|---|---|
| **Call** | máximo − K | câmbio final − mínimo |
| **Put** | K − mínimo | máximo − câmbio final |

A de strike fixo só paga se for positivo. A flutuante nunca é negativa.

## 1. Uma conta só

Seja L o máximo já visto (ou K, se for maior). O que falta saber é quanto o câmbio ainda passa de L:

    G(L) = E[ (máximo daqui até T − L)⁺ ]
    strike fixo:       L − K + G(L)
    strike flutuante:  L − F + G(L)

`G` tem fórmula fechada (Goldman-Sosin-Gatto). O mínimo é o espelho. Quando os dois juros são iguais a fórmula vira 0/0, e o código usa a série.

**Duas checagens de graça:** máximo − K = (máximo − câmbio final) + NDF, se K está abaixo do câmbio de hoje. E a lookback vale pelo menos a europeia de mesmo strike.

## 2. O máximo entre dois nós da grade mensal

Dadas as duas pontas do mês, o máximo no meio tem distribuição exata. Sorteia-se um uniforme U por mês:

    máximo = ( a + b + √( (a − b)² − 2 σ² dt ln U ) ) / 2        a, b: ln do câmbio nas pontas

O estado do cenário é um número, o máximo até agora.

**Por que aqui se sorteia e na [barreira](barreiras.md#3-o-estado-probabilidade-e-não-0-ou-1) não?** O payoff da lookback não tem degrau: se o câmbio mexe um pouco, o máximo mexe um pouco. A derivada por cenário é certa, e a exposição da carteira não encolhe.

**Só o fixing de cada dia:** o máximo diário é menor que o contínuo. A correção de Broadie-Glasserman-Kou encolhe o máximo por `0,5826 σ √(1/252)`.

**O sorteio é do par.** O motor usa o cenário e o seu espelho (−Z). Os dois dividem o mesmo U. Na primeira versão a fita sorteava um para cada, e os deltas não batiam com os do híbrido.

## 3. A vol dos juros não entra

Na [europeia](opcoes_de_cambio.md#3-a-vol-dos-juros-também-entra) ela tem de entrar, porque a opção é sobre o câmbio **a termo**. O máximo é do câmbio **à vista**, que não pula junto com os juros. Contra a simulação com juros aleatórios (mercado sintético):

| Prazo | Lookback, com a vol dos juros | Lookback, só a do câmbio |
|---|---|---|
| 1 ano | +0,6% a +1,7% | −0,1% a +0,1% |
| 3 anos | +1,1% a +5,1% | −2,5% a +0,1% |
| 5 anos | +1,3% a +10,3% | −5,2% a −0,2% |

O motor usa só a do câmbio. O −5,2% é a put de strike 5% abaixo; as outras três ficam em até 1,2%.

## 4. Smile

Uma vol só erra bastante: a lookback soma a chance de tocar **cada** nível, e cada nível tem a sua vol. O **vanna-volga**, que serve na barreira, aqui quase não ajuda.

**Escada de toques:** `G(L)` é a soma, nível a nível, da chance de tocar H. Em cada nível:

    P(tocar H) = P(câmbio final acima de H) / P(acima de H, dado que tocou)

A parte de cima é a digital de H, com a vol e a inclinação do smile ali. A de baixo é 1/2 na reflexão, e a inclinação a desloca.

Soma dos erros de seis lookbacks, em % do câmbio, contra simulação de vol local:

| Smile | Uma vol | Vanna-volga | Escada |
|---|---|---|---|
| Sobe para a call, com curvatura | 4,1 | 3,9 | **1,2** |
| Sobe muito | 7,9 | 7,5 | **2,7** |
| Sobe para a put | 2,5 | 2,6 | **0,2** |
| Só curvatura | 3,4 | 3,2 | **1,5** |
| Sobe para a call, 2 anos | 11,9 | 10,2 | **4,1** |

É uma aproximação: supõe que a inclinação anda junto com o câmbio. Quase sempre fica abaixo da referência.

**O MtM e os VAs usam uma vol só.** A diferença está no quadro "Barreira, lookback e smile" do trader. Num exemplo de 1 ano com o smile ilustrativo, ela é de 8% a 11% do prêmio.

## 5. Resultados

- **Juros parados:** 18 casos (fixo, flutuante, contínua, diária, com máximo já visto) a no máximo 0,5 erro padrão do contrato simulado dia a dia.
- **Juros aleatórios:** até 0,63% em 1 ano.
- **Adjunto:** deltas e vegas iguais aos da fita (2e-14) e aos do motor refeito.
- **Custo:** valor 3 vezes o da europeia; com deltas e vegas, 2,4 vezes. Mais barato que a barreira, porque o máximo depende só do mês em que aconteceu.

## 6. O dia a dia

`Lookback::extreme` guarda o máximo ou mínimo já observado. `age()` o atualiza com o **fechamento** de cada dia. Na lookback contínua, o máximo durante o dia tem de vir do sistema de posições. No explain, o efeito do extremo novo sai na linha do fator que o causou, sem resíduo.

## 7. Replicar no trabalho, sem AAD

1. Guarde o máximo por cenário e trade. A cada mês, sorteie o máximo do passo e compare.
2. Os uniformes têm de ser **os mesmos** na base e nos bumps.
3. Aplique a fórmula do §1, com a vol do câmbio só.
4. Teste: strike fixo = flutuante + NDF, cenário a cenário.

## 8. Limites

- O período começa hoje ou já começou. Sem período que começa no futuro nem janela parcial.
- Paga na moeda do numerário, sobre câmbio ou ação. Sem média, sem barreira.
- Dois trades no mesmo cenário, um no máximo e outro no mínimo: os sorteios dentro do mês são independentes, e na verdade não são. O efeito na soma é pequeno, mas não foi medido.

## 9. Usar

Na tela do Sales, **Opção de câmbio**, produtos *lookback*. No pedido:

```
product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx,level2,barrier,monitoring
lookback_call_usd,1,2e7,252,5.60,,,,,,,,,,,continuous
lookback_put_usd_float,1,2e7,252,,,,,,,,,,,,daily
```
