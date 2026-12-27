# Commodity cotada em dólar, liquidada em reais

Código: [commodity.hpp](../../include/qf/xasset/commodity.hpp). Testes: `tests/test_commodity.cpp`, `tests/test_commodity.py` e `tests/test_explain_commodity.cpp`.

> **Onde funciona:** no motor, na cotação, na rodada diária, no explain, na memória de cálculo e nas telas, sempre com `--commodities ARQ.csv`. Exemplo inventado: `data/commodities_ilustrativo.csv`.

**Leia nesta ordem:** §1 e §2 explicam o modelo; §3, qual contrato é qual; §4, os riscos que você hedgeia; §5, o que muda no dia a dia; §6, por que o smile importa. A PTAX tem capítulo próprio: [ptax_e_fixings.md](ptax_e_fixings.md).

## 1. A ideia: a commodity em reais é uma "moeda"

O motor já sabe tratar um ativo com drift `r_BRL − y`. O preço em reais, `C = c · X` (c em US$, X = USDBRL), é um ativo assim. A "taxa" `y` é a que faz o termo reproduzir a curva futura:

```
F_c(T) = c · exp( ∫ (f_USD − y) )     ⇒     y = f_USD − d ln F_c / dT
F_C(T) = C · P_y(T) / P_DI(T) = F_c(T) · F_X(T)
```

- **Curva futura caindo com o prazo** (backwardation): `y` alta. **Subindo** (contango): `y` baixa ou negativa.
- `y` reúne juro do dólar, custo de estoque e conveniência. Não é preciso separar os três: a curva futura já traz a soma.
- `y` entra com vol zero: a curva futura inteira anda em paralelo com o preço à vista.

## 2. Vol e correlação

A vol que o motor usa é a do preço em reais:

```
σ_C² = σ_c² + σ_X² + 2 ρ σ_c σ_X          ρ = corr(preço em US$, USDBRL)
```

Com ρ negativa (dólar sobe quando a commodity cai), a vol em reais pode ser **menor** que a em US$. No exemplo: 34% em US$, dólar a 16%, ρ de −30% → 33% em reais.

A correlação com o dólar é obrigatória no arquivo. As outras, se faltarem, passam pelo dólar. Entre duas commodities, informe a dos preços em US$: `SOJA,corr,BRENT,0.25`.

## 3. Os produtos: três formas de câmbio

`A` é o preço em US$ no fixing, ou a média dele. `f(y)` é `y − K` no termo e `max(±(y − K), 0)` na opção.

| Forma | Paga por unidade | Quem fica com o risco do dólar |
|---|---|---|
| **Composite**, strike em R$ | `f(A · PTAX)` | está no preço: o cliente trava o valor em reais |
| **Strike em US$** | `f(A) · PTAX` | o cliente: ele trava só a commodity |
| **Quanto**, strike em US$ | `f(A) · câmbio fixo do contrato` | quem vende o quanto, e cobra pela correlação |

Na média há mais uma escolha: **quando ela vira reais**.

| | PTAX de cada dia | PTAX do último dia |
|---|---|---|
| Composite: NDF e opção | `f(média de c·PTAX)` | `f(média de c · PTAX final)` |
| Strike em US$: NDF | `média de (c − K)·PTAX` | `(média de c − K) · PTAX final` |
| Strike em US$: opção | `max(±média de (c − K)·PTAX, 0)` | `max(±(média de c − K), 0) · PTAX final` |
| Quanto | não se aplica: o câmbio é fixo | não se aplica |

Na opção com a PTAX de cada dia, o exercício é decidido **em reais**: é o direito de fazer o NDF da linha de cima. Por isso call − put é igual ao NDF. Há contratos parecidos que não são este:

- `média de max(c − K, 0) · PTAX`: uma opção por dia, cada uma exercida sozinha. Vale mais. Monte como vários trades de um fixing.
- `max(média de c − K, 0) · média da PTAX`: o exercício é decidido em US$. O resultado é próximo, mas não igual. Não temos.

Confira no contrato qual é o seu antes de comparar números.

As duas conversões coincidem com média de um dia. Com média de um mês, a diferença no par é mínima (76,1881 e 76,1885 no exemplo). Com média de um ano ela aparece: num termo de 10 mil barris, R$ 4,0 mil e R$ 5,7 mil.

### Como o motor faz

O preço em US$ é a razão entre dois fatores que ele **já simula**: `c = C / X`. Não há fator de risco novo. O tipo de fluxo é `GenericFlow::per`, com `RatioFx`:

