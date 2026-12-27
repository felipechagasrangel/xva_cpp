# Americana de câmbio

Código: `american_on` em [builders.hpp](../../include/qf/xasset/gmc/builders.hpp), preço e adjunto em [engine_path_options.hpp](../../include/qf/xasset/gmc/engine_path_options.hpp), fórmula em [american_formula.hpp](../../include/qf/xasset/american_formula.hpp). Testes: `tests/test_american.cpp` e `tests/test_fx_options.py`.

É a call ou a put que se pode exercer em **qualquer dia** até o vencimento. Vale a europeia mais o direito de antecipar.

## 1. Quando vale antecipar

- **Put:** exercer é receber K reais agora. Com juro alto em reais, esperar custa caro. É aqui que a americana importa.
- **Call:** exercer é receber dólares agora. Só compensa se o dólar render bem. Com o juro em reais acima do juro em dólar, ela vale **quase a europeia**.

Para cada data existe um nível de câmbio, a **fronteira de exercício**. A put se exerce abaixo dela; a call, acima.

| Exemplo de 1 ano, US$ 20 milhões, curva do dia e smile ilustrativo | Europeia | Americana | Exercer hoje |
|---|---|---|---|
| Put 5,50 | R$ 226 mil | R$ 305 mil | abaixo de 5,1350 |
| Call 5,60 | R$ 1,66 milhão | R$ 1,66 milhão | acima de 12,83 |
| Put 7,50 | R$ 4,67 milhões | R$ 6,55 milhões | já vale a pena |

## 2. O XVA faz duas perguntas

