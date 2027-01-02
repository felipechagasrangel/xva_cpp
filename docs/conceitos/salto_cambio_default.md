# Crédito x dólar: o salto do câmbio no default

O CVA comum supõe que o default do cliente e o dólar não têm relação. Para um cliente que sofre com o dólar alto, isso está errado do lado ruim: ele quebra justamente quando mais nos deve. É o *wrong-way risk* (WWR).

O mesmo efeito com um CDS, em que quem salta é a proteção: [cds.md](cds.md).

Aqui a relação é um número só, o **salto**: quanto o dólar sobe, em relação ao que valia, quando a empresa quebra. Código: `FxJump` em [trades.hpp](../../include/qf/xasset/gmc/trades.hpp) e `jump_factor` em [engine_worlds.hpp](../../include/qf/xasset/gmc/engine_worlds.hpp). Testes: `tests/test_extinguisher.cpp`.

## 1. O tamanho do efeito

NDF de dólar, 20 milhões, 2 anos, cliente novo BB, ao par. CVA em R$:

| Salto no default do cliente | Compramos dólar, sem CSA | Compramos, com CSA | Vendemos dólar, sem CSA |
|---|---|---|---|
| 0 | 72,1 mil | 15,6 mil | 73,0 mil |
| +20% | 260,0 mil | 261,0 mil | 14,8 mil |
| +40% | 488,3 mil | 515,9 mil | 2,8 mil |

1. **O lado decide.** Se compramos dólar, o cliente nos deve quando o dólar sobe: o risco piora (*wrong-way*). Se vendemos, melhora (*right-way*).
2. **O CSA quase não protege.** O último colateral foi chamado com o câmbio de antes. O salto vem junto com o default, e não há mais chamada. É a maior mudança: o CVA com CSA fica 17 vezes maior.
3. **O preço do NDF não muda.** O forward de mercado já é a média entre os cenários com e sem salto. Só muda quanto se perde no default.

**Conta de cabeça.** A chance de default em 2 anos é de cerca de 12%. A LGD é 60%. Um salto de 20% sobre 20 milhões são 4 milhões. $0{,}12 \times 0{,}6 \times 4 = 0{,}29$ milhão: a mesma ordem dos 260 mil da tabela, antes de descontar e de contar o câmbio de cada data.

## 2. O modelo

Seja $S(t)$ o câmbio que o motor já simula, com o forward de mercado, e $H(t)$ a hazard acumulada da empresa. Com salto $J$:

$$S_{vivo}(t) = S(t)\,e^{-J H(t)}, \qquad S_{\text{depois do default em } u} = S(t)\,e^{-J H(u)}\,(1+J)$$

**Por que o câmbio "vivo" é menor?** Porque a média precisa dar o forward de mercado. Se em alguns cenários o dólar salta, nos outros ele tem de ficar um pouco abaixo.

**Exemplo.** Hazard de 6% ao ano, 2 anos, salto de 20%: $H = 0{,}12$.

- Enquanto a empresa vive: $e^{-0{,}2\times0{,}12} = 0{,}976$. O câmbio fica 2,4% abaixo do forward.
- No instante do default, em 2 anos: $0{,}976 \times 1{,}2 = 1{,}171$. Fica 17% acima.

**Não é preciso acreditar que a empresa move o dólar.** Uma empresa média não move. O número também pode ser lido ao contrário: *dado que ela quebrou, quão mais alto o dólar costuma estar?* As datas de default vêm de cenários de dólar alto, e a conta é a mesma.

## 3. Por que salto, e não correlação?

O caminho mais conhecido é simular a hazard e correlacioná-la com o dólar (como em `wwr.hpp`, com os juros). O problema é que o efeito sai pequeno, mesmo com correlação alta. Com hazard gaussiana de vol $\sigma_h$, o câmbio dado o default se desloca por cerca de

$$\rho\,\sigma_S\,\sigma_h\,T^2/2$$

Com $\rho = 60\%$, $\sigma_S = 16\%$ e $\sigma_h = 1{,}5\%$ ao ano: 0,3% em 2 anos e 1,8% em 5 anos. Um evento que derruba uma empresa endividada em dólar costuma ser bem maior que isso.

| | Correlação com a hazard | Salto no default |
|---|---|---|
| Efeito possível | pequeno | qualquer tamanho |
| Fatores a simular | mais um por empresa | nenhum |
| Vê o colateral falhar | quase nada | sim |
| Parâmetros | $\rho$, $\sigma_h$, reversão | um, fácil de explicar |
| Exposição vê o spread abrir | sim | não |

## 4. No extinguisher

O swap só paga enquanto a referência vive, ou seja, só nos cenários **sem** o salto. O câmbio a termo que importa é o "vivo":