| `RatioFx` | Forma | Preço da opção europeia |
|---|---|---|
| `Fixed` | quanto | câmbio fixo × `P` × Black(`F_q`, K, σ_c) |
| `Outside` | strike em US$ | dólar a termo × `P` × Black(`F_c`, K, σ_c) |
| `Inside` | composite com PTAX final | `P` × Black(`F_c·F_X`, K, σ_C) |
| `Daily` | opção sobre a média com strike em US$ e PTAX de cada dia | só existe com média: ver abaixo |

O **ajuste quanto** sai da mesma conta de convexidade das outras pernas lognormais. Com a vol dos juros em zero:

```
F_q(T) = F_c(T) · exp( −ρ σ_c σ_X T )
```

A intuição: com ρ negativa, o petróleo sobe quando o dólar cai. Quem recebe em US$ ganha mais justamente quando cada dólar vale menos; no quanto essa perda não existe, então o preço é **maior**. Com o dólar a 16% e ρ de −30%, em 2 anos: 73,00 → 75,42.

Na opção sobre a média, a aproximação é a de Levy: a média é tratada como lognormal, com os dois primeiros momentos corretos. Contra uma simulação independente, com média de um ano, a diferença ficou abaixo de 0,5%, perto do erro padrão da simulação.

### Opção com strike em US$ e PTAX de cada dia: uma troca

Separe o que se recebe do que se paga. Os dois são médias, e as duas andam com o dólar:

```
U = média de c·PTAX          V = K · média da PTAX          paga max(U − V, 0)
```

É uma **opção de troca** (Margrabe): Black com `U` no lugar do ativo e `V` no lugar do strike. A vol é a da **razão** `U/V`:

```
var = ln( E[U²]/E[U]² ) + ln( E[V²]/E[V]² ) − 2 ln( E[UV]/(E[U]·E[V]) )
```

Os três momentos saem exatos da covariância entre os dias. O dólar quase some da razão, e sobra perto da vol da commodity em US$, como deve ser com strike em US$.

**Com a média em andamento**, o que já fixou é um número em reais, `D = soma de peso·(c − K)·PTAX`. Ele não depende mais do dólar. Se `D` é positivo, soma em `U`; se é negativo, soma em `V` (aproximação de Kirk). Consequência no hedge: com metade da média fixada, um trade bem dentro do dinheiro tem só metade do delta de dólar.

| Conferido contra simulação independente | Motor | Simulação (erro padrão) |
|---|---|---|
| Call, média de um ano | 56,28 | 56,14 (0,30) |
| Put, média de um ano | 89,51 | 89,53 (0,30) |
| Metade fixada, perto do dinheiro, call | 7,80 | 7,78 (0,04) |
| Metade fixada, put fora do dinheiro | 1,064 | 1,007 (0,012) |

A última linha mostra o limite: bem fora do dinheiro, no meio da média, a aproximação erra uns 6% de um valor pequeno.

**Como fazer no trabalho, sem AAD:** guarde por trade os pares (preço, PTAX) já fixados. Em cada cenário, some o passado em `D`, calcule os dois forwards por dia e os três momentos. O custo é linear no número de dias, porque a dupla soma se faz com somas acumuladas de trás para frente.

## 4. Riscos

O motor simula `C` (em reais) e `y`. Ninguém negocia nem um nem outro. Por isso cotação, carteira e explain mostram o risco no que se negocia:

| Nome na tela | O que se move | O que fica parado | Como sai do motor |
|---|---|---|---|
| `USDBRL` +1% | o dólar | preço em US$ | delta de `X` + delta de `C` |
| `BRENT` +1% | o preço em US$, com a curva futura em paralelo | dólar | delta de `C` |
| `USD` +1 bp | juro em dólar | futuros em US$ | delta de `f_USD` + delta de `y` |
| `BRENT curva` +1 bp ao ano | a inclinação da curva futura | preço à vista e juros | − delta de `y` |
| `BRENTBRL` +1 ponto de vol | a vol do preço **em reais** | | vega de `C` |

Sem as somas da última coluna, o hedge de câmbio sairia errado: o do motor supõe que o petróleo em reais não se mexe quando o dólar sobe. O teste compara cada linha com o recálculo completo, e a maior diferença é de 0,12%.

Outros pontos:

