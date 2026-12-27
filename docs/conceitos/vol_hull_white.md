# Vol Hull-White dentro do HJM

A pergunta era se vale trocar o HJM por Hull-White. No nosso motor não é uma troca: **Hull-White é o HJM com um formato particular de vol**. Aqui ele vira uma opção, no mesmo motor, com os mesmos deltas e vegas.

O [capítulo 9](hjm_multifator_vs_hull_white.md) compara os dois num motor pequeno, com uma curva só. Este documento leva a opção para o motor completo, com câmbio, IPCA, CSA, adjunto e cotação.

Código: `include/qf/xasset/hull_white_vol.hpp`. Testes: `tests/test_hull_white_vol.cpp`. Números: `apps/demo_hull_white.cpp`, com as curvas da B3 de 23/12/2026 e vols históricas.

## 1. A ideia em uma linha

No HJM com PCA, a vol é uma matriz: com 3 fatores × 300 tenors, 900 números. No Hull-White, cada fator é uma exponencial no tenor $\tau$:

$$\sigma_k(\tau) = \sigma_k\,e^{-a_k \tau}$$

São 2 números por fator, mais as correlações entre eles:

- $\sigma_k$: a vol da taxa curta naquele fator;
- $a_k$: a reversão à média. Quanto maior, mais rápido o choque morre ao longo da curva.

**Exemplo.** Com $\sigma = 200$ bp e $a = 0{,}5$, a forward de 1 dia tem vol de 200 bp. A de 2 anos tem $200\,e^{-1} = 74$ bp. A de 10 anos, $200\,e^{-5} = 1$ bp. É um fator de "ponta curta". Com $a = 0$, toda a curva se move junto: é o fator de nível.

O motor continua recebendo a matriz. O arquivo novo só a escreve. Por isso drift, ajuste quanto, convexidade, adjunto e vega não mudaram.

## 2. Da PCA para o Hull-White

`fit_hull_white(mercado, "DI", 3)` lê a matriz da PCA e devolve $a$, $\sigma$ e as correlações.

1. **Reversões.** Procura os $a_k$ que melhor explicam as linhas da matriz.
2. **Cargas.** Para esses $a_k$, escreve cada fator da PCA como soma de exponenciais, por mínimos quadrados.
3. **Rotação.** O fator $m$ do Hull-White é uma combinação dos fatores da PCA. Da combinação saem $\sigma_m$ e as correlações dele com os outros fatores, com o câmbio e com as outras curvas.

> **A armadilha é o passo 3.** Os fatores da PCA são independentes. Os do Hull-White **não são**. Se você só trocar a matriz e deixar as correlações como estavam, muda a correlação entre juros e dólar sem perceber. Como cada fator novo é uma combinação dos antigos, a matriz de correlação resultante é sempre válida.

O teste monta um Hull-White de 3 fatores com parâmetros conhecidos, escreve-o como PCA e ajusta de volta. Voltam os mesmos $a$, $\sigma$ e correlações, e o CVA é igual até a última casa.

**Com 1 fator o ajuste é outro.** Uma exponencial só não dá conta da matriz inteira e perderia variância. Então ele ajusta a vol **total** de cada tenor.

## 3. O ajuste, nas curvas da B3

Curva DI, vol total em bp por ano (ajuste em todos os tenors):

| Tenor | PCA | 1 fator | 2 fatores | 3 fatores |
|---|---|---|---|---|
| 3 meses | 107 | 176 | 127 | 112 |
| 1 ano | 208 | 176 | 156 | 212 |
| 2 anos | 217 | 175 | 173 | 201 |
| 5 anos | 169 | 173 | 174 | 168 |
| 10 anos | 163 | 171 | 171 | 165 |

E a correlação de cada forward com a de 10 anos:

| Tenor | PCA | 1 fator | 2 fatores | 3 fatores |
|---|---|---|---|---|
| 3 meses | 0,57 | 1,00 | 0,65 | 0,59 |
| 1 ano | 0,90 | 1,00 | 0,99 | 0,92 |
| 5 anos | 0,97 | 1,00 | 1,00 | 1,00 |

A vol do DI tem uma corcova entre 1 e 2 anos. Uma exponencial só desce, e não faz corcova. Três exponenciais correlacionadas fazem.

## 4. O que muda no XVA

CVA em R$, 20 mil cenários. Entre parênteses, a diferença para a PCA:

| Netting set | PCA | 1 fator | 2 fatores | 3 fatores |
|---|---|---|---|---|
| Pré 10 anos | 44.032 | −0% | −2% | +0% |
| Pré 10 anos, com CSA | 5.308 | +1% | −7% | −0% |
| Curva: 2 anos contra 10 anos | 34.565 | −4% | −3% | −2% |
| Curva, com CSA | 4.844 | −7% | −8% | −2% |
| USD × CDI, 5 anos | 93.988 | +0% | −1% | +0% |
| IPCA × CDI, 15 anos | 375.546 | +0% | −0% | −0% |

- **Swap direcional, USD e IPCA:** o modelo de juros quase não importa. Nos dois últimos, quem manda é o câmbio e o índice.
- **Livro de curva:** é onde aparece. E o CVA da vida toda esconde o tamanho, porque o hedge acaba em 2 anos.

## 5. O livro travado, e o cuidado com o ajuste

O livro de curva recebe pré de 2 anos e paga pré de 10 anos, com risco de nível quase zerado. A EPE dele, em mil R$:

| | 6 meses | 1 ano | 1,5 ano | 3 anos |
|---|---|---|---|---|
| PCA | 82,9 | 164,5 | 261,4 | 380,3 |
| 1 fator | 42,3 | 138,6 | 246,2 | 376,1 |
| 3 fatores, ajuste em todos os tenors | 57,5 | 143,7 | 252,5 | 379,7 |
| 3 fatores, ajuste até 10 anos | 75,1 | 158,0 | 260,0 | 385,5 |