1. **Quanto vale a opção neste cenário e nesta data?** Fórmula fechada de Ju-Zhong, uma melhoria da de Barone-Adesi-Whaley.
2. **Ela ainda existe?** Depois de exercida, não há mais trade nem exposição. O motor multiplica o valor pela probabilidade de **ainda não ter sido exercida**, com a mesma conta da [barreira](barreiras.md#3-o-estado-probabilidade-e-não-0-ou-1). A barreira agora é a fronteira, e ela anda com o tempo.

**Não há regressão (AMC) no motor.** Ela só aparece no teste, como juiz. A fórmula é mais simples, não tem ruído de regressão e tem derivada exata.

A fronteira é calculada uma vez, com a curva e as vols de hoje, e vale para todos os cenários.

## 3. Duas vols

A opção [europeia](opcoes_de_cambio.md#3-a-vol-dos-juros-também-entra) precisa da vol dos juros. A decisão de exercer olha o câmbio **à vista**, e aí ela não entra. A americana é um pouco de cada:

    americana = fórmula(vol do câmbio) + peso × [ europeia(vol com juros) − europeia(vol do câmbio) ]
    peso      = (europeia / americana) × (1 − (S/B)^λ)          B: a fronteira

Sem chance de exercício o peso é 1, e ela é a europeia exata. Perto da fronteira o peso é 0. Com a vol dos juros em tudo, a put de 5 anos saía 10% a 15% cara.

## 4. Contra a regressão de Longstaff-Schwartz

Mercado sintético, juros aleatórios, R$ mil por US$ 1 milhão. A regressão é um limite **inferior** do preço, e entre parênteses está o erro padrão dela.

| | Europeia | Fórmula | Regressão | Fronteira de hoje, fixa |
|---|---|---|---|---|
| Put 1 ano, no dinheiro | 137,3 | 191,5 | 190,4 (2,0) | 191,5 |
| Put 1 ano, 10% dentro | 335,5 | 541,7 | 537,6 (3,6) | 537,6 |
| Put 3 anos, no dinheiro | 99,2 | 230,6 | 226,5 (2,9) | 227,2 |
| Put 5 anos, no dinheiro | 65,9 | 238,0 | 234,5 (2,9) | 233,1 |
| Call 3 anos, dólar rendendo mais | 204,1 | 313,4 | 306,9 (4,7) | 310,1 |
| Call 3 anos, comum | 1.287,9 | 1.288,8 | 1.285,5 (1,7) | 1.288,1 |

- **A última coluna** é quem exerce pela fronteira de hoje, sem olhar a curva do cenário. Não perde nada mensurável para a regressão.
- **Put 10% fora do dinheiro:** a fórmula ficou 3% a 5% acima da regressão. O prêmio é pequeno, e parte da diferença é a regressão ser limite inferior. Não medi o limite superior.
- **Juros parados, contra diferenças finitas:** erro de até 0,4% do notional, em 192 casos de 3 meses a 5 anos.
- **Exposição no meio do prazo** contra o contrato exercido dia a dia: 57,1 contra 56,4 (0,7) na put de 1 ano no dinheiro. As outras ficam dentro do ruído.

## 5. A armadilha: a fronteira também tem sensibilidade

É comum ler: "a regra de exercício é ótima, então a derivada dela é zero; congele-a nos bumps". Isso vale para o **preço**. Para o **CVA**, não. Exercer antes encurta a exposição, e o CVA muda em primeira ordem.

| 3 anos, CVA | Fronteira congelada | Fronteira refeita |
|---|---|---|
| Put: +1 bp no DI | −3,4 | **−6,1** |
| Put: +1 ponto de vol | +188 | **+547** |
| Call: +1 bp no DI | +5,2 | **+11,1** |
| Call: +1 ponto de vol | +189 | **+816** |

Congelar perde metade do delta e dois terços da vega ou mais. Medi isso numa primeira versão, que congelava. Hoje o motor refaz a fronteira em cada bump, e o adjunto a carrega.

**No adjunto:** a fronteira resolve uma equação. Acha-se a raiz em `double`, e um passo de Newton a partir dela, no tipo que carrega derivadas, dá a derivada exata. Híbrido, fita e motor refeito concordam (diferença relativa de até 1e-12 com a fita e 4e-9 com o bump).

## 6. Um detalhe da simulação

A barreira contínua se checa a todo instante. O exercício se decide uma vez por dia. Sem a correção de Broadie-Glasserman-Kou (a mesma do fixing diário), a exposição da put de 1 ano saía 52,0, contra 56,4 do contrato. Com ela, 57,1.

## 7. Custo

1.000 opções de até 5 anos, 2 mil cenários, nesta máquina:

| | Valor | Com deltas | Com deltas e vegas |
|---|---|---|---|
| Europeia | 0,6 s | 1,6 s | 2,0 s |
| Barreira | 1,4 s | 10,2 s | 11,0 s |
| Americana | 4,0 s | 18,8 s | 20,3 s |

O que pesa é achar a fronteira em cada cenário. `B/K` não depende do strike: trades de mesmo vencimento poderiam dividir a conta. Não fiz isso.

## 8. Replicar no trabalho, sem AAD

1. Escreva a fórmula e confira contra diferenças finitas.
2. Calcule a fronteira de cada trade em cada data da grade, com a curva de hoje.
3. Em cada passo, multiplique a sobrevivência pela probabilidade de não cruzar a fronteira. Desloque-a de `0,5826 σ √(1/252)`.
4. **Em cada bump, recalcule a fronteira.** É o erro mais fácil de cometer aqui.
5. Teste: americana ≥ europeia hoje, e call com juro estrangeiro zero = europeia, cenário a cenário.

## 9. Limites

- **Só opção simples**, sobre câmbio ou ativo com juro dos dois lados, paga na moeda do numerário. Sem barreira, média ou lookback.
- **Curva e vol entram pela média até o vencimento.** Se o juro muda muito de um ano para o outro, a fronteira do meio do caminho fica aproximada.
- **Smile:** usa a vol do strike, para o preço e para a fronteira. Não há ajuste de smile para o exercício antecipado, e o erro não foi medido.
- **Quem exerce age pelo preço sem risco.** A decisão não leva em conta o CVA, nem a extinção, se houver.
- **Exercida de verdade, tire o trade da carteira.** `age()` não o faz. Uma opção que passou da fronteira e não foi exercida aparece pelo valor de exercício hoje, e sem exposição depois.

## 10. Usar

Na tela do Sales, **Opção de câmbio**, *Put americana* ou *Call americana*. O trader vê o quadro "Americana": quanto vale antecipar, o nível de exercício de hoje e o aviso se já vale exercer. No pedido:

```
product,side,notional,maturity_days,level
american_put_usd,1,2e7,252,5.50
```

`GenericEngine::exercise_boundaries()` devolve a fronteira nó a nó.
