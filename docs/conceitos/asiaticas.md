# NDF e opção asiáticos

Um produto asiático usa a **média** do câmbio em vários dias, em vez do câmbio de um dia só:

$$A = \sum_j w_j\,S(t_j), \qquad \text{NDF: } Q\,(A - K), \qquad \text{opção: } Q\,\max(\pm(A-K),\,0)$$

Este capítulo responde três perguntas: precisa de AMC? Precisa de grade diária? E o que fazer quando parte da média já fixou? Código: `GenericFlow::average` em [trades.hpp](../../include/qf/xasset/gmc/trades.hpp), preço e adjunto em [engine_asian.hpp](../../include/qf/xasset/gmc/engine_asian.hpp). Testes: `tests/test_asian.cpp`.

| Produto | Precisa de AMC? | Preço dentro da simulação |
|---|---|---|
| NDF asiático | não | exato |
| Opção sobre a média | não | fórmula fechada aproximada (Levy) |
| Opção com strike flutuante | não | fórmula fechada aproximada (troca) |
| Opção com exercício antecipado | sim | não implementado |

**AMC só entra quando alguém decide.** Na asiática europeia ninguém decide nada: em cada cenário e data, o valor é uma função do que já fixou e do câmbio de agora.

## 1. O NDF: média de forwards

A esperança da média é a média das esperanças:

$$V(t) = P(t,T)\,Q\,\Big(\sum_{\text{fixados}} w_j\,S(t_j) + \sum_{\text{faltam}} w_j\,F(t,t_j) - K\Big)$$

Um NDF asiático é uma cesta de NDFs comuns, um por dia da média. Não há aproximação nova. Vale a mesma convenção dos outros NDFs do motor: sem a convexidade de fixar antes de pagar.

## 2. A média é diária e a grade é mensal

Colocar um nó por dia da média levaria a grade mensal de volta à diária. Não é preciso, porque dentro do mês o modelo é simples: a taxa curta é constante, então o log do câmbio é uma reta mais um browniano.

- **Dias que faltam.** O log do forward é linear entre o começo e o fim do mês. Bastam dois forwards por mês da janela, e os dias saem por interpolação. É exato.
- **Dias que já passaram, entre dois nós $a$ e $b$.** O cenário só tem $S_a$ e $S_b$. Usamos a média do dia dado os dois lados (ponte browniana), com $u = (t_j-a)/(b-a)$:

$$E[S(t_j)\mid S_a,S_b] = S_a^{1-u}\,S_b^{u}\,e^{\frac12\sigma^2 (b-a)\,u(1-u)}$$

O que se perde é a variação do dia em torno dessa média, que é pequena. Com os mesmos cenários, comparando com a grade diária:

| | EPE mensal × diária |
|---|---|
| NDF, média de 63 dias | no máximo 0,26% do pico |
| Opção, média de 126 dias | no máximo 0,04% do pico |

### O câmbio fixa antes, o dinheiro vem depois

O câmbio do dia $t_j$ é pago só em $T$. O valor esperado certo **não** é o termo do dia $t_j$. Nos cenários em que os juros daqui sobem, o câmbio sobe (o termo é $S\,P_{for}/P_{dom}$), mas o pagamento em $T$ passa a valer menos. O câmbio alto chega descontado por mais:

$$E^T[S(t_j)] = F(t,t_j)\,e^{-c_j}, \qquad c_j = \sum_m \Delta t\; a_j^\top \rho\,\big(n_T - n_{t_j}\big)$$

com $a_j$ os choques no log do termo do dia $j$ e $n_x$ a carga da curva daqui até $x$. É a conta de sempre: a covariância entre o que se recebe e o desconto do intervalo.

Quanto o termo puro superestima, no arquivo de mercado de 23/12/2026 (vols históricas):

| Prazo | NDF comum (2 dias) | Média de 21 dias | Média de 1 ano |
|---|---|---|---|
| 1 ano | 0,05 bp | 0,3 bp | 1,0 bp |
| 5 anos | 0,6 bp | 3,5 bp | 31 bp |
| 10 anos | 1,6 bp | 9,7 bp | 92 bp |

Em bp do termo. O motor aplica o ajuste em todo fluxo que fixa antes de pagar. `GenericConfig::fixing_lag = false` volta ao termo puro, para comparar com um sistema que não o tem.

## 3. O que já fixou abate o strike

Seja $R$ a soma do que já fixou. Então $\max(A-K,0) = \max(A_{\text{falta}} - (K-R),\,0)$: uma opção sobre os dias que faltam, com strike $K-R$.

**Exemplo.** Média de 21 dias, strike 5,05, 9 dias já fixados a 5,10 em média.

- $R = \frac{9}{21}\times 5{,}10 = 2{,}1857$ e $K-R = 2{,}8643$.
- Os 12 dias que faltam pesam $12/21$. Por unidade, o strike vira $2{,}8643 \div \frac{12}{21} = 5{,}0125$.
- Ou seja: restam 12/21 de uma opção com strike 5,0125.