O resultado de 3 fatores surpreende: 31% abaixo em 6 meses, com vol e correlação aparentemente boas na seção 3.

**A causa.** A matriz tem 33 anos de tenors, e o ajuste trata todos igual. Dois terços dele são gastos onde o livro não tem risco.

**Como conferir sem simular.** A vol do valor do livro hoje é $\sqrt{w^\top C\,w}$, com $w$ a sensibilidade a cada forward e $C$ a covariância do modelo. Em mil R$ por ano:

| | Só o de 2 anos | Só o de 10 anos | Os dois juntos |
|---|---|---|---|
| PCA | 908 | 977 | 340 |
| 1 fator | 920 | 1.005 | 85 |
| 3 fatores, todos os tenors | 892 | 979 | 239 |
| 3 fatores, até 10 anos | 890 | 979 | 313 |

Cada perna, sozinha, está certa em 2%. O livro travado erra 30%. **O que sobra depois do hedge é uma diferença pequena entre dois números grandes**, e nela qualquer erro de ajuste aparece ampliado.

Duas regras saem daí:

1. **Ajuste até o prazo da carteira,** não a curva inteira: `fit_hull_white(m, "DI", 3, {}, 10.0)`.
2. **Teste o modelo nos livros travados,** com a conta acima. Bater a vol de um swap não prova nada.

## 6. Vega: de 2.800 números para 14

A vega da matriz tem um número por fator, tenor e curva. Com Hull-White, a regra da cadeia a resume nos parâmetros, sem nova simulação:

```cpp
HullWhiteVega v = hull_white_vega(resultado.vcva.curve[c], parametros, h);   // dCVA/da_k, dCVA/dsigma_k
```

Na carteira acima, com 1 fator: +1 bp na vol do DI custa R$ 505 de CVA, e +0,01 na reversão reduz R$ 3.936. É um número que se explica ao trader. A vega por parâmetro deixa as correlações paradas.

**O tempo não muda.** Com deltas e vegas, 0,83 s na PCA e 0,81 s com 3 fatores. Evoluir a curva é uma parte pequena da conta (capítulo 9, §7). Se a expectativa era ganhar velocidade, a troca não ajuda.

## 7. Vale a pena no mercado brasileiro?

| | PCA | Hull-White 3 fatores |
|---|---|---|
| Parâmetros por curva | 900 | 6, mais 3 correlações |
| Vem de | histórico das curvas | histórico, ou opções de juros |
| Livro de curva | certo por construção | bom, se ajustado até o prazo certo |
| Vega | 900 números | 6 números |
| Velocidade neste motor | igual | igual |
| Estado do modelo | a curva inteira | 3 números |

- **Para swap, NDF e opção de dólar, a PCA que vocês têm já é o melhor dos dois.** Não há ganho que pague a troca.
- **Hull-White passa a valer** quando o estado pequeno faz diferença: americana ou cancelável, regressão (AMC), ou guardar o estado de todos os cenários.
- **Outro bom motivo é calibrar a opções de juros** (IDI, por exemplo). Dois números por fator se calibram a poucas opções; 900 não.
- **Como segundo modelo, vale já.** Dois modelos no mesmo motor mostram quanto do FVA depende da escolha.

**E o CIR?** Fica de fora: não cabe neste HJM. No CIR a vol depende do nível da taxa, o preço deixa de ser gaussiano e o adjunto e a convexidade mudam. Ele protege contra juro negativo, que não é a preocupação com o DI em 13%.

## 8. Como usar

```cpp
// parâmetros dados
HullWhiteVol p{{0.05}, {0.015}};                       // a = 5% ao ano, sigma = 150 bp
p.cross["USDBRL"] = {0.4};                             // correlação com o dólar; quem falta vale 0
GenericMarket m1 = with_hull_white(m, "DI", p);

// a partir da PCA, em todas as curvas, até 10 anos
std::map<std::string, HullWhiteVol> usados;
GenericMarket m2 = hull_white_market(m, 3, &usados, 10.0);
```

Uma curva com 2 fatores na PCA aceita no máximo 2 no Hull-White.

**Na cotação,** o trader escolhe "Vol de juros" ao recotar: PCA ou Hull-White de 1, 2 ou 3 fatores. O ajuste vai até o maior prazo da carteira, com mínimo de 10 anos. Pela linha de comando: `demo_quote --rates-vol hw3`.

**No dia a dia,** fixe as reversões: `fit_hull_white(m, "DI", 3, {0.025, 1.05, 2.10})`. Se $a$ for procurado todo dia, ele pula entre soluções parecidas, e o explain mostra um P&L de vol que não existe.

## 9. O que não cobre

- **Calibração a opções de juros.** Aqui o Hull-White copia a PCA. A calibração a mercado, com 1 fator, está em `calibration.hpp`, e os parâmetros podem ser passados à mão.
- **Vol que muda no tempo.** $a$ e $\sigma$ são constantes.
- **Mais de 3 fatores.**
- **Os nossos números de vol são históricos e têm 7 vértices.** Com uma matriz suave, o ajuste tende a melhorar. Meça com a conta da seção 5.

## Exercícios

1. $\sigma = 150$ bp e $a = 0{,}1$. Qual a vol da forward de 10 anos? (Resposta: $150\,e^{-1} = 55$ bp.)
2. Por que um fator só dá vol quase nula ao livro travado? (Dica: com correlação 1, zerar o risco de nível zera tudo o que é proporcional a ele.)
3. Rode `demo_hull_white data/mercado_2026-12-23.txt 20000 5`. O livro de curva melhora ou piora? Por quê? (Dica: o swap é de 10 anos.)
