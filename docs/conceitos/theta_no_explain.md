# Theta no explain: por que a curva rolada

O XVA muda de um dia para o outro mesmo quando nada de novo acontece, porque o tempo passou. O **theta** é essa parte. Separá-lo depende de uma escolha: o que se supõe que a curva faz quando passa um dia. Aqui ela **rola**.

Os números deste texto são inventados.

## 1. A ideia em um exemplo

Ontem (D-1) a curva dizia:

| Dia do vencimento | Taxa forward de ontem |
|---|---|
| daqui a 1 ano | 10,00% |
| daqui a 1 ano e 1 dia | 10,02% |

Passa um dia. O que ontem estava a "1 ano e 1 dia" hoje está a "1 ano". A taxa de hoje para 1 ano é **10,02%**.

Houve notícia? Não. Esse número já estava na curva de ontem, e nos preços de ontem.

| Convenção | Como lê este dia | Theta | Market |
|---|---|---|---|
| **Curva rolada** (a daqui) | a taxa daquele **vencimento** não mudou | tudo | zero |
| Curva parada por prazo | a taxa de **1 ano** subiu 2 bp | só uma parte | +2 bp, um movimento que não houve |

A curva rolada é a que descreve o que aconteceu. É também como o mercado brasileiro olha a tela: um contrato de DI futuro tem vencimento fixo, e a variação do dia é a do **mesmo contrato**, não a do mesmo prazo.

**O que a curva rolada não é.** Ela não é uma previsão de que os forwards vão se realizar. É o ponto zero: o dia em que ninguém foi surpreendido. Toda diferença para ela é notícia, e vai para `market`.

## 2. As contas

Seis rodadas, e cada termo é a diferença entre duas delas:

| Rodada | Data | Mercado e funding | PD, rating e LGD | Posição |
|---|---|---|---|---|
| `standard` D-1 | D-1 | D-1 | D-1 | D-1 |
| `theta` | **D0** | **D-1 rolado** | D-1 | D-1 |
| `market` | D0 | **D0** | D-1 | D-1 |
| `pd` | D0 | D-1 rolado | **D0** | D-1 |
| `pos` | D0 | D0 | D0 | D-1 |
| `standard` D0 | D0 | D0 | D0 | **D0** |

```
explain_theta  = theta - standard D-1
explain_market = market - theta
explain_pd     = pd - theta
explain_pos    = standard D0 - pos
cross          = delta - (explain_theta + explain_market + explain_pd + explain_pos)
slippage       = explain_market - hedges
hedges         = sensibilidade de D-1 × (D0 - D-1 rolado)
```

**A regra que não pode ser quebrada:** `market`, `pd` e `hedges` partem todos do `theta`. Se o theta usa a curva rolada e o market compara no mesmo prazo, a rolagem entra nos dois, e o cross recebe o erro com sinal trocado.

Com tudo no mesmo ponto de partida, o **cross** vira uma coisa só: o efeito de mercado e PD mudarem **juntos**. Se só um dos dois muda, ele é zero.

## 3. Um dia refeito à mão

Conta simplificada, para caber numa calculadora: temos R$ 100 milhões a receber em 504 dias úteis, e o CVA é

```
CVA = perda esperada ao ano × prazo em anos × valor de hoje do que temos a receber
```

Ontem: forward de 10% no primeiro ano e de 12% no segundo, em taxa contínua, e perda esperada de 2% ao ano.

| | D-1 | D0 |
|---|---|---|
| Dias até o vencimento | 504 | 503 |
| Curva | 10% e 12% | a rolada, **mais 10 bp** |
| Perda esperada | 2,0% | **2,1%** |
| Posição | R$ 100 milhões | **R$ 110 milhões** |

**Rolar a curva.** O 12% começava depois de 252 dias; hoje, depois de 251:

```
ontem:  10% × 252/252 + 12% × 252/252 = 0,220000   ->  valor = 100 mi × e^-0,220000 = 80.251.880
rolada: 10% × 251/252 + 12% × 252/252 = 0,219603   ->  valor = 100 mi × e^-0,219603 = 80.283.732
```

**As seis rodadas:**

| Rodada | Conta | CVA (R$) |
|---|---|---|
| `standard` D-1 | 2,0% × 504/252 × 80.251.880 | 3.210.075 |
| `theta` | 2,0% × 503/252 × 80.283.732 | 3.204.978 |
| `market` | 2,0% × 503/252 × 80.123.643 (curva + 10 bp) | 3.198.587 |
| `pd` | 2,1% × 503/252 × 80.283.732 | 3.365.226 |
| `pos` | 2,1% × 503/252 × 80.123.643 | 3.358.516 |
| `standard` D0 | `pos` × 110/100 | 3.694.368 |

**Os termos, ao lado da regra antiga** (market e pd na data de D-1, comparando no mesmo prazo, com o tempo dentro do cross):

| Termo | Curva rolada | Regra antiga |
|---|---|---|
| `explain_theta` | −5.098 | não existia |
| `explain_market` | −6.391 | −6.668 |
| `explain_pd` | +160.249 | +160.504 |
| `explain_pos` | +335.852 | +335.852 |
| `cross` | **−320** | **−5.395** |
| delta | +484.292 | +484.292 |

Há arredondamento de R$ 1 na soma. O delta é o mesmo: muda só a explicação.

