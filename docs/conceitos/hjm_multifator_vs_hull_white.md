# 9. HJM multifator com PCA x Hull-White: os argumentos, medidos

O capítulo 8 implementou um HJM de **1 fator** para estudar a discretização. Este capítulo monta o modelo **como ele costuma ser na prática**:

- 3 fatores de PCA;
- uma matriz de vol forward anualizada **fatores × tenors**;
- grade mensal uniforme e a forma de Musiela;
- drift pela integral da vol.

Ao lado dele vem o **Hull-White multifator markoviano** ajustado à mesma PCA. A pergunta é quais são os argumentos, a favor de cada um, e quanto cada argumento pesa em número.

A opção Hull-White no motor completo, com câmbio, IPCA, CSA e cotação, está em [vol_hull_white.md](vol_hull_white.md).

O capítulo também cobre o que não existia no projeto:

- o **AMC** (§9);
- **CR01 e FTP01** (§8);
- **MVA** (§10);
- **GPU** (§11);
- **wrong-way risk**, com a intensidade de default simulada por CIR++ ou por um modelo gaussiano (§13).

| arquivo | o que tem |
|---|---|
| `include/qf/xasset/hjm_mf.hpp` | PCA, `HjmMusiela` (K fatores × M tenors), regras de drift, contas exatas, `HwMarkov` (J estados), exposição caminho a caminho |
| `include/qf/xasset/wwr.hpp` | intensidade de default estocástica (CIR++, gaussiana) e o CVA com wrong-way risk |
| `apps/demo_modelos.cpp` | os 7 experimentos deste capítulo |
| `tests/test_hjm_mf.cpp` | 11 testes (ctest `hjm_mf`) |
| `tests/test_wwr.cpp` | 6 testes (ctest `wwr`) |

```
build/Release/demo_modelos.exe [caminhos=20000] [caminhos do teste de custo=200]
```

Todos os números abaixo saíram de uma execução com 20 mil caminhos (100 no teste de custo e 10 mil no de WWR), numa thread. A execução inteira leva cerca de 2 minutos.

---

## 1. A pergunta certa: três eixos, não "HJM ou HW"

O Hull-White **é** um HJM: é o caso em que a vol de cada fator decai exponencialmente com o tenor. É isso que torna o modelo markoviano (§4). As escolhas reais são três, e são independentes:

| eixo | opções | o que muda |
|---|---|---|
| número de fatores | 1, 2, 3, … | a correlação entre os tenors: se as posições com hedge têm exposição |
| markoviano ou não | estado = 3 números, ou estado = 300 forwards | custo, RAM, fórmula fechada no futuro, AMC, data fora da grade |
| origem da vol | PCA histórica (medida real), ou opções (neutra ao risco) | se o CVA é preço de mercado, se há vega para fazer hedge |

O modelo do §2 é 3 fatores, não markoviano e com vol histórica. "Usar Hull-White" costuma querer dizer 1 fator, markoviano e vol implícita, mas os eixos se combinam de outras formas. O ponto de equilíbrio que os números abaixo sugerem é o **HW 3F markoviano**.

---

## 2. O modelo com PCA, aqui

### 2.1 Musiela com a grade uniforme

O estado é a curva indexada por **tenor**: `g_i[τ] = f(t_i, t_i + τh)`, com τ = 0..M−1. Num passo, a forward de tenor τ+1 vira a de tenor τ:

```
g_{i+1}[τ] = g_i[τ+1] + μ[τ+1]·h + √h · Σ_k S[k][τ+1]·Z_k
ln B(t_{i+1}) = ln B(t_i) + h · g_i[0]          (conta DI na grade)
```

Com o passo igual ao espaçamento dos tenors, o termo de Musiela (∂f/∂τ) é **um deslocamento do vetor**, sem interpolação e sem erro. É o mesmo modelo do capítulo 8, que indexa por vencimento (`f[j] = g[j − i]`). O teste "Musiela = HJM 1F" confere os dois caminho a caminho, com diferença de 4·10⁻¹⁶.

**O último tenor.** Ao deslocar, a posição M−1 fica sem valor novo. O código mantém o valor antigo (extrapolação flat). Depois de i passos, só os tenors τ < M − i vêm da curva de hoje, e um trade de vencimento T ≤ horizonte nunca lê além disso. Se o tenor máximo de vocês for **menor** que o prazo restante do trade mais longo, a extrapolação entra no preço: confira isso.

**Quando o passo não é igual ao espaçamento** (MPOR de 10 dias úteis com tenors mensais, por exemplo), o deslocamento deixa de ser exato e entra uma interpolação. Isso é o §4 do capítulo 8.

### 2.2 O drift: qual "integral da vol" é a exata

A condição de não arbitragem contínua é `μ(τ) = Σ_k σ_k(τ) ∫₀^τ σ_k(u) du`. Na grade existem várias formas razoáveis de discretizar a integral, e **só uma** deixa `E[P(t,T)/B(t)] = P(0,T)` exato:

| regra (`DriftRule`) | a integral usada para a forward de tenor d | viés |
|---|---|---|
| `Discrete` | `h·(Σ_{l=1}^{d−1} S_l + S_d/2)` | **zero** |
| `IntegralStart` | `h·Σ_{l=0}^{d−1} S_l` (até o início da célula) | O(h) |
| `IntegralMid` | `h·(Σ_{l=0}^{d−1} S_l + S_d/2)` (até o meio) | O(h) |
| `IntegralEnd` | `h·Σ_{l=0}^{d} S_l` (até o fim) | O(h) |