Se $K-R \le 0$, a call já está exercida (vale o NDF) e a put vale zero.

## 4. A opção: Levy

Soma de lognormais não é lognormal, e não há fórmula exata. Levy (1992) usa uma lognormal com a **mesma média e a mesma variância** da média que falta. As duas são exatas. Com $p_j = w_j F(t,t_j)$ e $\tau_j = t_j - t$:

$$M = \sum_j p_j, \qquad Q = \sum_{j,k} p_j\,p_k\,\big(e^{\sigma^2 \min(\tau_j,\tau_k)} - 1\big), \qquad v^2 = \ln(1 + Q/M^2)$$

O preço é o de Black com forward $M$, strike $K-R$ e desvio $v$. A soma dupla sai em uma passada, de trás para a frente, com a soma acumulada dos $p_j$.

**Intuição.** Uma média de $n$ dias que começa em $T_0$ tem variância de cerca de $\sigma^2 (T_0 + n/3)$. Com média de 21 dias no fim de 1 ano, isso equivale a 97% da vol: quase uma opção comum. Com média do ano inteiro, cai para 58%.

Erro de Levy contra Monte Carlo com sorteio diário (call, em bp do notional):

| Janela | Vol | Strike | Preço | Erro |
|---|---|---|---|---|
| 21 dias, a partir de hoje | 16% | 100% | 132 | +0,05 |
| 63 dias, daqui a 3 meses | 16% | 100% | 587 | +0,1 |
| 252 dias | 16% | 100% | 677 | +1,9 |
| 252 dias | 16% | 110% | 199 | −1,0 |
| 252 dias | 30% | 100% | 987 | +6,2 |
| 252 dias | 30% | 130% | 118 | −6,0 |

> Para dólar com janela de até 3 meses, o erro é desprezível. Com janela de 1 ano e vol de 30%, o erro na call bem fora do dinheiro chega a 5% do prêmio. Aí vale um ajuste de terceiro momento ou Monte Carlo.

### A vol dos juros

