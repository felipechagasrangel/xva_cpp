# MVA: o custo da margem inicial

Alguns contratos obrigam o banco a depositar uma **margem inicial** durante toda a vida do derivativo. O dinheiro fica parado numa conta separada. O **MVA** é o custo de captar esse dinheiro, somado até o vencimento e trazido a hoje.

Código: [initial_margin.hpp](../../include/qf/xasset/gmc/initial_margin.hpp). Teste: `tests/test_mva.cpp`. Sem perfil de margem, o MVA é zero e nenhum outro número muda.

> Aqui o perfil da margem **vem pronto**, de fora. O programa não o calcula. Veja os [limites](#7-o-que-ainda-não-está-aqui).

## 1. Margem de variação e margem inicial

São duas margens diferentes, e um contrato pode ter as duas.

| | Margem de variação (VM) | Margem inicial (IM) |
|---|---|---|
| Para quê | cobrir o que **já** se deve hoje | cobrir o que o valor **pode andar** entre o default e o fechamento |
| Tamanho | segue o valor da carteira | segue o risco da carteira, mesmo com valor zero |
| Quem entrega | quem está perdendo | os dois ao mesmo tempo, ou só quem entra na câmara |
| Pode ser reusada? | em geral sim | **não**: fica segregada |
| Onde está aqui | no CSA: CVA, DVA, FVA e ColVA | no MVA |

**Por que ela não entra no FVA.** O FVA mede o dinheiro que falta ou sobra para carregar o valor da carteira. A margem inicial não tem a ver com esse valor, e a recebida não pode ser usada para financiar nada. Por isso ela tem conta própria.

## 2. A fórmula

$$MVA = \sum_i P(0,t_i)\;IM(t_i)\;\big(s_b(t_i) - r(t_i)\big)\;Q_C(t_i)\,Q_B(t_i)\;\Delta t_i$$

| Símbolo | O que é | Exemplo |
|---|---|---|
| $IM(t)$ | margem que postamos na data $t$ | R$ 10 milhões |
| $s_b$ | nosso spread de captação, o mesmo do FVA | 1,2% ao ano |
| $r$ | o que a margem rende, como spread sobre a curva livre de risco | 0,2% ao ano |
| $P(0,t)$ | desconto de hoje | |
| $Q_C, Q_B$ | chance de o cliente e de nós estarmos vivos | |

Positivo é custo. Captamos pagando $s_b$ e recebemos $r$ de volta: custa a diferença. Se a margem rende o mesmo que pagamos, o MVA é zero.

**Não há simulação.** Com o perfil pronto, a margem é igual em todos os cenários. Então $E[D \cdot IM] = P(0,t) \cdot IM(t)$, que sai da curva de hoje. O MVA não tem erro de Monte Carlo nem vega.

## 3. Exemplo à mão

Margem de **R$ 10 milhões por 2 anos**. Captação de 1,2% e remuneração de 0,2%: custo de **1,0%** ao ano. Curva de 10%, intensidade de default do cliente de 2% e nossa de 1%, todas contínuas. Um período por ano.

| Período | Desconto × $Q_C$ × $Q_B$, no início | Custo |
|---|---|---|
| ano 1 | $e^{0} = 1$ | 10.000.000 × 1% × 1 × 1 = **100.000,00** |
| ano 2 | $e^{-(0{,}10+0{,}02+0{,}01)} = 0{,}878095$ | 10.000.000 × 1% × 0,878095 × 1 = **87.809,54** |
| **MVA** | | **187.809,54** |

O primeiro caso de `tests/test_mva.cpp` faz esta conta e exige o mesmo número.

## 4. Como o perfil é lido

O perfil é uma escada: **cada valor vale da sua data até a data seguinte, e o último vale até o fim da carteira**. Se a margem muda no meio de um período da grade, entra a média do período.

```text
margem
10 mi ████████
 7 mi         ████████
 3 mi                 ████████████ ...até o último vencimento
      hoje    6m      1a
```

- A primeira data é a da carteira.
- Margem que acaba antes da carteira pede uma linha com zero.
- Margem positiva depois do último vencimento é erro: o arquivo ou a carteira está incompleto.

**Em outra moeda,** o valor é convertido pelo câmbio de hoje e descontado pela curva **daquela moeda**: $X_0\,P_{USD}(0,t)\,IM(t)$. É o mesmo que converter pelo câmbio a termo e descontar na curva em reais. Com [salto do dólar no default](salto_cambio_default.md), entra também o fator $e^{-J H(t)}$ dos trades: enquanto o cliente vive, o dólar fica um pouco abaixo do termo. Com salto no default de um **terceiro**, o programa recusa.

O formato do arquivo está em [formato_da_carteira.md](../integracao/formato_da_carteira.md#margem_inicialcsv-opcional).

## 5. Sensibilidades

| A quê | Como sai |
|---|---|
| Spread de captação, crédito do cliente e nosso | do perfil, sem simular: já dentro de `ftp01`, `cr01` e `own_cr01` |
| Curva de desconto e câmbio | derivada exata, em `dmva` |
| Vol | zero |

> Essas sensibilidades supõem o **perfil parado**. Na vida real, se o dólar sobe, a margem exigida também muda, e isso não está aqui. Para o hedge do MVA, é um número incompleto.

## 6. No explain e nas telas

- **O MVA entra no total** que se deduz do MtM: $CVA - DVA + FVA + ColVA + MVA$. O [KVA](kva.md) continua fora.
- **Passou um dia:** o perfil anda junto. Se a margem de hoje é a que ontem se previa, a mudança é só theta.
- **O perfil mudou:** há uma linha própria, **Margem inicial** (`margin`), com um evento no dia. Nos arquivos da mesa ela fica em `explain_pos`. Nunca em `market`, para não virar slippage.
- **Rodadas antigas** aparecem sem MVA, e não com MVA zero. No dia em que ele entra, a variação do total inclui essa entrada, e a tela avisa.
- **Cotação:** o MVA fica fora, e a tela diz isso. Falta saber quanto de margem o trade novo pediria.
- **Aba FTP:** mostra só o FVA. O MVA também usa a curva de captação.

## 7. O que ainda não está aqui

1. **Gerar o perfil.** Pode vir de uma tabela regulatória, de um modelo de sensibilidades (SIMM) ou da câmara.
2. **Margem recebida do cliente.** Ela reduziria o CVA, porque cobre parte da perda. Hoje a IM **não** reduz o CVA.
3. **MVA de um trade novo** na cotação.
4. **Margem por cenário.** Num mercado agitado a margem sobe, e aqui ela é a mesma em todos os cenários.

**Hipótese a confirmar:** o spread de captação da margem é o mesmo do FVA. Alguns bancos usam outra curva, porque a margem pode ser entregue em títulos.

## 8. Como replicar em outro sistema

1. Guarde, por netting set, a lista `(data, margem, remuneração)` e a moeda.
2. Para cada data da grade, calcule $P(0,t)$, $Q_C$ e $Q_B$ com as curvas de hoje.
3. Some a fórmula da seção 2. Dá para fazer **fora** do Monte Carlo, em segundos.
4. Confira: margem zero dá zero; o dobro da margem dá o dobro; remuneração igual à captação dá zero; e CVA, DVA e FVA não mudam.