A regra exata difere das ingênuas em dois detalhes:
1. **A célula do tenor 0 não entra.** A taxa do próximo mês já é conhecida em t e não difunde mais.
2. **A célula da própria forward entra pela metade.**

Com vários fatores, a regra é a de 1 fator aplicada a cada fator e somada. Vem de `½ h [(Σ_{l≤d} S_kl)² − (Σ_{l<d} S_kl)²]`, a versão discreta do quadrado da integral.

### 2.3 Vol forward anualizada: três convenções que precisam bater

1. **Base do ano.** O passo usa `σ·√h·Z`. Se a vol foi anualizada em 252 dias úteis, h precisa estar na mesma base (21/252 por mês, não 1/12), e a integral do drift também.
2. **Tipo de taxa.** A fórmula do drift vale para a forward **instantânea com capitalização contínua**. Simular a taxa DI exponencial 252 com esse drift deixa um erro de convexidade.
3. **Vol normal.** O modelo gaussiano supõe vol em unidade de taxa (bp/ano^½). Com vol proporcional à taxa, o drift depende do caminho e as contas exatas deste capítulo deixam de valer.

---

## 3. A PCA (dados do capítulo 5)

`pca_forward_vols` faz a PCA a partir do CSV do projeto:

- **Dados:** as 60 variações mensais das forwards de DI (nov/2021 a nov/2026), a tenor fixo.
- **Forwards:** as forwards *flat-forward* entre os 7 vértices (a interpolação padrão do DI).
- **Covariância:** anualizada, dividindo cada variação por √Δt.
- **Matriz de vol:** a carga do fator k no tenor d é `√λ_k · v_k(célula de d)`.

```
  variancia explicada: 80.3% 8.6% 6.3% 2.0% 1.4% 1.0% 0.5%

  vol forward anualizada (bp/ano^0.5)      3m      1y      2y      5y     10y     20y
  fator 1 (nivel)                          81     233     201     161     161     161
  fator 2 (inclinacao)                     79       5     -48     -12     -12     -12
  fator 3 (curvatura)                      11     -40       6      26      26      26
  total (3F)                              114     237     207     164     164     164
```

Os três primeiros fatores explicam 95%. O nível sozinho explica 80%, e esse número vai explicar quase todos os resultados do §6.

**Limitações desta PCA:**
- São **7 vértices**, então a vol é em degraus: tudo entre 5y e 10y está na mesma célula, e por isso a correlação 5y × 10y sai 1.
- Além de 10y a vol é estendida flat.
- Uma matriz de 300 tenors vinda de uma curva suave tem formas mais suaves. Ela se ajusta melhor por exponenciais (§4) e mostra mais descorrelação no trecho longo.

Correlação instantânea entre forwards:

```
                     dados(7F)  HJM 3F   HW 3F    1 fator
    3m x 10y           0.600    0.665    0.670    1.000
    1y x 10y           0.888    0.941    0.920    1.000
    2y x 10y           0.918    0.979    0.974    1.000
```

A descorrelação está quase toda na **parte curta**: até 1y contra o resto.

---

## 4. A ponte: o Hull-White multifator é um HJM com vol exponencial

Se cada linha da matriz for uma combinação de exponenciais no tenor,

```
S[k][d] = Σ_m c[k][m] · q_m^d,     q_m = e^{−b_m h}     (b_m = reversão à média),
```

a parte aleatória de toda a curva depende só de J números. Escrevendo a forward de vencimento j em t_i:

```
f(t_i, t_j) = f0_j + h·(Mc[j] − Mc[j−i]) + Σ_m q_m^{j−i} · y_m(i)
y_m(i+1)    = q_m · ( y_m(i) + √h · Σ_k c[k][m]·Z_k )
```

- `Mc` é o drift acumulado, que depende só do tenor e é pré-calculado.
- O título e o numerário saem em **O(J)**: as somas de forwards viram séries geométricas e somas acumuladas pré-calculadas.

Essa é a classe `HwMarkov`, e ela é **o mesmo modelo discreto** do `HjmMusiela`. O teste "Hull-White 3F markoviano = HJM com a mesma vol" confere 200 passos com os mesmos `Z`. Títulos, numerário e somas acumuladas coincidem com diferença máxima de 6·10⁻¹⁵, usando 3 números de estado em vez de 300.

**O ajuste.** `fit_exp_vols_search` procura as reversões b_m numa grade, com o primeiro b podendo ser 0, e ajusta os c por mínimos quadrados, linha a linha:

```
  HW 3F: reversoes b = 0.00, 0.89, 2.71   erro relativo na matriz de vol = 12.9%
  HW 1F (na vol total): b = 0.00, sigma = 169 bp   erro relativo = 10.7%
```

- **b = 0 é um fator de nível puro** (Ho-Lee). Nesta PCA o HW 1F ótimo é um Ho-Lee: a vol total tem uma corcova em 1y que nenhuma exponencial decrescente reproduz.
- **O erro de 13% vem dos degraus dos 7 vértices.** Com 300 tenors suaves ele cai.
- **Reversões quase iguais são recusadas** (razão mínima de 2,5). Exponenciais parecidas dão cargas enormes de sinais opostos, sem ganho real de ajuste.

**O que se ganha com o estado markoviano** (o resto do capítulo mede):
- custo de simulação O(J) em vez de O(M);
- RAM 100 vezes menor, se o estado for guardado;
- fórmula fechada para títulos e opções em datas futuras;
- AMC num estado de dimensão 3 (§9);
- datas fora da grade (MPOR) com transição exata, no modelo contínuo.