| NDF ao par, 2 anos | Taxa a termo |
|---|---|
| Comum | 6,6899 |
| Extingue com o BB, sem salto | 6,6899 |
| Extingue com o BB, salto de 20% | 6,5211 |

O extinguisher vende ao cliente a proteção contra o dólar **menos** o cenário em que ele quebra com o dólar disparado. Por isso a taxa é 2,5% menor. Para quem compra dólar a termo do banco, é um hedge mais barato que falha no pior momento.

O CVA do extinguisher do próprio cliente, sem CSA, continua zero, com qualquer salto.

## 5. Como entra no motor

O câmbio entra no preço de forma homogênea: multiplicar o dólar por $\phi$ é o mesmo que multiplicar a quantidade por $\phi$ e dividir o strike por $\phi$.

$$V(\phi S;\,K) = \phi\,V(S;\,K/\phi)$$

Então cada mundo de [extinguisher.md](extinguisher.md) ganha um fator $\phi$ por fluxo e data, e o resto (preço, adjunto, vegas) fica igual:

| Mundo | $\phi(t)$, antes de o fluxo fixar |
|---|---|
| Vive | $e^{-JH(t)}$ |
| Quebra junto com o cliente | $e^{-JH(t)}(1+J)$ na exposição; sem o $(1+J)$ no colateral |
| Já quebrou | média de $e^{-JH(u)}(1+J)$ sobre os instantes $u$ possíveis |

Fluxo que já fixou não salta.

**Custo.** Só com o salto do cliente são dois mundos, e a rodada custa cerca de 2 vezes a comum.

**Conferência.** O teste sorteia o default e o salto, com o instante verdadeiro de cada um:

| CVA, salto de 40% | Exato | Sorteado | Erro padrão | Sem o salto |
|---|---|---|---|---|
| Terceiro, sem CSA | 42.421 | 42.692 | 1.094 | 58.034 |
| Terceiro, com CSA | 1.650 | 1.615 | 129 | 2.197 |
| Cliente, sem CSA | 282.813 | 281.555 | 3.539 | 113.575 |
| Cliente, com CSA | 184.591 | 183.883 | 1.568 | 0 |

Nesse teste a margem é perfeita (sem MPOR nem MTA), e por isso o CVA sem salto é zero.

## 6. Como usar

```cpp
netting_set.fx_jump = {"USDBRL", 0.20};   // o dólar sobe 20% se o cliente quebrar: vale para todos os trades

Extinguisher y;                           // terceiro
y.name = "TERCEIRO_1", y.rating = "BB", y.joint = 0.5;
y.fx_jump = {"USDBRL", 0.10};             // e 10% se o terceiro quebrar
```

Na cotação:

- **Sales** não informa: o pedido sai com zero.
- **Trader** vê sempre o cenário "Dólar +20% no default do cliente", e pode impor outro número em "Dólar no default".
- O terceiro do extinguisher tem o seu próprio "Dólar sobe".

O salto é do netting set inteiro. O incremental compara as duas carteiras com o **mesmo** salto.

> **Cuidado ao implementar.** Isso vale também para o salto do terceiro. Se ele só existir na carteira "depois", os trades antigos em dólar são reavaliados com um risco novo, e a conta vai para o trade novo. Aqui o "antes" recebe a mesma referência (`GenericNettingSet::references`). O teste cota um trade minúsculo, que precisa custar zero.

Os saltos do cliente e do terceiro se compõem quando os dois quebram juntos: +15% e +20% dão +38%.

## 7. De onde tirar o número

Não há CDS da maioria dos clientes em duas moedas, que seria a fonte de mercado. Alternativas, da melhor para a mais simples:

1. **Balanço.** Quanto da dívida e da receita é em dólar, e com que câmbio a empresa deixa de pagar. Se o limite é 30% acima do atual, o salto é dessa ordem.
2. **Histórico.** O dólar nas datas de default ou recuperação judicial, contra o forward de um ano antes, por setor.
3. **Faixas por perfil,** decididas pelo comitê de crédito: exportador (negativo ou zero), doméstico (pequeno), importador ou endividado em dólar (alto).

> **Mostre a faixa, não um número.** O CVA é quase linear no salto, e a incerteza do parâmetro é maior que a do modelo.

## 8. Quanto se perde, e quanto disso é o salto

O CVA mistura a chance de quebrar com o tamanho da perda. Cinco números separam as coisas. Código: `jump_ladder` em [wrong_way.hpp](../../include/qf/xasset/wrong_way.hpp). Testes: `tests/test_wrong_way.cpp`.

**1. Perda se o cliente quebrar hoje.** Não tem probabilidade nem simulação:

$$\text{perda} = LGD \times \max\big(V(S(1+J)) - C,\; 0\big)$$

