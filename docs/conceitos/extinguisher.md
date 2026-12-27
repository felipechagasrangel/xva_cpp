# Extinguisher: o swap que acaba com um default

Um extinguisher é um trade comum com uma cláusula a mais: se a **referência** quebrar, ele acaba, e ninguém paga mais nada. Opcionalmente, paga-se na extinção uma fração do valor do trade (a **recuperação**).

A referência pode ser o próprio cliente ou um terceiro. O mesmo modelo cobre os dois. Código: `Extinguisher` em [trades.hpp](../../include/qf/xasset/gmc/trades.hpp), estados da referência em [engine_worlds.hpp](../../include/qf/xasset/gmc/engine_worlds.hpp). Testes: `tests/test_extinguisher.cpp`.

| Referência | O que acontece no default do cliente | CVA do trade, sem CSA |
|---|---|---|
| O próprio cliente | o trade já não existe | zero |
| Terceiro independente | o trade segue vivo, e perdemos o que ele vale | um pouco menor que o comum |
| Empresa do mesmo grupo | às vezes quebra junto | entre os dois |

## 1. O preço: cada fluxo vezes a chance de existir

Com a hazard da referência $h_R$ independente do mercado e recuperação $\rho$:

$$V(t) = \sum_i PV_i(t)\;\frac{S(T_i)}{S(t)}, \qquad S(t) = e^{-(1-\rho)\int_0^t h_R}$$

**Exemplo.** Dois fluxos com valor presente de +100: um em 1 ano, outro em 2. Hazard de 4% ao ano, sem recuperação.

- Fluxo de 1 ano: $100\,e^{-0{,}04} = 96{,}08$.
- Fluxo de 2 anos: $100\,e^{-0{,}08} = 92{,}31$.
- Total: 188,39, contra 200 do trade comum.

**Por que $(1-\rho)$?** Na extinção recebe-se $\rho V$, então só $(1-\rho)V$ se perde. É como se o trade morresse com uma hazard menor.

> **Cuidado ao implementar.** A perna CDI costuma ser precificada em um atalho: os juros de todos os períodos se cancelam e sobra o principal. Com um peso diferente em cada pagamento, isso não vale mais. O motor separa cada período antes de aplicar a sobrevivência (`split_periods`).

## 2. O risco muda de lugar

USD fixo x CDI, 20 milhões, 5 anos, cliente novo BB. Recebemos a perna em dólar, à taxa que zera o MtM:

| Extingue com | Taxa em dólar | CVA sem CSA | FVA sem CSA | CVA com CSA |
|---|---|---|---|---|
| nada | 3,98% | 673,8 mil | 158,1 mil | 54,4 mil |
| o cliente | 5,40% | 0 | 145,8 mil | 49,0 mil |
| o cliente, recuperação de 40% | 4,85% | 255,9 mil | 150,6 mil | 35,7 mil |
| terceiro BB, independente | 5,40% | 494,5 mil | 116,5 mil | 40,3 mil |
| terceiro BB, metade junto | 5,40% | 276,1 mil | 130,2 mil | 44,7 mil |

Quatro leituras:

1. **O CVA zera, mas o risco não some.** Ele vai para a taxa. Com o dólar subindo pelo diferencial de juros, esperamos receber no fim do swap. A extinção leva embora esse valor, e pedimos 1,42 ponto a mais por ano.
2. **A cláusula tira mais que o CVA.** O CVA perde 60% (a LGD); a extinção sem recuperação perde 100%.
3. **O preço não depende da correlação; o CVA depende.** As três linhas com 5,40% têm a mesma hazard. O que muda é com que frequência o trade ainda vive quando o cliente quebra.
4. **Com CSA, o CVA não zera.** Ver a seção 4.

> **A ponta importa.** Se esperamos pagar no fim, a extinção nos favorece, e a taxa ao par anda para o outro lado.

## 3. O XVA: três mundos, sem sortear defaults

Dado o mercado, a única dúvida é o estado da referência. Como ele não depende do mercado, basta calcular o netting set em cada estado e tirar a média com as probabilidades certas:

| Mundo | Trades | Peso no CVA | Peso no DVA, FVA e ColVA |
|---|---|---|---|
| A referência vive | todos | $q\,(1-k)$ | $q$ |
| Quebra junto com o cliente | os outros + $\rho V$ do extinguisher | $q\,k$ | 0 |
| Já tinha quebrado | só os outros | $1-q$ | $1-q$ |

- $q$: chance de a referência chegar viva à data, dado que o cliente chegou.
- $k$: parte dos defaults do cliente que derrubam também a referência.