A vol acima é a do câmbio. O câmbio a termo também balança com os juros daqui e os de fora ([opcoes_de_cambio §3](opcoes_de_cambio.md#3-a-vol-dos-juros-também-entra)), e isso muda a soma dupla: no lugar de $\sigma^2\min(\tau_j,\tau_k)$ entra a **covariância** entre os logs dos dois dias, $C_{jk}$.

Só com o câmbio, $C_{jk}$ é a variância até o primeiro dia. Com juros aleatórios, não: a taxa que subiu até o dia $j$ continua empurrando o câmbio até o dia $k$. Então $C_{jk}$ depende dos dois dias, e a soma ficaria quadrática no número de fixings.

O código (`RateCov`) evita isso: para cada dia $j$, guarda a média de $C_{jk}$ sobre os dias seguintes, com os pesos do contrato. Essa tabela é feita uma vez, vale para todos os cenários e é dividida entre trades de mesma agenda.

Call de média de 21 dias no termo, US$ 1 milhão, no arquivo de mercado de 23/12/2026:

| Prazo | Prêmio, só câmbio | Com os juros | Diferença | No CVA |
|---|---|---|---|---|
| 3 meses | 106.768 | 106.671 | −0,1% | −0,0% |
| 1 ano | 234.523 | 236.222 | +0,7% | +0,1% |
| 2 anos | 317.183 | 331.939 | +4,7% | +1,1% |
| 3 anos | 368.450 | 405.148 | +10,0% | +2,4% |
| 5 anos | 421.870 | 510.714 | +21,1% | +5,2% |
| 10 anos | 433.962 | 659.178 | +51,9% | +10,6% |

Conferido contra o contrato simulado em `tests/test_asian_rates.cpp`: dólar, strike flutuante, commodity em reais, strike em US\$ e quanto. Com strike em US\$ e no quanto o efeito é pequeno (0,1% em 4 anos), porque os juros daqui se cancelam na razão.

## 5. Strike flutuante: o strike é a média

A call paga $\max(S(T) - A,\,0)$; a put, $\max(A - S(T),\,0)$. Serve a quem recebe ou paga pelo câmbio do dia, mas quer garantir pelo menos a média do período.

Agora há duas variáveis, $S(T)$ e $A$, e as duas andam juntas. É uma **opção de troca**. Margrabe (1978) mostra que o preço é o de Black, com o forward de uma no lugar do ativo e o da outra no lugar do strike:

$$V = P\,Q\,\big(F\,N(d_1) - B\,N(d_2)\big), \qquad d_1 = \frac{\ln(F/B)}{v} + \frac v2, \qquad d_2 = d_1 - v$$

- $F$ é o forward de $S(T)$ e $B = R + M$ é a média esperada, com o que já fixou.
- $v^2$ é a variância de $\ln(S(T)/A)$: a variância de um, mais a do outro, menos duas vezes a covariância.

$$v^2 = \sigma^2\tau_T + \ln\Big(1+\frac{Q}{B^2}\Big) - 2\ln\Big(1+\frac{C}{B}\Big), \qquad C = \sum_j p_j\,\big(e^{\sigma^2\tau_j}-1\big)$$

Aqui $Q$ é o mesmo da seção 4, e $C$ é a covariância entre $S(T)$ e a média, dividida por $F$. Médias, variâncias e covariância são exatas; a aproximação é tratar a média como lognormal.

**O que já fixou não abate o strike.** Ele entra em $B$ como uma constante. Assim a mesma fórmula vale antes, durante e depois da janela.

**Intuição: só importa a vol dentro da janela.** Antes de a média começar, uma alta do câmbio sobe $S(T)$ e $A$ juntos, e a diferença quase não muda. A variância é de cerca de $\sigma^2\,n/3$, com $n$ dias de janela, não importa quanto falte para ela começar. Veja na tabela: a opção de 21 dias que começa hoje e a que começa daqui a 11 meses custam quase o mesmo.

| Janela | Vol | Preço (bp do notional) | Erro |
|---|---|---|---|
| 21 dias, a partir de hoje | 16% | 123 | −0,05 |
| 21 dias, daqui a 11 meses | 16% | 134 | −0,06 |
| 63 dias, daqui a 9 meses | 16% | 269 | −0,3 |
| 252 dias | 16% | 694 | −2,3 |
| 252 dias | 30% | 1.013 | −8,2 |
| 21 dias, 9 já fixados | 16% | 94 | dentro do erro do Monte Carlo |

> **Para o XVA,** isso significa pouco delta de câmbio até a janela abrir. A exposição é quase só o prêmio, e o risco se concentra no fim.

## 6. Deltas e vegas

O adjunto foi escrito à mão, como no resto do motor híbrido:

- **Cada dia que falta** manda sua derivada para os forwards do começo e do fim do mês, com os pesos da interpolação.
- **Cada dia que passou** manda para o câmbio dos dois nós vizinhos.
- **A vol** do câmbio entra em três lugares: na simulação, no $v$ de Levy e no termo da ponte. A dos juros, na simulação e no $v$.

Híbrido, fita completa e bump concordam (1e-14 e 1e-9), com e sem CSA e com média em andamento.

## 7. Custo

60 trades, média de 21 dias, 2.000 cenários, deltas e vegas, 4 threads:

| | Grade mensal | Grade diária |
|---|---|---|
| NDF comum | 0,10 s | 1,2 s |
| NDF asiático | 0,35 s | 6,6 s |
| Opção comum | 0,15 s | 2,3 s |
| Opção asiática | 0,46 s | 8,5 s |

Um asiático custa de 3 a 4 vezes o produto comum. A grade diária custaria quase 20 vezes mais.

## 8. No dia a dia

`age()` grava o câmbio do dia em cada data da média que vence, então o explain continua fechando com a média em andamento. Com o arquivo de fixings, grava a PTAX do dia em vez do câmbio do fechamento, e a diferença sai numa linha própria do explain: [ptax_e_fixings.md](ptax_e_fixings.md).

```cpp
auto media = daily_average(T_fix, 21);                                        // 21 dias úteis que terminam em T_fix
auto ndf   = asian_forward_on("N1", "DI", "USDBRL", K, media, T_pay, usd);
auto call  = asian_option_on("O1", "DI", "USDBRL", K, media, T_pay, usd, true);
auto flut  = asian_floating_option_on("F1", "DI", "USDBRL", T_fix, media, T_pay, usd, true);  // max(S(T_fix) - média, 0)
```

Datas e pesos são livres: preencha `AverageFixing` direto para uma média semanal ou ponderada.

## 9. O que não cobre

- **Strike misto,** como $\max(S(T) - 1{,}02\,A,\,0)$ ou a média mais um spread. A fórmula de troca aceita um múltiplo com pouca mudança, mas ele não está no código.
- **Smile nos cenários.** O preço usa a vol do strike, mas os cenários são sorteados com uma vol só ([smile.md](smile.md)).
- **Exercício antecipado, barreira e TARF.** Aí sim há decisão ou dependência do caminho: AMC ou outro tratamento.

## Exercícios

1. Mostre que call − put = NDF, mesmo com parte da média fixada. Qual aproximação de Levy sobrevive a essa conta?
2. Uma média de 21 dias começa amanhã. Quanto cai a vol equivalente em relação à opção comum de 21 dias? (Resposta: para cerca de 60%.)
3. No último dia da janela, qual é o delta do NDF asiático em relação ao do comum? (Resposta: 1/21.)
4. No último dia da janela, qual é o delta do NDF com strike flutuante? (Resposta: 1 − 1/21.)