- **No quanto, dólar +1% não muda nada**: o delta da commodity em reais e o do dólar se cancelam. Com strike em US$, tudo escala com o dólar.
- **Correlação commodity × dólar, ±10 pontos**: é cenário da cotação. No quanto muda o preço, e a tela do trader mostra o futuro com a correlação 10 pontos acima e abaixo. **Ela não tem cotação direta**: trate como premissa, com reserva de modelo.
- **A vega não está aberta** em vol da commodity, vol do dólar e correlação. Ela é a da vol do preço em reais, que mistura as três (§2).
- **Dólar que salta no default do cliente** leva a commodity junto. No quanto isso não acontece: `C` e `X` saltam juntos, e a razão não se mexe. Compra de 50 mil barris por um ano, strike em US$, cliente A, sem CSA, salto de 25%: o CVA vai de R$ 11,2 mil para R$ 14,0 mil.
- **O sentido importa (wrong way risk).** Um exportador que vende petróleo a termo perde quando o preço sobe, mas aí a receita dele também sobe. Um consumidor é o contrário. O modelo supõe que o default não depende do preço da commodity: esse efeito não está no CVA.

## 5. No dia a dia: rodada, explain e memória

```powershell
.\build\Release\demo_carteiras.exe --commodities data/commodities_ilustrativo.csv --fixings data/fixings_ilustrativo.csv
```

A carteira sintética ganha quatro trades de cada commodity: termo em R$, NDF asiático em US$ com a PTAX do dia, call asiática em US$ e um quanto. A call usa a PTAX final na primeira e na terceira commodity do arquivo, e a de cada dia na segunda. O resto da carteira não muda: os sorteios das commodities são à parte.

**O mesmo dia, visto pelo explain.** C2-NS2 no dia de estresse do demo (14/01/2026, 300 cenários), efeito no CVA em R$ mil:

| Fator | Realizado | Previsto pelo hedge de ontem |
|---|---|---|
| `USDBRL` | 82,3 | 81,0 |
| `USD` (juro em dólar) | −16,5 | −16,6 |
| `COBRE` | 11,8 | 10,9 |
| `COBRE curva` | −1,1 | −1,1 |
| `SOJA` | −4,6 | −4,9 |
| `SOJA curva` | −0,6 | −0,6 |

Se o explain usasse os fatores do motor, a linha da soja somaria a queda dela com a alta do dólar, e as duas mesas discutiriam o mesmo número.

- **Curva futura no slippage:** ela entra no hedge junto com câmbio e ativos, e não no DV01. Quem hedgeia commodity com futuros do mesmo vencimento já cobre a inclinação. Se a sua mesa hedgeia só com o primeiro vencimento, olhe o previsto de `BRENT curva`: é o que fica descoberto.
- **Estresse da carteira:** com commodities no mercado, há mais dois cenários, preço em US$ +20% e −20%.
- **Memória de cálculo:** a planilha refaz o preço em reais (`US$ × dólar`) e a vol em reais (a fórmula do §2), e lista cada fixing. Ver [memoria_de_calculo.md](../arquitetura/memoria_de_calculo.md).
- **PFE:** usa `vol_hist`, se o arquivo trouxer.

## 6. Smile

Smile é a vol mudar com o strike. Sem arquivo, há **uma** vol por commodity. Com `--smile ARQ.csv`, cada opção é apreçada com a vol do strike dela: ver [smile.md](smile.md). Onde isso pesa:

| Produto | Quanto depende do smile |
|---|---|
| Termo e NDF, com ou sem média | o preço não depende. O CVA depende pouco, porque é uma opção sobre o trade, e essa parte não é corrigida |
| Opção perto do dinheiro | pouco |
| Opção longe do dinheiro | muito: a vol certa é a daquele strike |
| Composite (strike em R$) | depende do smile **da commodity e do dólar** ao mesmo tempo; o motor combina os dois por aproximação |
| Quanto | a opção usa o smile da commodity; o ajuste do forward (`ρ σ_c σ_X`) continua com as vols no dinheiro |

## 7. O que não cobre

- **Smile nos cenários:** eles são sorteados com uma vol só ([smile §4](smile.md#4-o-que-fica-de-fora-os-cenários)).
- **Salto do dólar no quanto:** o câmbio fixo não salta, mas o modelo também não faz o preço em US$ da commodity reagir ao evento.
- **Atraso do pagamento na opção com PTAX de cada dia:** usa o forward puro, como os outros asiáticos em reais.
- **Média do primeiro vencimento × média de um contrato fixo.** A curva deste modelo é a do preço à vista (ou do primeiro vencimento, que rola). Se o contrato olha **um** vencimento só, o futuro dele não tem inclinação: use um arquivo em que todos os `future` são o preço daquele contrato.
- **Vol que cai com o prazo do futuro** (efeito Samuelson) e **sazonalidade da vol**, comum em grãos e energia. A vol em US$ é uma só por commodity. A sazonalidade do **preço** entra pela curva futura, mas só nos prazos que você informar.
- **Barreira, TARF e swap com vários vencimentos num trade só** (hoje: um trade por vencimento).
- **Calibração:** futuros e vols vêm do arquivo. Não há leitura automática de bolsa.