---

## 5. Resultado 1: a regra do drift (conta exata, sem Monte Carlo)

Viés `E[1/B(T)]/P(0,T) − 1`, em bp, com os 3 fatores da PCA e passo mensal:

```
                                           5y      10y      20y      25y
  discreto (exato)                       0.00    -0.00     0.00     0.00
  integral ate o inicio da celula        1.40     4.97    17.06    25.42
  integral ate o meio da celula         -0.58    -2.25    -9.00   -13.99
  integral ate o fim da celula          -2.56    -9.46   -34.99   -53.26
```

- **O viés cresce com o prazo**, aproximadamente com o quadrado: é um erro O(h) por passo, acumulado.
- **Mesmo a regra "do meio", a mais natural, erra 14 bp em 25 anos.** É do tamanho do erro-padrão do Monte Carlo com 20 mil caminhos, então nenhum teste por MC detecta.
- **O teste de aceite para o sistema de vocês** é rodar `hjm_level_bias_exact` com a matriz 3×300 de vocês e a regra que o código usa. Se der diferente de zero, a correção é trocar a soma pela regra `Discrete`.

---

## 6. Resultado 2: descorrelação. Quando o HW 1F erra, e quanto

Os mesmos 20 mil caminhos (os mesmos números aleatórios) em cinco modelos, e três netting sets. O CVA usa λ = 2% e LGD = 60%.

- **NS1:** recebe pré 5y bullet, 10 MM.
- **NS2:** recebe pré 10y com cupons semestrais 10 MM e paga pré 10y bullet 5,8 MM, com DV01 casado **hoje**.
- **NS3:** recebe pré 1y 50 MM e paga pré 10y 5 MM. O DV01 casa enquanto o 1y existe; depois sobra o 10y.

```
  CVA (BRL), razao contra o HJM 3F           NS1            NS2            NS3       NS3 ate 1y
  HJM 3F (PCA)                         21091 (100%)   35652 (100%)   55498 (100%)     1657 (100%)
  HJM 7F (PCA completa)                21481 (102%)   35751 (100%)   55552 (100%)     1700 (103%)
  HJM 1F (mesmas vols, corr 1)         23034 (109%)   38161 (107%)   58293 (105%)     1161 ( 70%)
  HW 1F markoviano (b = 0: Ho-Lee)     20067 ( 95%)   35361 ( 99%)   54236 ( 98%)      826 ( 50%)
  HW 3F markoviano (ajuste da PCA)     20735 ( 98%)   35469 ( 99%)   55105 ( 99%)     1497 ( 90%)

  EPE* do NS3 (mil BRL)          3m      6m     11m      2y      5y      8y
  HJM 3F                        96.6   155.7   241.6   435.5   587.0   626.2
  HJM 1F (mesmas vols)          48.9   103.3   204.4   458.3   621.8   668.0
  HW 1F (Ho-Lee)                27.8    69.5   163.8   434.4   581.7   619.2
  HW 3F markoviano              78.8   138.7   233.2   434.0   584.6   622.9
```

O que os números dizem:

1. **Três fatores bastam.** Com os 7 fatores da PCA o CVA muda menos de 3%.
2. **Enquanto existe hedge, o 1F subestima muito.** No primeiro ano do NS3, a EPE do HW 1F é **50% a 70% menor** e o CVA desse trecho é **metade**. É o argumento correto contra o 1F: um livro com hedge parece mais protegido do que está.
3. **No CVA da vida inteira, o efeito quase some** nestes exemplos (±2% a 9%), por duas razões:
   - o nível explica 80% da variância;
   - **hedges estáticos se desfazem**. No NS3 o 1y vence. No NS2 o bullet acumula CDI e o swap com cupons amortiza, e depois de 2 anos sobra risco de nível nos dois casos.
4. **Com um só swap, a calibração pesa tanto quanto o número de fatores.** O "1F com as mesmas vols" **superestima** o NS1 em 9%: com correlação 1, as variâncias das forwards se somam sem diversificação. O HW 1F subestima em 5%, por causa do erro do ajuste exponencial. Os dois são 1 fator e erram em direções opostas.
5. **O HW 3F markoviano fica entre −1% e −10% do HJM 3F**, inclusive no trecho com hedge. Essa diferença é o erro do ajuste por exponenciais (13% na matriz, por causa dos degraus). Com a matriz suave de vocês a diferença tende a cair, e isso se mede.

**Como levar para o trabalho:** rodar, para cada netting set da carteira real, o CVA com 3 fatores e com o primeiro fator apenas. A diferença por netting set é o "custo" do 1F, e ela se concentra nos livros com hedge de curva. Na média da carteira, pelos números acima, é pequena.

---

## 7. Resultado 3: custo. Onde está o tempo, e a RAM

Carteira de 100 swaps pré com cupons semestrais contra DI, de 1 a 25 anos: 2.600 fluxos e 273 mil títulos precificados por caminho. São 300 datas mensais, 3 fatores e uma thread.

```
  segundos por 1000 caminhos                 simulacao precificacao  total  % precif.
  HJM 3F, titulo somando forwards               0.28     21.68     21.96      99%
  HJM 3F, somas acumuladas por data             0.31      3.36      3.68      91%
  HW 3F markoviano (formula fechada)            0.04      3.65      3.69      99%
```

