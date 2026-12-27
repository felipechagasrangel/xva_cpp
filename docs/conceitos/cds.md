# CDS: quando a hazard precisa ser estocástica

Um CDS é um seguro contra a quebra de um emissor, a **referência**. Quem compra proteção paga um prêmio por trimestre. Se a referência quebrar, recebe `(1 − recuperação) × notional`, e o contrato acaba.

Há três nomes na conta, e é fácil confundir:

| Quem quebra | O que entra no XVA |
|---|---|
| O **cliente** | CVA: perdemos o que o CDS valer a nosso favor |
| **Nós** | DVA e FVA |
| A **referência** | o CDS paga a proteção e acaba |

Código: `include/qf/xasset/cds.hpp` e `CreditReference` em `include/qf/xasset/gmc/trades.hpp`. Testes: `tests/test_cds.cpp` e `tests/test_cds.py`. Todos os spreads aqui são inventados.

## 1. Por que a hazard parada não serve

Num swap, quem mexe no valor são os juros e o câmbio, e eles já são simulados. Num CDS, quem mexe no valor é o **spread da referência**. Com a hazard dela parada, um CDS a mercado vale perto de zero em quase todo cenário, e o CVA some.

CDS de 5 anos, US$ 10 milhões, a mercado, CVA em R$ mil (`tests_cds`):

| | Sem CSA | Com CSA |
|---|---|---|
| Compra, hazard da referência parada | 27,2 | |
| Compra, hazard estocástica | 80,5 | 17,6 |
| Compra, e 20% dos defaults do cliente levam a referência junto | **701,7** | **646,4** |
| Venda, hazard estocástica | 54,0 | |
| Venda, com os mesmos 20% | 43,9 | |

1. **A hazard estocástica triplica o CVA** da compra.
2. **A quebra conjunta pesa muito mais.** Se cliente e referência caem juntos, o CDS salta de perto de zero para a proteção inteira, e quem deveria pagar acabou de quebrar. É o wrong-way risk do CDS.
3. **O CSA quase não ajuda nesse caso.** O último colateral foi chamado antes do salto. É o mesmo efeito do [salto do dólar](salto_cambio_default.md).
4. **Na venda, a quebra conjunta alivia.** Quem deve a proteção somos nós.

> **A hazard do cliente continua parada.** O que precisa variar é o que muda o **valor do trade**. A do cliente só entra no peso do default.

## 2. O preço de hoje

Com `P(T)` o desconto e `S(T)` a chance de a referência estar viva:

    prêmio    = spread × Σ α_j P(T_j) S(T_j)
    proteção  = Σ por mês  [ (1 − rec) − spread × prêmio acumulado ] × P(fim) × [ S(início) − S(fim) ]

O spread justo é o que iguala os dois. **De cabeça:** `spread ≈ hazard × (1 − recuperação)`. Hazard de 3,33% e recuperação de 40% dão 200 bp.

A curva de hazard sai dos spreads cotados, prazo por prazo (`bootstrap_hazard`): acha a hazard até 1 ano, depois a de 1 a 3 anos, e assim por diante. O motor usa a mesma fórmula, então os spreads cotados voltam exatos.

## 3. A hazard é mais uma curva do HJM

Juros e hazard têm a mesma matemática:

| Juros | Hazard |
|---|---|
| forward `f(t,T)` | hazard a termo `h(t,T)` |
| desconto `exp(−∫f)` | sobrevivência `exp(−∫h)` |
| caixa acumulado `exp(∫r)` | sobrevivência já realizada no cenário `exp(−∫h)` |

Por isso não há simulador novo. A referência entra como uma curva a mais (`CurveRiskFactors::credit_of`), com vol por prazo e correlação com juros e câmbio. A sensibilidade por prazo, a vega e o adjunto vêm junto.

**O que muda é o drift.** O que precisa ser martingal é o pagamento condicionado à sobrevivência, `P × S`. Com `Σ_f` e `Σ_h` as vols acumuladas de juros e hazard, soma-se à fórmula de sempre um termo cruzado:

    metade de |Σ_f + Σ_h|²  −  metade de |Σ_f|²   =   metade de |Σ_h|²  +  Σ_f · Σ_h

Um CDS em dólar está na medida do dólar, então a hazard leva o mesmo ajuste quanto dos juros em dólar.

A vol é absoluta: vol relativa do spread × hazard de hoje, caindo com o prazo (`e^{−reversão × prazo}`).

## 4. O XVA: três estados, sem sortear defaults

Em cada data e cenário, a referência está em um de três estados. Calcula-se o netting set em cada um e tira-se a média com o peso certo:

| Estado, visto no default do cliente | O CDS vale | Peso no CVA |
|---|---|---|
| Viva | o valor de mercado no cenário | `q (1 − k)` |
| Quebrou junto | a proteção inteira; o colateral é o de antes | `q k` |
| Já tinha quebrado | nada, já foi pago | `1 − q` |

- `k`: de cada 100 defaults do cliente, quantos derrubam também a referência (`joint`).
- `q = S × e^C`: chance de a referência chegar viva, **neste cenário**. `C` é a parte da hazard que vem do choque comum. Se o cliente está vivo, esse choque ainda não aconteceu, por isso se tira.