$V(S(1+J))$ é o MtM do netting set com o dólar já saltado. $C$ é o colateral de hoje, chamado **antes** do salto.

**Exemplo à mão.** Compramos US$ 4 milhões a termo. A perna em dólar vale R$ 20 milhões, o MtM é R$ 0,5 milhão e a LGD é 60%. Com o salto de 20%, a perna em dólar sobe R$ 4 milhões e o MtM vai a 4,5 milhões.

| | Sem salto | Dólar +20% |
|---|---|---|
| Sem CSA | 0,6 × 0,5 = **0,3 mi** | 0,6 × 4,5 = **2,7 mi** |
| CSA que cobre o MtM de hoje (C = 0,5) | 0,6 × 0 = **0** | 0,6 × (4,5 − 0,5) = **2,4 mi** |

O CSA zera a perda de hoje sem o salto, e quase não ajuda com ele.

**2. CVA do wrong-way risk** = CVA com o salto do netting set − CVA sem salto. Positivo é *wrong-way*, negativo é *right-way*. Se o netting set não usa salto, é zero: não há nada cobrado.

**3. Escada.** O mesmo netting set com o dólar em −20%, −10%, 0, +10%, +20% e +30%. Os saltos são **absolutos**: a linha de +20% troca o salto do netting set, não soma a ele. Se o salto oficial é outro, como 15%, ele entra na lista.

**4. CVA por 1 ponto a mais de salto** = diferença entre os dois degraus vizinhos ÷ pontos entre eles. O sinal dá a **direção** do netting set, mesmo quando o salto oficial é zero.

**5. Razão ("vezes")** = CVA com o salto ÷ CVA sem salto. Como a probabilidade de default e a LGD são as mesmas nos dois, sobra a razão entre as exposições médias no default.

> **Comparar com o multiplicador regulatório pede cuidado.** O do capital é a exposição com a relação ÷ a média sem ela, no portfólio inteiro, em geral em 1 ano. Aqui o peso é a chance de default em cada data, até o vencimento, e um cliente por vez. Serve como ordem de grandeza, não para substituir o número do capital.

**Onde aparece.** Na aba Estresse da carteira: ranking por CVA e perda de cada cliente. Na tela do trader: o que os trades novos acrescentam ao CVA em cada salto, e a perda do netting set antes e depois deles. O quadro do trader chega com o estresse, depois do preço.

**No CDS, a perda de hoje é uma média.** A referência pode quebrar junto com o cliente. A conta pesa os dois casos pela chance de cada um ([cds.md](cds.md)).

**Para replicar em outro sistema.** A perda de hoje é a mais barata: reavalie a carteira uma vez com o dólar multiplicado por $1+J$ e subtraia o colateral. Não pede Monte Carlo. A escada pede uma simulação por salto, só para quem tem dólar, com os **mesmos sorteios**. Sem isso, a diferença entre dois saltos vira ruído.

## 9. O que não cobre

- **Opções de dólar já na carteira.** O salto muda o nível, mas a vol usada até o vencimento é a de sempre. A chance de um salto futuro não aumenta o preço da opção.
- **Mundo "já quebrou".** Usa a média sobre o instante do salto. A dispersão que se perde é de poucos por cento do câmbio.
- **Média asiática em andamento.** Um fator só vale para a média inteira do que ainda não era conhecido hoje. No default no meio da janela, os dias que fixaram depois de hoje saltam junto.
- **Juros e inflação.** Só o câmbio salta. Num estresse de verdade, o DI abre junto.
- **O nosso default.** O DVA não tem salto.
- **Um salto por cliente na rodada diária.** A rodada oficial do demo não tem salto. A escada da carteira usa os mesmos seis para todos ([visoes_carteira.md](../arquitetura/visoes_carteira.md)).

## Exercícios

1. Hazard de 4%, 3 anos, salto de 30%. Quanto o câmbio "vivo" fica abaixo do forward? (Resposta: $1-e^{-0{,}036} = 3{,}5\%$.)
2. Um exportador vende dólar a termo para o banco. O salto dele deve ser positivo ou negativo? O risco é *wrong-way*? (Resposta: ele quebra com o dólar **baixo**, então negativo. Nós compramos dólar e ele nos deve quando o dólar **sobe**: *right-way*.)
3. No exemplo da seção 8, qual é a perda de hoje com o dólar 20% **menor**, sem CSA? (Resposta: o MtM vai a 0,5 − 4 = −3,5 milhões. Nós devemos a ele, então a perda é zero.)
4. Por que o CVA com CSA fica maior que sem CSA com salto de 40%, na primeira tabela? (Dica: pense no colateral que **nós** entregamos antes do salto.)