**A precificação é 91% a 99% do tempo** (a sua pergunta 3). Simular a curva inteira com 3 fatores custa 0,3 s por mil caminhos, enquanto precificar a carteira custa de 3,4 s a 21,7 s.

Três conclusões:
- **Trocar HJM por HW não resolve o gargalo de CPU.** A simulação fica 8 vezes mais barata, mas ela já era menos de 10% do tempo.
- **O que resolve é a forma de precificar.** "Título = soma das forwards de t até T", repetida para cada fluxo, é O(M) por título. Calcular as somas acumuladas **uma vez por data e caminho** deixa cada título em O(1). A mesma carteira fica **6 vezes mais rápida**, com o mesmo resultado (diferença de 10⁻¹³ BRL). Interpolar a curva para cada fluxo, recalcular fatores de desconto já calculados ou percorrer objetos de trade dentro do laço de caminhos são versões do mesmo problema.
- **O que sobra é `exp` por fluxo.** Daí em diante, ganha-se vetorizando sobre caminhos (o mesmo fluxo em vários caminhos de uma vez) e compilando os trades numa tabela de fluxos (data, valor, curva) antes da simulação.

**RAM, se o cubo for guardado** (5.000 caminhos × 300 datas, 1 curva):

```
    curva HJM inteira (300 forwards)             3.60 GB
    estado do HW 3F (3 numeros)                  0.036 GB
    MtM por trade (1000 trades)                 12.00 GB
    exposicao do netting set (para o PFE)        0.012 GB
    caminho a caminho (por thread)                 7.2 KB
```

O laço do CSA (threshold, MTA, saldo, MPOR) anda no tempo **dentro de um caminho**, então ele não precisa do cubo. O que realmente precisa de todos os caminhos ao mesmo tempo:
- o **quantil do PFE**, que precisa só da exposição do netting set (12 MB);
- a **regressão do AMC** (§9), que precisa dos regressores, ou seja, do estado. É aí que 3 números em vez de 300 fazem diferença.

**A conta das máquinas.** Num motor que guarda tudo, a RAM vem de guardar a curva e o MtM por trade, e o calculo caminho a caminho elimina as duas. O tempo vem da precificação multiplicada pelo número de rodadas:
- se as sensibilidades são por bump, cada uma é uma rodada inteira;
- com 300 tenors × várias curvas, são centenas de rodadas.

O §8 mostra a ordem de grandeza.

---

## 8. Sensibilidades: o que precisa de AAD e o que não precisa (pergunta 1)

### 8.1 CR01 e FTP01 não precisam de AAD nem de nova simulação

Sem wrong-way risk, a curva de crédito e a curva de funding entram **depois** da simulação, na integração do perfil:

```
CVA = LGD Σ_i EPE*(t_i) · [Q_C(t_i) − Q_C(t_{i+1})]
FVA = Σ_i [EPE*(t_i)·s_b(t_i) − ENE*(t_i)·s_l(t_i)] · Q(t_i) · Δt
```

O perfil (EPE* e ENE* por data, 300 números cada) é calculado uma vez. Cada sensibilidade é só a integração refeita com a curva movida:

```
      faixa      0-1y     1-3y     3-5y    5-10y     10y+
      CR01       -5.1      2.4     37.3    221.6      0.0      (dCVA por +1 bp de spread na faixa)
      FTP01      -0.9     -7.2     -4.0      4.1      0.0      (dFVA por +1 bp de funding na faixa)
      as 10 sensibilidades: 37 microssegundos, contra 3 s de UM perfil
```

O CR01 da faixa 0–1y é negativo porque mais default cedo diminui a sobrevivência até as datas em que a exposição é grande.

Esse atalho deixa de valer em três casos:
- **Wrong-way risk:** a intensidade de default passa a depender do cenário e a sua **dinâmica** (vol, correlação) entra na simulação. A curva de mercado, porém, continua fora dela se a intensidade for "processo + deslocamento determinístico": o CR01 segue sendo uma reintegração (§13.2).
- **FVA por desconto na taxa de funding:** se o FVA é calculado descontando os fluxos na curva FTP, e não pela integral acima, a FTP entra na precificação e o FTP01 volta a exigir AAD ou bump.
- **CDS cotados em spread:** passar de "bump no spread cotado" para "bump no hazard" exige a jacobiana do bootstrap. É uma conta pequena e não exige resimular.

### 8.2 As sensibilidades de mercado precisam

Delta DI por tenor, vegas, câmbio e correlações mudam os cenários. No gerador HW do projeto (DI x Pré 5y, 20 mil caminhos, 39 entradas):

```
      so o preco                   0.11 s
      AAD (todas)                  0.47 s   (4.1 x o preco)
      bump central (todas)         8.94 s   (79 x o preco = 2 x 39 + 1 rodadas)
      max diferenca relativa AAD x bump: 2.6e-07
```

- **O AAD custa um múltiplo fixo do preço**, de 3 a 5 vezes, independente do número de entradas. O bump custa 2 rodadas por entrada.
- Com um delta por tenor (300) e vegas por fator e tenor (900), o bump passa de mil rodadas. Se um cluster faz isso toda noite, o AAD é a maior alavanca, maior que a troca de modelo.
- **Ressalvas** (capítulo 02):
  - o MTA e a regra de chamada de margem criam **saltos**, e o AAD caminho a caminho erra nesses pontos, então é preciso suavizar;
  - a fita de um HJM de 300 forwards por 300 passos é grande por caminho. Com a **marca** (um caminho por vez), a memória fica constante; num modelo markoviano a fita é muito menor.