É a mesma conta do [extinguisher](extinguisher.md), com uma diferença: lá `q` é um número por data, e aqui muda de cenário para cenário. Onde o spread subiu muito, a referência também tem menos chance de ter chegado viva. Ignorar isso exagera a exposição de quem compra.

O adjunto passa por esse peso: se a hazard sobe, o CDS vale mais **e** chega vivo menos vezes.

**Conta de cabeça para a quebra conjunta:**

    CVA a mais ≈ k × proteção em R$ × CVA de um crédito de R$ 1 com o cliente

Com `k = 10%`, proteção de R$ 30 milhões e um cliente em que R$ 1 devido custa 3,3 centavos (LGD × PD descontada, até o fim do CDS), dá perto de R$ 99 mil.

## 5. A quebra conjunta é uma premissa

Não há preço de mercado para `k`. Ele depende da ligação entre cliente e referência:

- **Sem ligação:** 0% ou perto disso.
- **Mesmo setor ou mesmo país:** alguma coisa. Vale medir com 5% a 20%.
- **Banco vendendo proteção sobre o próprio governo, ou empresa do mesmo grupo:** alto.

Por isso o trader sempre vê três cenários: sem quebra conjunta, com 10 pontos a mais e com o spread 50% maior. Se a compra de proteção vier com 0%, a tela avisa.

> **Correlação de spreads não faz esse papel.** Ela faz os spreads andarem juntos aos poucos, e aos poucos o colateral acompanha. O prejuízo grande é o salto.

## 6. Como sei que está certo

| Teste | Resultado |
|---|---|
| Os spreads cotados voltam | até 1e-15 |
| Pago até `t` + valor em `t` = valor de hoje, sem correlação entre hazard e juros | dentro do ruído |
| Idem, com correlação | sobram uns 3 bp do notional além do ruído (seção 8) |
| CVA e DVA refeitos cenário a cenário, com NDF no mesmo netting set | iguais até 1e-15 |
| Adjunto = fita, com e sem CSA, com MTA e com salto do dólar | até 4e-14 |
| Adjunto = bump, em juros, hazards e vols (menos o caso com MTA, que só confere com a fita) | até 1e-7 |
| Exposição média contra CIR++, que nunca fica negativa, vol de 60% | +4,7% na compra e +5,2% na venda |

O último mede o custo do atalho principal: na curva gaussiana, a hazard pode ficar negativa. Com vol de 60%, a exposição sai cerca de 5% alta. Com vol maior, o erro cresce.

## 7. Replicar sem AAD

1. Tire a curva de hazard dos spreads de CDS. Confira que eles voltam.
2. Simule a hazard como uma curva a mais no HJM, com um fator basta. Inclua o termo cruzado no drift.
3. Em cada cenário, guarde a sobrevivência realizada `S`: é o "desconto" feito com a hazard.
4. Valorize o CDS com as curvas do cenário: a fórmula da seção 2.
5. Calcule o netting set com e sem o CDS, e com a proteção no lugar dele. Junte com os pesos da seção 4.
6. O bump de crédito da referência mexe na curva **e** no peso.
7. Teste do martingal: pago + valor futuro = valor de hoje. Ele pega erro de drift e de peso de uma vez.

## 8. Limites

- **CDS de um nome.** Índice (CDX), tranches e opção de CDS ficam na task 16.
- **O PFE não inclui a quebra da referência.** Ele mostra só a variação do spread, com ela viva. A perda da quebra aparece ao lado, na tela do trader. No exemplo da seção 9, o pico do PFE é de R$ 5,3 milhões, e a quebra vale R$ 30 milhões.
- **Quebra da referência entre a última chamada de margem e o default do cliente** só entra se for no mesmo instante. A quebra por conta própria nesses dias fica de fora.
- **O dólar não salta quando a referência quebra.** Para emissor brasileiro em dólar, faria diferença.
- **A proteção é paga no fim do mês da quebra,** e a fórmula ignora a convexidade de um mês entre hazard e juros: os 3 bp da seção 6.
- **Até 3 referências por netting set,** contando as do extinguisher. Uma referência tem uma só chance de quebra conjunta no netting set.
- **Vol e correlação da hazard são premissas do arquivo.** Não há calibração a opções de CDS nem à história.
- **Só na cotação.** A carteira diária e o explain ainda não têm CDS. Se a referência quebrar de verdade, tire o trade: `age()` não faz isso.
- **CDS compensado em câmara não tem CVA com o cliente.** O que importa ali é o custo da margem (MVA).

## 9. Usar

```powershell
py tools/xva_quotes.py --cds data/cds_ilustrativo.csv --open
```

Na tela do Sales, **CDS**: referência, lado, notional em reais, prazo, spread (vazio = a mercado) e **quebra junto %**. CVA em R$ mil para R$ 50 milhões, 5 anos, cliente novo A:

| | Sem CSA | Com CSA |
|---|---|---|
| Compra, 0% de quebra conjunta | 20,8 | 4,5 |
| Compra, 10% | 119,7 | 104,0 |
| Venda, 0% | 8,7 | |
| Venda, 10% | 7,8 | |

O trader vê o quadro "CDS destes trades", com quanto do CVA vem da quebra conjunta. No pedido:

```
product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair
cds,1,5e7,1260,,,,,0.10,,,EMISSOR_A
```

As colunas do arquivo de referências estão em `cds.hpp`.