**O theta tem duas forças opostas.** Um dia a menos de risco reduz o CVA. E o valor a receber cresce com os juros do dia, o que aumenta o CVA. Aqui ganha a primeira.

**O cross de −320 é conferível:** a PD subiu 5% e o market foi de −6.391, então o produto é 5% × −6.391 = −320.

**O hedge:** a sensibilidade de ontem era de −R$ 642 por bp. Com 10 bp, o previsto é −6.420, e o slippage é −6.391 + 6.420 = +29.

**E num dia sem surpresa?** Com a curva rolada, o delta é −5.098, todo em theta. Com a regra antiga, apareceriam −255 em market e −4.843 no cross, sem que nada tivesse acontecido.

## 4. O que entra no theta

| Acontece no dia | Termo |
|---|---|
| Menos um dia de exposição a default, e juros de um dia | `theta` |
| A curva de juros rola sobre os próprios forwards | `theta` |
| Fluxo pago ou recebido na data prevista, trade que venceu | `theta` |
| Dólar, ações e commodities mudam de preço | `market`, a variação inteira |
| PTAX ou preço oficial diferente do fechamento | `market` |
| Vols, correlações, FTP e remuneração do colateral | `market` |
| Trade novo, encerramento antecipado, aditivo, mudança de CSA | `pos` |

**Por que o dólar não rola.** O theta deixa spots e vols no nível de ontem, em vez de levar o dólar ao forward. Assim, toda a variação do dólar que se vê na tela é `market`, e casa com o hedge de câmbio, que também é medido contra o fechamento de ontem. O custo da escolha: o ganho ou perda de carregar dólar por um dia (a diferença entre os juros em reais e em dólares) aparece em `market`.

**PD, FTP e colateral também não rolam.** São curvas em degraus por prazo (1 ano, 3 anos, 5 anos), e ficam paradas por prazo. Se a sua curva de PD for muito inclinada, role-a também, e no hedge de crédito junto.

## 5. Sexta para segunda

O relógio deste motor é o **dia útil**, para tudo: juros, default e funding. De sexta para segunda passa um dia, e o theta é de um dia.

Num sistema que conta dias corridos no crédito, no funding ou na curva em dólar (ACT/360), a segunda-feira carrega **três** dias nessas partes e um dia nas taxas em BUS/252. O theta de segunda sai maior, e isso está certo naquele sistema. Ao comparar os dois, olhe primeiro os dias sem fim de semana.

## 6. Quanto muda, na demonstração

Quatro carteiras inventadas, 10 dias de explain, 2.000 cenários. Soma dos valores absolutos do cross de cada carteira e dia, no total dos VAs:

| | Regra antiga | Curva rolada |
|---|---|---|
| 8 dias sem estresse | 78.854 | **5.599** |
| 14/01 e 16/01, dias de estresse | 28.529 | 40.052 |

Nos dias calmos o cross quase some: ele era, na maior parte, tempo. Nos dias de estresse ele **sobe**, e isso também é melhora. Mercado e PD andaram muito no mesmo dia, o termo cruzado é grande de verdade, e antes o tempo escondia parte dele.

**Custo.** Cai: eram 1.171 simulações no explain, e passaram a ser 1.011. `theta` e `market` já eram degraus da [escada](../arquitetura/explain_diario.md#1-o-explain-é-uma-escada-de-reprecificações), e a rodada `market` na data de D-1 deixou de ser necessária.

## 7. Como replicar em outro sistema

1. **Role a curva pelo fator de desconto**, não pela taxa. Para qualquer vencimento T: `P_rolada(D0, T) = P(D-1, T) / P(D-1, D0)`.
2. **Rode a carteira de D-1 na data D0** com essa curva, spots, vols e PD de ontem. É o arquivo `theta`. Os fixings do intervalo entram no nível de ontem.
3. **Troque o mercado inteiro** pelo de D0 e rode: é o `market`. É uma rodada na data D0, e não na de D-1.
4. **`pd` não pede simulação** se os perfis de exposição do `theta` estiverem guardados: basta refazer a integral com as PDs novas.
5. **Mude os hedges junto.** A variação de cada vértice passa a ser D0 menos D-1 **rolado**.
6. **Teste com um dia sem surpresa:** use como mercado de D0 a própria curva rolada. Market, pd, pos, cross e hedges têm de dar zero, e o delta tem de ser todo theta.

Sem AAD e partindo só dos arquivos antigos, é **uma rodada a mais** por netting set (a `theta`), e a `market` muda de data.

**A série tem uma quebra.** `explain_market`, `explain_pd`, `cross` e `slippage` mudam de significado no dia da troca. Marque a data, ou recalcule o histórico. Não compare os dois lados.

## 8. No código

| O quê | Onde |
|---|---|
| Rolar a curva | `roll_curve` e `roll_market`, em [explain.hpp](../../include/qf/xasset/explain.hpp) |
| Envelhecer o trade: fluxos pagos, fixings, vencimento | `age`, no mesmo arquivo |
| As seis rodadas e os termos | `DayFiles` e `explain_set` |
| No banco | `explain_files.theta` e a visão `explain_terms` ([banco_sqlite.md](../arquitetura/banco_sqlite.md)) |
| Testes | `tests/test_explain.cpp`: dia sem surpresa com 1, 3 e 25 dias, e cada rodada igual a uma montada à parte |

Rodadas gravadas antes do theta (`runs.schema` até 5) continuam abrindo, com a regra antiga e um aviso na tela.