- **Atalho sem AAD:** delta "por estado" num modelo markoviano. Os 300 deltas por tenor podem ser projetados nos 3 fatores, e o bump fica em 3 a 6 rodadas. É uma aproximação: perde o que não está no espaço dos fatores.

---

## 9. AMC (Monte Carlo americano / regressão): o que é e quando entra no XVA

Os capítulos anteriores não usavam AMC porque todos os produtos do projeto são lineares (swaps): o MtM num cenário futuro sai dos títulos da curva simulada. O AMC entra quando **não existe essa fórmula**.

### 9.1 O problema que ele resolve

A exposição precisa de `V(t, cenário)`, o valor do trade em cada data e caminho. Para uma swaption bermudana, um callable, um produto dependente do caminho ou uma opção num modelo não markoviano, o valor em t é uma esperança condicional:

```
V(t_i, ω) = E[ fluxos descontados de t_i em diante | o que se sabe em t_i no caminho ω ]
```

A forma direta é um Monte Carlo dentro de cada nó (*nested MC*): 5.000 caminhos × 300 datas × 1.000 subcaminhos. É inviável.

### 9.2 A ideia (Longstaff-Schwartz aplicada à exposição)

A esperança condicional é uma função do **estado** em t_i. Ela pode ser aproximada por uma regressão **entre caminhos**:

1. Simular N caminhos completos (por exemplo 5 mil).
2. Para cada data t_i, de trás para a frente:
   - **Y** = os fluxos descontados que o trade **realmente pagou** de t_i em diante, em cada caminho. Com exercício antecipado, usa-se a decisão ótima já calculada nas datas seguintes.
   - **X** = funções-base do estado em t_i (por exemplo polinômios de grau 2 nos 3 estados do HW: 10 funções).
   - β = mínimos quadrados de Y em X.
3. `V̂(t_i, ω) = β·X(ω)`. Com exercício, exerce-se se o intrínseco for maior que `V̂`.
4. A exposição usa `V̂`: `max(V̂ − C, 0)`.

### 9.3 Os cuidados

- **Duas passadas.** Estimar β em um conjunto de caminhos e calcular a exposição em **outro**. Na mesma amostra, a regressão "vê o futuro" e a exposição sai viesada para cima.
- **Regredir V, não max(V, 0).** O max entra depois. Regredir a exposição já truncada distorce o resultado.
- **Com CSA**, é preciso `V̂` também em t − MPOR, com a mesma regressão aplicada no estado daquela data.
- **A escolha dos regressores é o modelo.** Esse é um argumento forte para o markoviano:
  - no HW 3F, o estado tem 3 números, os regressores são naturais e a regressão é estável;
  - no HJM não markoviano, o estado é a curva inteira (300 forwards) mais o caminho. É preciso escolher alguns resumos (os escores dos 3 fatores na curva simulada, a taxa swap e a anuidade do restante do trade), e o erro da regressão passa a ser um erro de modelo difícil de controlar.
- **RAM.** A regressão precisa, em cada data, dos regressores de **todos** os caminhos. Com 3 estados isso é 36 MB; com a curva inteira, 3,6 GB por curva (§7).
- **AAD através do AMC.** Na prática, os coeficientes β são tratados como constantes na passada reversa. Para a decisão de exercício o erro dessa simplificação é de segunda ordem, porque a fronteira de exercício é ótima. Para a exposição regredida ele é de primeira ordem e precisa de mais cuidado. É um tema de literatura própria (AAD para AMC).

### 9.4 Onde mais o AMC aparece

- **MVA (§10):** regredir a variância condicional da variação do MtM no MPOR para estimar a IM futura.
- **Sensibilidades futuras:** delta por cenário e data para a SIMM, se não houver fórmula.
- **Para a carteira deste projeto** (swaps pré, DI x IPCA, DI x dólar), **não precisa**. Se a sua carteira tiver opcionalidade, a pergunta "qual é o estado?" decide boa parte da escolha de modelo.

---

## 10. MVA (pergunta 2)

O MVA é o custo de financiar a **margem inicial (IM)** que nós depositamos durante a vida do netting set:

```
MVA = Σ_i E*[ IM(t_i) ] · ( s_b(t_i) − r_IM(t_i) ) · Q_C(t_i) · Q_B(t_i) · Δt
```

- `s_b` é o spread de captação. `r_IM` é a remuneração da IM depositada; com segregação, costuma ser zero ou perto do CDI.
- A IM **recebida** também reduz o CVA: ela entra como colateral adicional na exposição, `E = V − VM − IM_recebida`.

A parte difícil é `IM(t, ω)`: a margem que seria exigida em cada cenário futuro. Pela SIMM ela é uma função das **sensibilidades do netting set naquele cenário**: o delta por bucket de tenor (12 vértices), a vega, e assim por diante. As opções, da mais simples para a mais cara:

| abordagem | como | custo | quando serve |
|---|---|---|---|
| proxy determinística | `IM(t) ≈ IM(0) × (risco remanescente em t / risco hoje)` | nenhum | primeira estimativa, carteira linear |
| deltas analíticos | num modelo gaussiano, o delta de um fluxo fixo a uma taxa zero é `−τ·P`; agregar nos buckets da SIMM em cada caminho e data | precificação × ~2 | carteira linear (swaps): é o caso de vocês |
| AAD por data | o adjunto da função de precificação em cada caminho e data dá todos os deltas futuros | precificação × 3–5 | produtos com fórmula, deltas não triviais |
| AMC | regredir a variância condicional de `ΔV` no MPOR no estado, e usar `IM ≈ 2,33·σ_cond` (ou a SIMM sobre deltas regredidos) | regressão por data | produtos sem fórmula |

