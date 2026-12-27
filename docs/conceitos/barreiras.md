# Barreira de câmbio: knock-in e knock-out

Código: `barrier_on` em [builders.hpp](../../include/qf/xasset/gmc/builders.hpp), preço e adjunto em [engine_path_options.hpp](../../include/qf/xasset/gmc/engine_path_options.hpp), fórmula em [barrier_formula.hpp](../../include/qf/xasset/barrier_formula.hpp), smile em [barrier_smile.hpp](../../include/qf/xasset/barrier_smile.hpp). Testes: `tests/test_barrier.cpp` e `tests/test_fx_options.py`.

- **Knock-out:** a opção morre se o câmbio tocar a barreira.
- **Knock-in:** a opção só passa a valer se ele tocar.

Os dois juntos são a europeia: ou tocou, ou não tocou.

## 1. O preço, dado o cenário

O caminho que toca a barreira e volta tem um espelho do outro lado dela. Descontar os espelhos tira do preço da europeia os caminhos que tocaram:

    X = ln S(T) − ln S(t) ~ N(m, v)      b = ln(H/S)
    E[ g(X), sem tocar ] = E[ g(X) 1{vivo} ] − e^{2mb/v} E[ g(2b + X) 1{vivo} ]

Cada termo é um Black cortado em H. A variância `v` inclui a dos juros, como na [europeia](opcoes_de_cambio.md#3-a-vol-dos-juros-também-entra). Com juros parados a fórmula é exata. Com juros aleatórios é aproximação, porque o drift deixa de ser constante.

**Contra o contrato simulado dia a dia** (1 ano, 8 barreiras, contínua e diária, 40.000 cenários):

| Juros | Maior diferença |
|---|---|
| Parados | 0,7 erro padrão |
| Aleatórios | 0,37% da europeia (1,9 erro padrão) |

**O erro cresce com o prazo.** O toque é do câmbio à vista, que não leva a vol dos juros do termo; o valor no fim leva. Uma variância só não serve às duas partes. Mercado sintético, contra simulação, em % do preço da knock-out:

| Knock-out | 1 ano | 3 anos | 5 anos |
|---|---|---|---|
| call, strike +5%, barreira −7% | 0,0% | −1,9% | −5,3% |
| call, strike +30%, barreira +80% | +1,9% | −4,3% | −8,2% |
| put, strike +30%, barreira −15% | −0,9% | −5,2% | −8,8% |
| put, strike +5%, barreira +15% | +0,2% | −0,2% | −4,0% |

Usar só a vol do câmbio melhora as três primeiras em 3 anos e piora muito a última (−19% em 5 anos), que é quase uma europeia. Testei também duas misturas, e nenhuma ganha sempre. **Até 1 ano, use sem medo; acima de 3, trate como estimativa.** Na [lookback](lookback.md#3-a-vol-dos-juros-não-entra) a escolha é clara.

## 2. O toque entre dois nós da grade mensal

A grade mensal só vê o câmbio uma vez por mês. Dadas as duas pontas do passo, o caminho entre elas é uma **ponte browniana**, e a chance de tocar tem fórmula:

    P(não tocar | S_i, S_{i+1}) = 1 − exp( −2 a b / (σ² dt) )      a, b: distâncias em ln até a barreira

Em um ano, com vol de 16%:

| Barreira | Tocou, olhando só os nós | Com a ponte |
|---|---|---|
| 7% abaixo | 37,1% | 49,6% |
| 15% acima | 47,8% | 55,9% |

Sem a ponte, a grade mensal perde de um sétimo a um quarto dos toques.

**Só o fixing de cada dia conta?** Então o câmbio pode furar a barreira durante o dia e voltar. O preço é o da barreira contínua um pouco mais longe (Broadie-Glasserman-Kou): `ln H ± 0,5826 σ √(1/252)`. O deslocamento vale na fórmula e na ponte.

## 3. O estado: probabilidade, e não 0 ou 1

Cada cenário guarda a **probabilidade de estar viva**, o produto das pontes até a data. O valor é essa probabilidade vezes a fórmula.

- **Por que não sortear 0 ou 1:** o payoff ganharia um degrau, e o AAD daria a derivada errada ([memoria_aad_mc.md](memoria_aad_mc.md)). Com a probabilidade, tudo é suave: deltas e vegas do adjunto batem com a fita (até 6e-14) e com o motor refeito (até 9e-9).
- **O preço disso:** a média sobre o toque é feita antes do `max(V, 0)`. Num trade sozinho não muda nada, porque o sinal é um só. Numa carteira, a exposição sai **um pouco menor**. Na call knock-out contra um NDF contrário, 3,2% menor que com o toque sorteado.
- **Custo:** 1.000 trades, 2.000 cenários, até 2,5 anos: valor 2,8 vezes o da europeia; com deltas e vegas, 5 a 6 vezes. O adjunto volta por todos os nós já passados.

## 4. Uma vol só não basta

Na europeia, a vol do strike resolve. Na barreira o preço depende da vol perto do strike **e** perto da barreira.

**Vanna-volga:** com a vol no dinheiro, monta-se a carteira de três calls que tem o mesmo vega, vanna e volga da barreira. O que ela custa a mais no smile é o ajuste, vezes a chance de não tocar. O nosso é acertado para dar a europeia com a vol do strike quando a barreira está longe.

Contra um modelo com smile em que a barreira tem fórmula exata (`S − c` lognormal, sem juros; vol de 13,6% com strike 15% abaixo e 16,2% com 20% acima). Knock-out, em % do câmbio:

| Opção | Strike | Barreira | Exato | Vol do strike | Vanna-volga |
|---|---|---|---|---|---|
| call | +5% | +25% | 1,164 | 1,456 | 1,214 |
| call | +5% | −7% | 3,394 | 3,305 | 3,386 |
| put | +5% | −7% | 0,463 | 0,403 | **0,382** |
| put | +5% | +15% | 8,537 | 8,618 | 8,492 |
| put | +10% | +5% | 6,430 | 6,318 | 6,430 |

Na soma, o vanna-volga erra 0,18% e a vol do strike, 0,64%. **Não é sempre melhor:** na put com barreira do lado em que ela ganha, errou mais. É uma regra de mercado, não um modelo.

**Onde ele entra:** só na tela do trader, no quadro "Barreira, lookback e smile". **O MtM e os VAs usam a vol do strike.** A put knock-out do teste da tela vai de R$ 162 mil para R$ 186 mil, 15% a mais. Se a diferença for grande, desconfie dos dois números. O passo seguinte seria vol local ou estocástica, com superfície calibrada.

## 5. O dia a dia

- `Barrier::touched` diz se já tocou. Knock-out tocado vale zero. Knock-in tocado é a europeia.
- `age()` marca o toque pelo câmbio **do fechamento** (ou o fixing oficial). Na barreira contínua isso não basta: se ela foi furada durante o dia e o câmbio voltou, o `touched` tem de vir do sistema de posições.
- No dia do toque, o MtM pula. O delta de ontem não prevê o pulo, e ele aparece no explain como resíduo ou fixing. É do produto.

## 6. Replicar no trabalho, sem AAD

1. Guarde, por cenário e trade, um número: a probabilidade de estar viva. A cada passo, multiplique pela ponte.
2. Aplique a fórmula do §1 em cada data e multiplique.
3. Nos bumps de vol, refaça **também** a ponte: ela depende da vol.
4. Teste: in + out = europeia, cenário a cenário.

## 7. Limites

- Uma barreira só, observada de hoje até o fixing. Sem barreira dupla, janela, rebate ou observação só no vencimento.
- Só europeia, sobre câmbio ou ação, paga na moeda do numerário. Não vale em médias nem em commodity em US$.
- Com [salto do câmbio no default](credito_csa_xva.md), a barreira vê o salto daí para a frente. O pulo em si não é contado como toque.

## 8. Usar

Na tela do Sales, **Opção de câmbio**, produtos *knock-out* e *knock-in*. No pedido:

```
product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx,level2,barrier,monitoring
call_out_usd,1,2e7,252,5.60,,,,,,,,,,5.00,daily
put_in_usd,1,2e7,252,,,,,,,,,,,5.20,continuous
```

Barreira acima do câmbio de hoje é de alta; abaixo, de baixa. `monitoring` vazio: contínua. Um knock-out que nunca pode pagar é recusado.