Os dois saem do modelo de **choque comum** (Marshall-Olkin). São três relógios independentes: um só do cliente, um só da referência e um que derruba os dois. Com `joint` = parte dos defaults do cliente que são do terceiro relógio:

$$h_{comum} = \min(joint\cdot h_C,\; h_R), \qquad q(t) = e^{-\int_0^t (h_R - h_{comum})}$$

O mínimo existe porque a referência não pode quebrar junto mais vezes do que quebra ao todo. Assim, um terceiro AAA com `joint` de 100% contra um cliente BB fica limitado pela hazard do AAA.

**Por que não sortear os defaults?** A conta exata não tem o ruído de um evento raro, e os deltas continuam suaves. O teste sorteia mesmo assim, e confere:

| | Exato | Sorteado | Erro padrão |
|---|---|---|---|
| Terceiro, sem CSA | 22.674 | 23.013 | 510 |
| Cliente, sem CSA | 8.943 | 8.855 | 460 |
| Terceiro, com CSA | 8.200 | 8.173 | 193 |
| Cliente, com CSA | 15.563 | 15.478 | 639 |

**O netting continua certo.** A conta é no netting set inteiro. Quando o extinguisher some, os outros trades perdem a compensação que ele dava, e a exposição pode até subir.

## 4. Com CSA, o extinguisher do cliente tem risco próprio

Suponha que o swap valha −10 para nós e que tenhamos entregue 10 de colateral. O cliente quebra. Num swap comum, devemos 10 e ele tem 10 nossos: ficamos quites. No extinguisher, o swap acaba, não devemos nada, e os nossos 10 estão com um cliente quebrado. A exposição é 10.

É o mundo "quebra junto", em que o colateral ainda é o de antes: $E = V_{outros} + \rho V - C$. No teste, o CVA é 14.551 com a cláusula e 9.727 sem ela.

> **No trabalho,** verifique se o colateral entregue fica segregado. Se ficar, esse risco some.

## 5. Sensibilidades e explain

- **Mercado:** cada mundo é um netting set a mais, com outro peso. O adjunto não precisou mudar.
- **Crédito:** o CR01 comum só reintegra os perfis. Aqui o crédito muda também o valor do trade e a chance de ele existir, então `sensitivity_rows` refaz a rodada por faixa, com os mesmos cenários. O terceiro ganha linhas próprias (`ref BB`).
- **Explain:** o efeito de PD junta o cliente e as referências. No teste: 2.706,6 realizado, 2.696,0 previsto.
- **Custo:** a rodada de um netting set com extinguisher é cerca de 2 vezes a comum. Com terceiro, CSA e recuperação, são três mundos.

## 6. Como usar

```cpp
Extinguisher x;                       // name vazio: o próprio cliente
x.recovery = 0.4;
trade.extinguisher = x;

Extinguisher y;
y.name = "TERCEIRO_1", y.rating = "BB";  // set_engine busca a hazard pelo rating; ou preencha y.hazard
y.joint = 0.5;                        // metade dos defaults do cliente o derruba junto
```

Na tela de cotação, o campo **Extingue se quebrar** está nos swaps com fluxos e nos trades simples.

**De onde tirar o `joint`?** Não há preço de mercado para ele. Um ponto de partida: 0 para empresas sem relação, 100% para garantidor e garantido, e um valor alto, decidido pelo crédito, para o mesmo grupo. Mostre a faixa ao trader, em vez de um número só.

## 7. O que não cobre

- **Juros e inflação junto com o crédito.** O dólar já pode saltar no default: ver [salto_cambio_default.md](salto_cambio_default.md). Os números desta página são sem salto.
- **Crédito incerto.** As hazards são curvas fixas: a exposição não vê o spread da referência abrir no caminho.
- **MPOR na extinção do terceiro.** Quando só ele quebra, o colateral é ajustado na hora, sem a espera da chamada.
- **Mais de 3 referências** no mesmo netting set, e funding no nível do portfólio.
- **Terceiros na tela.** Dois terceiros com o mesmo rating, a mesma chance de quebrar junto e o mesmo salto contam como a mesma empresa. No código, o `name` os separa.
- **bp ao ano da cobrança.** Divide pelo prazo contratual, sem descontar a chance de o swap acabar antes.

## Exercícios

1. Com hazard de 5%, recuperação zero e um único fluxo de +100 (valor presente) em 3 anos, quanto vale o extinguisher? (Resposta: 86,07.)
2. E com recuperação de 40%? (Resposta: $100\,e^{-0{,}09} = 91{,}39$.)
3. Cliente com hazard de 4%, terceiro com 1%, `joint` = 50%. Que parte dos defaults do cliente derruba o terceiro? (Resposta: 25%, o limite.)