**No código deste projeto** está a parte que não depende do cenário: com um perfil `IM(t)` informado, o MVA sai das curvas de hoje ([mva.md](mva.md)). Para a margem por cenário, ele entraria no mesmo laço em que o CSA já é calculado:
- calcular `IM(t, ω)` junto com o MtM;
- acumular `E[D·IM]` por data;
- integrar com a curva de funding, como o FVA.

O **MVA01** (a sensibilidade ao spread de funding) sai do perfil, sem nova simulação, exatamente como o FTP01 do §8.1.

O detalhe que pesa no custo: a IM por SIMM precisa de **deltas em cada cenário**. É precificação adicional, e a precificação já é o gargalo (§7). Isso reforça a ordem de prioridades do §12.

---

## 11. GPU (pergunta 4)

**Para gerar os caminhos: dá, mas sozinho rende pouco.** A simulação foi 1% a 9% do tempo (§7). Levar só ela para a GPU ganha no máximo esses 9% e cria um custo novo: o cubo precisa voltar para a CPU pelo barramento PCIe, e são gigabytes por lote (3,6 GB para 5.000 caminhos de uma curva). Isso custa o mesmo que a própria simulação.

**A GPU compensa quando o caminho inteiro roda nela:** simulação, precificação, colateral e acumulação, um caminho por thread, sem cubo. A condição é que os trades estejam **compilados em tabelas de fluxos** (data, valor, curva, tipo). Uma biblioteca de precificação orientada a objetos, com calendários e convenções resolvidos dentro do laço, não vai para a GPU. A mesma tabela de fluxos já acelera a CPU, então esse é o primeiro passo dos dois jeitos.

**E o AAD:**
- **O AAD com fita** (o deste projeto, por sobrecarga de operadores) **não vai bem para a GPU.** Cada thread precisaria de uma fita própria em memória, e são milhares de threads.
- **As alternativas que funcionam:**
  - escrever o **adjunto à mão**: para esta estrutura (passo linear do modelo e `Σ a·P` no payoff) ele é curto e rápido;
  - **transformação de código-fonte** (ferramentas que geram o adjunto na compilação).
- **O ponto fraco do HJM aqui:** num modelo markoviano o adjunto por caminho carrega 3 estados por passo; no HJM, 300 forwards.
- **Reprodutibilidade:** um gerador de números aleatórios baseado em contador dá os mesmos números na CPU e na GPU, e permite conferir uma contra a outra. O `PathRng` deste projeto já é por caminho e sem estado compartilhado.
- **Precisão:** placas de consumo têm dupla precisão de 1/32 a 1/64 da simples; as de datacenter têm dupla precisão completa. O AAD não subtrai valores próximos como o bump, então tolera precisão simples melhor, mas somas de milhões de caminhos precisam de acumulação em dupla.

**Resumo:** a GPU não prejudica o AAD, mas exige outra implementação de AAD e uma precificação em tabela. Ela vale a pena **depois** das alavancas baratas do §12, não antes.

---

## 12. Os argumentos, com os números

| argumento | número medido aqui | pesa para |
|---|---|---|
| descorrelação em livros com hedge | 1F: −30% a −50% de CVA enquanto o hedge existe; HW 3F: −10% | **3 fatores** (HJM 3F ou HW 3F) |
| descorrelação no CVA da vida inteira | ±2% a 9% nos exemplos (nível = 80% da variância) | empate; depende do livro: meça por netting set |
| fatores além de 3 | 7F muda menos de 3% | 3 bastam |
| viés do drift "integral da vol" | +25 / −14 / −53 bp em 25y, conforme a regra | usar a regra discreta (qualquer modelo) |
| custo da simulação | HJM 0,3 s × HW 0,04 s por mil caminhos | HW, mas a simulação é menos de 10% do total |
| custo da precificação | 91% a 99% do tempo; somas acumuladas: 6× | **a forma de precificar**, não o modelo |
| RAM com cubo | curva 3,6 GB × estado 0,036 GB × caminho a caminho 7 KB | **calcular caminho a caminho** (qualquer modelo); HW se precisar guardar estado |
| sensibilidades de mercado | AAD 4× o preço; bump 2 rodadas por entrada | **AAD** (qualquer modelo; mais simples no markoviano) |
| CR01, FTP01, MVA01 | microssegundos, sem nova simulação | nada a mudar |
| AMC, opções no netting set, MVA por regressão | estado de 3 × 300 dimensões | **markoviano** |
| MPOR fora da grade | exato no HW contínuo; interpolação no Musiela | markoviano |
| PFE na medida real | PCA histórica é natural | HJM histórico (ou HW ajustado à PCA, como aqui) |
| wrong-way risk (intensidade CIR++ ou gaussiana) | ρ = ±0,8: CVA de −35% a +37%; depende tanto da vol do crédito quanto de ρ | indiferente ao modelo de juros; mais barato no markoviano (estado pequeno) |

**A leitura dos números:**
1. **O argumento contra o HW 1F é real, mas localizado.** Ele aparece nos livros com hedge de curva e no prazo em que o hedge existe. O HW **3F** markoviano ajustado à PCA fica perto do HJM 3F. A troca "HJM 3F → HW 3F" custa pouca precisão; a troca "→ HW 1F" pode custar muito em alguns netting sets.
2. **O gargalo de CPU e de RAM vem da arquitetura, não do modelo.** Em ordem de retorno sobre esforço:
   - (a) calcular caminho a caminho, sem guardar a curva nem o MtM por trade;
   - (b) precificar com somas acumuladas por data e fluxos em tabela;
   - (c) AAD para as sensibilidades de mercado;
   - (d) GPU, por último.
   Nenhum desses passos exige trocar o modelo.
3. **O modelo markoviano compensa no que vem depois:** AMC, opções, MVA por regressão, MPOR exato, adjunto pequeno e GPU. Se a carteira tiver opcionalidade, ou se o MVA estiver no horizonte, esse é o argumento decisivo.
4. **Independente do modelo:** confira a regra do drift com a conta exata (§5).

---

## 13. Wrong-way risk: intensidade de default no Monte Carlo

Até aqui a curva de crédito era determinística: o default é independente da exposição. O capítulo 6, §5.6, lista os casos em que isso falha. Esta seção põe a **intensidade de default dentro da simulação**, correlacionada com os juros.

| arquivo | o que tem |
|---|---|
| `include/qf/xasset/wwr.hpp` | intensidade CIR++ ou gaussiana, calibração à curva de mercado, CVA com WWR, EPE condicional |
| `tests/test_wwr.cpp` | 6 testes (ctest `wwr`) |
| `demo_modelos`, seção 7 | os números abaixo (10 mil caminhos) |

### 13.1 O modelo

```
λ(t) = y(t) + ψ(t)

CIR++      dy = κ(θ − y)dt + σ √y dW      positivo; vol relativa ≈ σ/√y
Gaussiana  dy = −κ y dt + σ dW, y(0) = 0   pode ficar negativo; calibração exata na grade

dW = ρ dW_nível + √(1 − ρ²) dW_⊥
```

- **ψ(t) é determinístico e reproduz a curva de crédito de mercado.** Ele é escolhido para que `E[exp(−∫λ)] = Q(t)`, ou seja, `∫ψ = −ln Q(t) + ln E[exp(−∫y)]`. Para o CIR, o segundo termo é a fórmula fechada do título CIR. Para a gaussiana, é metade da variância do esquema discreto, calculada por recorrência e exata na grade. É a construção CIR++ (Brigo e Alfonsi).
- **A correlação é com o fator de nível dos juros** (o primeiro da PCA). ρ > 0 significa que o crédito piora quando o DI sobe, o caso típico de estresse no Brasil.
- **Subpassos.** O passo mensal da intensidade é dividido em 4 subpassos. O choque mensal do fator de juros é a soma dos choques dos subpassos, normalizada, então continua N(0,1) e a correlação vale em cada subpasso.

**O CVA com WWR não sorteia o tempo de default.** Ele usa a sobrevivência do caminho, `S(t) = exp(−∫₀ᵗλ)`:

```
CVA = LGD Σ_i E[ D(t_i) V⁺(t_i) · (S(t_i) − S(t_{i+1})) ]
```

O estimador é suave, sem indicadoras de default, e por isso funciona com AAD. Com ρ = 0 ele volta ao CVA de sempre, `EPE*·ΔQ`.

### 13.2 O CR01 continua sem nova simulação

Como `S(t) = e^{−∫y} · e^{−∫ψ}` e ψ depende só da curva de mercado, basta acumular duas médias por data:

```
A_i = E[D V⁺(t_i) e^{−∫₀^{t_i} y}]      B_i = E[D V⁺(t_i) e^{−∫₀^{t_{i+1}} y}]
CVA = LGD Σ_i [ Q_i e^{−c_i} A_i − Q_{i+1} e^{−c_{i+1}} B_i ],   c_i = ln E[e^{−∫₀^{t_i} y}]
```

O CVA sai para **qualquer** curva de mercado Q a partir do mesmo perfil, e o CR01 continua sendo uma reintegração em microssegundos. O que exige nova simulação (ou AAD) são os parâmetros da **dinâmica** do crédito: σ, κ e ρ.

Isso corrige a ressalva do §8.1: com WWR na forma "intensidade = processo + deslocamento determinístico", o crédito entra na simulação, mas a curva de mercado não.

### 13.3 Resultados

Hazard de mercado de 2% (flat), LGD de 60%, swaps pré 5y de 10 MM, HJM 3F.

- CIR++: κ = 0,5, θ = y₀ = 1,5%, σ = 0,08 (vol relativa de ~65%).
- Gaussiana: a mesma vol absoluta no início.

```
  CVA com WWR / CVA independente     rho:    -0.8    -0.4     0.0     0.4     0.8
  CIR++      recebe pre                   1.374   1.174   0.998   0.845   0.713
  CIR++      paga pre                     0.735   0.857   0.995   1.148   1.317
  gaussiana  recebe pre                   1.342   1.170   0.997   0.822   0.646
  gaussiana  paga pre                     0.689   0.841   0.993   1.146   1.298
```

- **A direção depende do lado do trade.** Quem recebe pré tem exposição quando o DI cai, então o WWR aparece com ρ < 0. Para quem paga pré é o contrário. Com |ρ| = 0,8 o efeito é de **+30% a +37%** de CVA, e o right-way risk reduz de 27% a 35%.
- **O CIR e a gaussiana dão quase o mesmo WWR** com a mesma vol inicial. A gaussiana dá mais right-way porque a intensidade pode ficar negativa, coisa que o CIR impede.
- **A vol do crédito pesa tanto quanto ρ**:

```
    sigma do CIR   vol relativa   CVA WWR / indep      (recebe pre, rho = -0.8)
          0.04           33%            1.182
          0.08           65%            1.374
          0.12           98%            1.563
```

- **A exposição condicional ao default** mostra o mecanismo: quando a contraparte quebra, a exposição é de 30% a 50% maior que na média.

```
  EPE* (mil BRL)                    6m       1y       2y       4y
    incondicional                  231.1    313.9    403.2    456.8
    dado o default no mes          307.1    449.6    592.5    600.1
```

### 13.4 Limites do modelo de intensidade, e alternativas

- **Intensidade difusiva gera WWR moderado.** Mesmo com ρ = −0,8 e 98% de vol relativa, o CVA sobe cerca de 55%. Isso é suficiente para o caso "juros × crédito corporativo", mas não para o WWR forte, em que o default **causa** o movimento de mercado (por exemplo, o default de um banco brasileiro junto de um salto do câmbio).
- **Alternativas mais fortes:**
  - **salto no default:** o fator de mercado salta no instante do default. Usado em câmbio e para contrapartes soberanas;
  - **cópula** entre o tempo de default e a exposição;
  - a abordagem **"hazard função da exposição"** (Hull e White): `λ(t) = exp(a(t) + b·V(t))`, com b escolhido por julgamento ou por estresse.
- **Calibrar ρ e σ é o problema real.** Opções de CDS são ilíquidas e, no Brasil, praticamente inexistentes. Na prática:
  - σ vem da vol histórica do spread (ou de um proxy setorial);
  - ρ vem da correlação histórica entre o spread e o fator de nível, ou é escolhido em estresse.

  Por isso muitas casas reportam o CVA sem WWR e um **WWR de estresse** à parte (ρ = ±0,5 ou ±0,8, por exemplo), em vez de um número único.
- **Correlação com outros fatores.** O código correlaciona com um fator de juros. Para um exportador, o fator certo é o câmbio. No gerador multifator do capítulo 4, isso é uma linha a mais na matriz de correlação.
- **DVA e FVA com WWR** seguem a mesma ideia, com a nossa intensidade correlacionada. Não estão implementados.

---

## 14. Exercícios

1. **A sua matriz.** Escreva a sua matriz 3×300 (ou uma versão ilustrativa, sem dados da empresa) como `ForwardVols` e rode `hjm_level_bias_exact` com a regra de drift que o sistema usa. Quantos bp em 25 anos?
2. **O ajuste exponencial.** Com uma matriz suave, quanto cai o erro relativo do `fit_exp_vols_search` com J = 3? E com J = 4? Compare o CVA do NS3 até 1y entre HJM 3F e HW 3F.
3. **Hedge que se mantém.** Monte um netting set em que o hedge **não** se desfaz: rebalanceie o DV01 a cada ano, como um livro gerido faria. A diferença entre 1F e 3F no CVA da vida inteira aumenta?
4. **Somas acumuladas.** No seu sistema, como cada fator de desconto é calculado dentro do laço de caminhos? Estime quantas vezes a mesma soma é refeita por data.
5. **MVA com deltas analíticos.** No `ns_exposure`, calcule em cada caminho e data o delta do netting set nos 12 vértices da SIMM, usando `∂P/∂z = −τ·P`. Agregue com uma regra simples, por exemplo `IM = 2,33 × √(δᵀΣδ)` com a covariância da PCA, e integre o MVA. Quanto o tempo de precificação aumenta?
6. **AMC.** Troque o MtM de um DI x Pré pela regressão de `Σ fluxos descontados` em `(1, y₁, y₂, y₃, y₁², …)` no `HwMarkov`. Compare a EPE com a exata, usando uma e duas passadas.
7. **WWR no seu livro.** Escolha um netting set real (ilustrativo) com exportador ou com hedge de juros. Rode `ns_wwr_profile` com ρ = ±0,5 e σ calibrado pela vol histórica do spread da contraparte, e apresente o CVA como "base + estresse de WWR". Depois troque o fator correlacionado pelo câmbio no gerador do capítulo 4.

---

## 15. Limitações deste comparativo

- **A PCA tem 7 vértices e 60 meses de dados públicos.** A vol é em degraus e a correlação acima de 5y é 1 por construção. Com uma matriz suave de 300 tenors os números mudam, principalmente o efeito de descorrelação no trecho longo e o erro do ajuste exponencial.
- **Uma curva só (DI).** Com cupom cambial e IPCA, o argumento de RAM e custo multiplica pelo número de curvas, e o de híbridos (ajuste quanto, correlação entre fatores) pesa mais para o markoviano.
- **Netting sets sem CSA.** O efeito do 1F com colateral fica para o exercício 3. A intuição é que o MPOR reduz a exposição ao movimento de 10 dias, em que o nível domina ainda mais.
- **A carteira de custo é sintética** (100 swaps, 2.600 fluxos, uma thread). O que vale levar é a proporção (precificação acima de 90%) e a diferença entre ingênuo e somas acumuladas, não os segundos.
- **O HW 3F daqui é a versão na grade** (o HJM discreto com vol exponencial). O HW contínuo, com transição exata em qualquer data, é o gerador do capítulo 4. A diferença entre os dois é a discretização da vol do passo do capítulo 8, §10.3.
