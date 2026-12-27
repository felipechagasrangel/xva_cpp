# 5. Dados de mercado, drift, vol histórica x implícita e exposição

Código:
- [`data.hpp`](../../include/qf/xasset/data.hpp)
- [`calibration.hpp`](../../include/qf/xasset/calibration.hpp)
- [`exposure.hpp`](../../include/qf/xasset/exposure.hpp)
- [`market.hpp`](../../include/qf/xasset/market.hpp)
- [`tools/build_market_data.cpp`](../../tools/build_market_data.cpp)

Demo: `demo_calibration`. Testes: [`tests/test_calibration.cpp`](../../tests/test_calibration.cpp), 27 checagens.

Este capítulo responde a três perguntas:

1. **De onde vêm os números?** Dados públicos reais, com cada aproximação explicada (§1).
2. **E se eu precisar dar drift e vol na mão, como numa commodity com drift 0?** Modos de drift e vol por prazo (§2).
3. **Como ter vol histórica (PFE) e implícita (XVA) no mesmo cálculo?** As duas vias (§3 a §6).

A ideia que organiza tudo é separar **estado** de **dinâmica**:

```
            ESTADO (hoje)                         DINÂMICA (como evolui)
            ─────────────                         ──────────────────────
            curvas DI, real, cupom                a, σ de cada curva
            USDBRL, IPCA                          vol de cada spot (por faixa)
                                                  drift de cada spot (modo + μ)
                                                  correlações
                                                  MEDIDA (real ou neutra ao risco)
                  │                                          │
                  │                ┌─────────────────────────┴───────────────────────┐
                  │                │ via HISTÓRICA  (série de preços)   → PFE        │
                  │                │ via IMPLÍCITA  (preços de opções)  → XVA        │
                  │                └─────────────────────────┬───────────────────────┘
                  └────────────────────────┬─────────────────┘
                                           ▼
                             Market  →  ScenarioGenerator  →  cubo
```

O estado é o mesmo nas duas vias: o mercado de hoje é um só. O que muda é a dinâmica e a medida.

---

## 1. Os dados

### 1.1 Fontes

As fontes mudaram em relação ao plano original. A página de Taxas Referenciais da B3 está com erro no servidor, e as séries de swap da BM&F no SGS do BCB acabaram em 2019. As que funcionam são:

| série | fonte | o que é |
|---|---|---|
| `PTAX` | BCB/SGS série 1 | dólar PTAX venda, BRL por USD, diário |
| `IPCA_IDX` | BCB/SGS série 433 | variação mensal do IPCA, encadeada num número-índice |
| `CDI` | BCB/SGS série 12 | CDI em % ao dia, anualizado em 252 |
| `PRE_t` | Tesouro Transparente | taxas do Tesouro Prefixado (LTN) e do Prefixado com Juros (NTN-F) |
| `REAL_t` | Tesouro Transparente | taxas do Tesouro IPCA+ (NTN-B Principal) e IPCA+ com Juros (NTN-B) |
| `USD_t` | US Treasury | par yields de 3m a 5y |

Para baixar de novo e remontar a série:

```powershell
powershell -File tools/fetch_market_data.ps1
```

```powershell
build/Release/build_market_data.exe data/raw data/market_history.csv
```

O resultado, [`data/market_history.csv`](../../data/market_history.csv), tem uma linha por fim de mês (61 meses, de nov/2021 a 27/11/2026) e é o único arquivo que a biblioteca lê. Os brutos ficam em `data/raw/`. Para trocar por dados da empresa, basta gerar um CSV com as mesmas colunas, ou ajustar o `Layout` em [`data.hpp`](../../include/qf/xasset/data.hpp).

### 1.2 Aproximações, uma a uma, e o que cada uma estraga

Saber onde o dado é fraco é tão importante quanto o modelo. Em ordem de gravidade:

1. **Cupom cambial = Treasury.** É a aproximação mais grosseira. O cupom cambial é o juro em dólar *onshore*, implícito no DDI/FRC da B3, e não é o juro americano. A diferença vem do risco de conversibilidade e da base da paridade coberta, e já passou de 100 bp em momentos de estresse. O par yield (semestral) é tratado como taxa zero e convertido para linear 360 ([`build_market_data.cpp`](../../tools/build_market_data.cpp)). Com dados de verdade (B3 DOC/DDI), basta trocar as colunas `USD_t`.
2. **Curva pré e curva real vêm de títulos públicos, não de DI e DAP.** O título público negocia alguns bp acima do DI (prêmio de liquidez e crédito soberano em reais). Para os títulos com cupom (NTN-F, NTN-B), a taxa do título é usada como taxa zero **no prazo da duration de Macaulay**, e não no vencimento. É uma aproximação de primeira ordem que erra pouco em curva pouco inclinada. O certo seria um bootstrap pelos fluxos.
3. **Curto da curva real é extrapolado.** A NTN-B Principal mais curta vence em 2029, ou seja, em ~2,4 anos. Os vértices `REAL_1` e `REAL_2` saem iguais (extrapolação flat). Quando o título mais curto vence e sai da amostra, o "1 ano" pula para outro título. Isso **infla a vol histórica do curto real** (ver §4.4).
4. **Âncora overnight da curva pré = CDI.** O CDI de cada data entra como um ponto em t = 1/252. Isso ajuda a interpolar o vértice de 3 meses.
5. **Prazo em anos = dias corridos / 365,25.** Não há calendário de dias úteis. Em 252, o certo seria du/252, e a diferença no prazo chega a ~2–3%.
6. **IPCA com defasagem.** O IPCA do mês m sai por volta do dia 10 de m+1. No fim do mês m, o índice conhecido é o de m−1, e é esse que vai na linha. Não há pró-rata nem projeção.
7. **Frequência mensal.** São 60 variações. Para a vol já é pouco (§4.2). Para a correlação é o mínimo aceitável. Dados diários ou semanais melhoram as duas coisas, mas **não melhoram o drift** (§4.2).

Os testes não dependem de nada disso estar "certo". A biblioteca é testada contra dados sintéticos com parâmetros conhecidos (§4.5). Os dados reais servem para ver números de verdade e as dificuldades de verdade.

---

## 2. Drift e vol como entradas

### 2.1 Modos de drift

Cada `SpotFactor` tem um `DriftMode` ([`market.hpp`](../../include/qf/xasset/market.hpp)):

| modo | d ln S | uso típico |
|---|---|---|
| `RateDifferential` | (r_dom − r_for [+ μ] − vol²/2) dt + vol dW | câmbio (r_for = cupom), IPCA (r_for = juro real) |
| `Carry` | (r_dom − carry [+ μ] − vol²/2) dt + vol dW | ação com dividend yield |
| `Constant` | (μ − vol²/2) dt + vol dW | **commodity (μ = 0)**, fator estatístico no PFE |

O `[+ μ]` só existe na **medida real**. `Auto` (o padrão) escolhe `RateDifferential` se há curva estrangeira e `Carry` se não há.

Note o `− vol²/2`. "Drift zero" significa **E[S(t)] = S(0)**, ou seja, drift zero no preço, não no log. É isso que se quer dizer com "commodity com drift zero", e é o que o teste confere: com μ = 0 na medida real, a média de S(3) é 70,10 ± 0,15 contra S0 = 70.

### 2.2 Por que, na medida neutra ao risco, μ tem de ser zero (exceto no modo `Constant`)

Na medida neutra ao risco, o preço descontado de tudo que é negociável é martingal. Para o câmbio, o negociável é "1 dólar aplicado no cupom", que vale S(t)·e^{∫r_for} reais. Descontado pelo DI:

```
S(t) · exp(∫r_for) / exp(∫r_dom)   é martingal   ⟺   drift de S = r_dom − r_for
```

Qualquer μ adicional seria um ganho esperado sem risco acima do DI, ou seja, arbitragem. Por isso `Market::validate()` **rejeita** μ ≠ 0 em `RateDifferential` ou `Carry` na medida neutra, com uma mensagem explicando o motivo (o teste confere). O drift neutro ao risco não é uma escolha: é consequência dos juros.

No modo `Constant` a situação é outra. O "spot" de uma commodity normalmente é um **preço futuro**. O futuro tem ajuste diário e custo zero para entrar, então é martingal na medida neutra ao risco da moeda dele, sem drift nenhum. É por isso que, para commodity, μ = 0 é a escolha certa, e não um chute.

### 2.3 Commodity cotada em dólar, simulada na medida BRL: o quanto

Um futuro de petróleo em USD é martingal na medida **USD**. O gerador simula na medida **BRL** (o numerário é a conta DI). A troca de medida (Girsanov) muda o drift do browniano do petróleo:

```
dW_oil^{USD} = dW_oil^{BRL} − ρ(oil, USDBRL) · vol_USDBRL · dt
⇒   d ln F = (−ρ · vol_oil · vol_USDBRL − vol_oil²/2) dt + vol_oil dW^{BRL}
```

É o mesmo ajuste que a curva estrangeira já recebia (capítulo 4). Basta configurar `quanto_fx = <índice do USDBRL>` no `SpotFactor` em modo `Constant`. O teste confere: E[S(3)] = S0·e^{−ρσσT} = 66,56 contra 66,54 do MC. **Na medida real não há quanto**, porque não há troca de medida.

### 2.4 Juros na medida real: theta

Na medida real, cada curva ganha um drift extra no fator do HW, `dx = (−a x + θ) dt + σ dW`, chamado `RateFactor::theta`. Com θ = 0, a taxa curta segue em média o mesmo caminho da neutra ao risco: o forward mais o ajuste de convexidade. Um θ positivo (em geral pequeno) representa o **prêmio de prazo**, que faz os forwards ficarem sistematicamente acima das taxas que se realizam. Estimar θ tem o mesmo problema de estimar μ (§4.2), então o padrão é zero.

### 2.5 Vol por prazo

A vol do spot pode ser constante (`vol`) ou **constante por faixa** (`vol_times`, `vol_term`). A faixa i vale em [t_{i−1}, t_i), e a última se estende para sempre. Os pontos de troca entram na grade automaticamente (`Market::vol_knots()`), para que a vol seja constante dentro de cada passo e a covariância do passo continue exata. Cada faixa é uma entrada do AAD, e é assim que sai a **vega por faixa** (§7). O teste confere que a variância de ln S no MC é a da fórmula do modelo, por exemplo 0,05789 contra 0,05781 em T = 1,5.

---

## 3. As duas vias: o que muda e por quê

|  | **PFE** (limites, risco de crédito) | **XVA** (preço, hedge) |
|---|---|---|
| pergunta | "quanto posso perder num cenário ruim?" | "quanto vale o risco de contraparte hoje?" |
| medida | **real** (P) | **neutra ao risco** (Q) |
| vol | **histórica**: como o mercado *se moveu* | **implícita**: o que o mercado *cobra* para hedgear |
| drift dos spots | escolha estatística (zero, forward, estimado) | fixado pela não-arbitragem |
| ajustes quanto | não | sim |
| correlação | histórica | histórica (não há mercado líquido) |
| MtM futuro | modelo **neutro ao risco** | modelo neutro ao risco |
| desconto da exposição | em geral não se desconta | sim, pelo numerário (EPE*) |
| saída | quantil (97,5%) de max(V,0) | média descontada de max(V,0) → CVA |

O ponto mais confundido é a linha do **MtM futuro**. Mesmo no PFE, o valor do trade em t é o preço que a mesa marcaria em t, e esse preço é neutro ao risco. São **dois modelos** em cada cálculo: um para *simular* o mundo até t, outro para *apreçar* em t. No XVA eles coincidem; no PFE, não (§6).

Em código, `calibrate_two_ways(history, layout, quotes, pfe_drift)` devolve os dois `Market` e uma lista de onde veio cada parâmetro. No demo, a lista é:

```
- DI: a e sigma IMPLICITOS (5 cotacoes, erro rms 2.6 bp)
- IPCA: a e sigma HISTORICOS (sem vol implicita)
- USD: a e sigma HISTORICOS (sem vol implicita)
- USDBRL: vol IMPLICITA por faixa (5 vencimentos, bootstrap com juros estocasticos)
- IPCAidx: vol HISTORICA (sem vol implicita)
- correlacoes: HISTORICAS nas duas vias (nao ha mercado liquido de correlacao)
```

Isso é o que acontece na prática: **o mercado "XVA" é sempre um mosaico**. Onde há opção líquida, usa-se a vol implícita. Onde não há (juro real curto, cupom cambial, correlações), cai-se na histórica. Vale saber de cor quais parâmetros do seu XVA são de fato implícitos.

---

## 4. Via histórica

### 4.1 Vol de um spot

Com observações S_0, …, S_n nas datas t_0, …, t_n e Δt_i = t_i − t_{i−1}:

```
u_i = ln(S_i / S_{i-1}) / √Δt_i          (choque padronizado)
vol = desvio padrão amostral de u_i
```

Dividir por √Δt deixa os choques comparáveis quando os intervalos variam (meses de 28 a 31 dias).

### 4.2 Drift: por que não se estima

```
μ̂ = Σ ln(S_i/S_{i-1}) / Σ Δt  +  vol²/2  =  ln(S_n/S_0)/T + vol²/2
EP(μ̂) = vol / √T
```

O ponto a reter é que **o erro padrão do drift depende só do tamanho total da janela T, não da frequência**. Somar log-retornos é telescópico: só o primeiro e o último preço importam. Amostrar de minuto em minuto não melhora nada.

Nos dados reais:

```
  spot           vol    drift mu (+/- 1 EP)
  USDBRL      11.63%       0.40% +/-  5.21%
  IPCAidx      1.36%       4.96% +/-  0.61%
```

- **USDBRL:** μ = 0,4% ± 5,2%. O intervalo de 95% vai de −10% a +11%, e não se distingue de zero nem de 10%. Para chegar a ±1% seriam necessários (0,116/0,01)² ≈ 135 anos de dados.
- **IPCA:** μ = 5,0% ± 0,6%. Esse se estima bem, porque a vol é minúscula. A inflação é uma tendência forte com pouco ruído.

Já a **vol** melhora com a frequência: o erro relativo é ≈ 1/√(2n), cerca de 9% com 60 meses e cerca de 2% com 5 anos diários.

Daí a regra prática:

- O drift do PFE quase nunca é estimado. Usa-se zero ou o neutro ao risco.
- **A exceção são os índices com tendência**, como a inflação, para os quais "drift zero" é absurdo (§6.3).

### 4.3 Hull-White pela vol de cada vértice

No HW 1F, a taxa zero de prazo fixo T vista em t é

```
z(t, t+T) = A(t, T)/T + [B(a,T)/T] · x(t),     B(a,T) = (1 − e^{−aT})/a
⇒   dz_T ≈ [B(a,T)/T] · dx       ⇒       vol_obs(T) = σ · B(a,T)/T
```

Um vértice só não separa `a` de `σ`. Vários vértices separam: `B(a,T)/T` vale 1 em T → 0 e cai com T, mais rápido quanto maior `a`. O ajuste em `fit_a_sigma` funciona assim:

- para cada `a` numa grade logarítmica de 0,005 a 3, `σ(a)` tem fórmula fechada por mínimos quadrados lineares, `σ = Σ obs·g / Σ g²` com `g = B/T`;
- escolhe-se o `a` de menor erro.

O **choque do fator** em cada data, usado nas correlações, é a projeção das variações da curva na direção do HW:

```
dx̂_i = Σ_T g_T · dz_{T,i} / Σ_T g_T²
```

É uma "primeira componente principal" com o formato imposto pelo modelo.

### 4.4 O que os dados reais dizem, e por que vale olhar com desconfiança

```
  DI: HW a = 0.005, sigma = 153 bp/ano          IPCA: HW a = 1.060, sigma = 390 bp/ano
    vertice  vol obs (bp)      HW (bp)            vertice  vol obs (bp)      HW (bp)
    3m                114          153            1y                246          241
    6m                107          153            2y                152          162
    1y                135          153            3y                102          118
    2y                181          152            5y                 84           73
    3y                185          152            10y                75           37
    5y                174          151
    10y               169          149
```

- **DI.** A vol observada **sobe** de 3m para 2–3y. O HW 1F só sabe fazer vol que cai com o prazo (a > 0) ou que fica plana (a → 0). Por isso o ajuste encosta no limite a = 0,005, que é praticamente Ho-Lee, e erra o curto para cima e o meio para baixo. O motivo econômico é que o curto está ancorado na Selic: o Copom muda a taxa em degraus e com aviso, e a incerteza de política monetária aparece nos vértices de 1 a 3 anos. É a limitação mais séria do modelo para o Brasil. As saídas são:
  - um modelo de 2 fatores (G2++);
  - σ(t) dependente do tempo;
  - calibrar só nos vértices que importam para a carteira.
- **IPCA (juro real).** A vol de 246 bp no "1 ano" é, em boa parte, **artefato do dado** (§1.2, item 3): extrapolação flat e troca do título mais curto. Esse ruído puxa `a` para 1,06 e `σ` para 390 bp. Antes de usar, eu descartaria os vértices `REAL_1` e `REAL_2` ou buscaria uma curva real melhor (ETTJ IPCA da ANBIMA, DAP da B3). É um bom exemplo de como uma calibração bem-feita sobre um dado ruim dá um parâmetro ruim.
- **Correlações.** DI × USDBRL = +0,36 (quando o DI sobe, o real se deprecia: movimento de aversão a risco). DI × juro real = +0,44.

### 4.5 Correlação, matriz positiva definida e o teste de consistência

A correlação amostral dos choques de n observações pode sair **não positiva definida** quando há poucas observações, séries quase colineares ou dados faltando. Nesse caso a Cholesky falha. A correção mais simples, usada aqui, é puxar a matriz para a identidade, `ρ ← (1−λ)ρ + λI`, aumentando λ de 0,02 em 0,02 até a Cholesky passar. O λ fica registrado em `shrinkage` (com os dados reais foi 0). Alternativas mais finas são a matriz de correlação mais próxima (Higham) ou cortar autovalores negativos.

**Como saber se o estimador está certo?** Com dados reais não dá, porque os parâmetros verdadeiros são desconhecidos. O teste faz o contrário:

1. gera 40 anos de dados mensais **com o próprio modelo**, com parâmetros conhecidos;
2. escreve tudo no mesmo formato de colunas do CSV real (vértices em 252 e linear 360, spots);
3. roda o estimador e compara.

```
DI: a 0.150 (0.150), sigma 0.0178 (0.0180)        USDBRL: vol 0.1588 (0.1600)
IPCA: a 0.100 (0.100), sigma 0.0120 (0.0120)       correlacoes: max |dif| = 0.060
```

Quando os dados *seguem* o modelo, o estimador recupera os parâmetros. Se nos dados reais `a` encosta no limite, o problema é o modelo ou o dado, não o estimador.

---

## 5. Via implícita

### 5.1 Hull-White nas vols de caplet / opção de IDI

A taxa forward contínua entre T e T+δ, vista em t, é `F(t) = [ln P(t,T) − ln P(t,T+δ)]/δ`. No HW:

```
dF = σ · [B(T+δ−t) − B(T−t)]/δ · dW = σ · e^{−a(T−t)} · B(a,δ)/δ · dW
Var[F(T)] = σ² (B(a,δ)/δ)² ∫₀ᵀ e^{−2a(T−t)} dt = σ² (B(a,δ)/δ)² (1 − e^{−2aT})/(2a)
vol_N(T, δ) = √(Var/T)                                  ← hw_normal_vol
```

`calibrate_hw_implied` ajusta `(a, σ)` com o mesmo `fit_a_sigma` da via histórica. Agora o que separa `a` de `σ` é o **decaimento da vol com o vencimento** T, e por isso com um vencimento só calibra-se apenas σ, com `a` histórico. O teste recupera `a = 0,2004` e `σ = 0,01501` de cotações sintéticas com a = 0,20 e σ = 0,015.

Com as cotações ilustrativas, o resultado é `a = 0,20` e `σ = 244 bp`, com erro rms de 2,6 bp. A via histórica dava `a = 0,005` e `σ = 153 bp`. **Vol implícita e histórica divergirem é normal**: a implícita embute prêmio de risco e expectativa, a histórica olha para trás. Essa diferença é exatamente o que separa o PFE do XVA (§6.2).

A cotação é a vol normal da taxa **contínua**. A opção de IDI e o caplet de DI são cotados sobre a taxa em 252. Para converter, `vol_cont ≈ vol_252 / (1 + r)`.

### 5.2 Câmbio: a vol implícita NÃO é a vol do spot no modelo

Esta é a lição mais sutil do capítulo. Com juros estocásticos, ln S(T) acumula a variância da própria vol do spot **e** a dos juros:

```
ln S(T) = determinístico + I_dom(T) − I_for(T) + ∫₀ᵀ vol(s) dW_S(s),         I_k = ∫₀ᵀ x_k

Var[ln S(T)] = V_dom(T) + V_for(T) − 2 Cov(I_dom, I_for)
             + ∫₀ᵀ vol(s)² ds
             + 2 ∫₀ᵀ vol(s) [ρ_{dom,S} σ_dom B_dom(T−s) − ρ_{for,S} σ_for B_for(T−s)] ds
```

com

```
V_k(T)              = σ_k²/a_k² [T − 2B_k(T) + (1 − e^{−2a_k T})/(2a_k)]
Cov(I_dom, I_for)   = ρ σ_d σ_f/(a_d a_f) [T − B_d(T) − B_f(T) + B_{a_d+a_f}(T)]
∫_{u0}^{u1} B_a(T−s) ds = [(u1−u0) − (e^{−a(T−u1)} − e^{−a(T−u0)})/a] / a
```

(implementado em `model_log_variance`).

**Por que a vol implícita é `√(Var/T)`.** O preço da call é `P_dom(0,T) · E^T[(S(T) − K)⁺]`, na medida a termo T. Nessa medida, `S(T) = F(T,T)` é lognormal, então o preço é exatamente Black com `vol_imp² T = Var^T[ln S(T)]`. A passagem de Q para a medida T é um Girsanov com núcleo **determinístico**, porque a vol do bond no HW é determinística. Um Girsanov determinístico desloca só a média da gaussiana, não a variância. Então `Var^T = Var^Q`, que é a fórmula acima. Não há aproximação: com juros gaussianos, o modelo reproduz Black exatamente.

**Bootstrap** (`bootstrap_spot_vol`). Com os vencimentos ordenados T_1 < … < T_n e uma faixa de vol por vencimento, a variância em T_i é uma equação do segundo grau na vol da faixa nova `v` (as anteriores já são conhecidas):

```
Var(T_i) = Δ_i v² + 2 b v + (o que já se conhece)  =  vol_imp(T_i)² T_i
```

O código obtém os coeficientes avaliando a variância em v = −1, 0 e 1 e escolhe a raiz positiva. Se o discriminante for negativo, a vol implícita do vencimento i é menor que a variância que os juros e as faixas anteriores já impõem. Isso é **variância a termo negativa**, uma superfície inconsistente, e o código lança erro em vez de inventar um número.

Com os dados reais e as cotações ilustrativas:

```
    expiry    implicita   vol da faixa  se usasse a implicita*
    3m           14.00%         13.91%                 14.09%
    1y           15.00%         14.91%                 15.38%
    3y           16.50%         15.83%                 17.70%
```

A última coluna mostra o erro de usar a cotação direto como vol do spot: o modelo devolveria uma implícita de **17,70% no lugar de 16,50%** em 3 anos. É a variância dos juros sendo contada duas vezes. O teste prova que o bootstrap está certo: a call ATM-forward no MC dá 0,30487 ± 0,00095 contra Black 0,30506 em 1 ano, e o demo repete o teste no mercado real (MC 450.792 ± 1.657 contra Black 449.426, numa call de 1MM USD em 2 anos).

### 5.3 O que fica sem vol implícita

| parâmetro | por que não há implícita líquida | fallback |
|---|---|---|
| juro real (IPCA) | opções sobre IPCA praticamente não negociam | histórica |
| cupom cambial | opções sobre cupom são raras | histórica |
| vol do IPCA (índice) | idem | histórica |
| correlações | não há mercado líquido de correlação | histórica |

Essa lista é a que vale saber na mesa: **o seu XVA é parcialmente histórico**, e essas são as partes com mais risco de modelo.

---

## 6. Exposição: simular com um modelo, apreçar com outro

### 6.1 O mapeamento do estado

O cubo de PFE tem `x_sim(t)`, que é o fator do HW calibrado na via histórica, e o MtM precisa de `P(t,T)` no modelo neutro ao risco, com outros `a` e `σ`. O que os dois modelos compartilham é a **taxa curta**:

```
r(t) = x_sim + φ_sim(t) = x_prc + φ_prc(t)
φ(t) = f(0,t) + σ²/(2a²) (1 − e^{−at})²             (HW ajustado à curva inicial)
⇒   x_prc = x_sim + [conv_sim(t) − conv_prc(t)],     conv = σ²/(2a²)(1 − e^{−at})²
```

O forward `f(0,t)` é o da mesma curva de hoje e se cancela. Isso está no `Pricer` ([`exposure.hpp`](../../include/qf/xasset/exposure.hpp)) e é testado: com um modelo de apreçamento de outros `a` e `σ`, o bond de prazo curtíssimo revela a mesma taxa curta no cenário (diferença de 6e-9).

### 6.2 MtM de cada swap em t

Sempre com t0 ≤ t < T:

```
DI x Pré :  N [(1+K)^τ P_DI(t,T)                       − fator CDI(t0,t)]
DI x IPCA:  N [(1+c)^τ (I(t)/I(t0)) P_real(t,T)        − fator CDI(t0,t)]
DI x USD :  N [(1+c·dc/360) (S(t)/S(t0)) P_cupom(t,T)  − fator CDI(t0,t)]
```

- A perna DI vale o que já acumulou, porque o que falta acumular até T vale exatamente 1 por real.
- `I(t)·P_real(t,T)` é o valor em reais de receber I(T) em T, ou seja, um título real.
- O DI x Pré forward também é marcado antes do início: `N[(1+K)^τ P(t,T) − P(t,t0)]`.

**Teste de coerência.** Na neutra ao risco, `E[D(t)·V(t)] = V(0)`: o MtM futuro descontado é martingal. Com t = 1,5 no DI x Pré, o MC dá 52.854 contra 52.910. A coluna `E[D V] XVA` do demo é essa checagem em toda a grade: para swaps par ela fica em torno de 0 (±10 mil, contra exposições de centenas de milhares).

### 6.3 Medidas e resultados

```
EE(t)   = E[max(V(t), 0)]                exposição esperada
PFE(t)  = quantil 97,5% de max(V(t), 0)  exposição potencial futura
EPE*(t) = E[D(t) max(V(t), 0)]           descontada (neutra ao risco)
CVA     ≈ LGD Σ EPE*(t_i) [e^{−λ t_i} − e^{−λ t_{i+1}}]    (hazard constante λ, unilateral)
```

Aqui o CVA é de um trade isolado, com hazard constante. O CVA de verdade, com curva de crédito por prazo, netting set, CSA e FVA, está no [capítulo 6](credito_csa_xva.md).

Swaps par em 27/11/2026, N = 10MM, 20 mil cenários:

| swap | pico PFE, via histórica | pico PFE, via implícita | CVA (LGD 60%, λ = 2%) |
|---|---|---|---|
| DI x Pré 3y (recebe 13,82%) | 1,22 MM | 1,57 MM | 6,4 mil |
| DI x USD 2y (recebe USD + 4,79%) | 1,83 MM | 5,60 MM | 11,3 mil |
| DI x IPCA 5y (recebe IPCA + 7,19%) | 2,35 MM | 2,35 MM | 10,4 mil |

- **Pré:** a diferença vem toda da vol do DI, 153 bp histórico contra 244 bp implícito (ilustrativo).
- **IPCA:** as duas vias quase coincidem, porque o juro real e o índice usam vol histórica nas duas (§5.3). Só a vol do DI muda, e ela pesa pouco aqui.
- **USD:** uma diferença de 3×. Parte vem da vol (11,6% histórico contra 14–16,5% implícito). A maior parte vem do **drift**, como mostra o próximo bloco.

**O drift no PFE**, variando um spot de cada vez:

```
  DI x USD 2y: drift de USDBRL           PFE 97,5% max     EE em 1y
  r_dom - r_for (forward)                   4.203.041       521.298
  zero (E[S(t)] = S0)                       1.832.749       165.383
  mu historico estimado                     1.933.250       176.179

  DI x IPCA 5y: drift de IPCAidx         PFE 97,5% max     EE em 2,5y
  r_dom - r_for (forward)                   2.350.741       282.202
  zero (E[S(t)] = S0)                         155.106             6
  mu historico estimado                     1.882.300        77.200
```

- **Câmbio.** Com drift a termo, o dólar sobe ~8,8% ao ano em média (13,6% de DI menos 4,8% de cupom) e compensa o DI que o recebedor paga. Com drift zero, o dólar fica parado enquanto o DI acumula, e o MtM de quem recebe dólar escorrega para baixo, cortando a exposição pela metade. Qual está certo? Empiricamente o forward é um previsor viesado do câmbio (o "forward premium puzzle", que é o que sustenta o carry trade), e o passeio aleatório costuma prever melhor. Por isso muitos bancos usam drift zero no PFE de câmbio. Outros usam o forward, por consistência com o preço. **É uma decisão de política de risco, e ela muda o limite consumido em 2×.** O drift histórico (0,4%) dá algo próximo do zero, mas com um erro padrão de ±5%: num outro período de 5 anos poderia dar +10% ou −10%.
- **IPCA.** Drift zero aqui é absurdo: o índice para de subir e a exposição de quem recebe IPCA simplesmente some (EE de 6 reais). A inflação tem uma tendência forte e bem estimada (5,0% ± 0,6%). O drift a termo (DI − juro real, a inflação implícita) e o histórico dão ordens de grandeza próximas.

Por isso o `PfeDrift` é escolhido **por fator**, e o demo usa zero no câmbio e a termo no IPCA.

---

## 7. AAD em cima da calibração

O `xmc_aad` deriva em relação aos parâmetros **do modelo**: vértices, `a`, `σ`, vol de cada faixa, μ, θ e correlações. Para uma call de dólar 2y ATM-forward de 1MM USD:

```
  USDBRL vol 0m-3m                    3253.44
  USDBRL vol 3m-6m                    3523.43
  USDBRL vol 6m-1y                    7114.13
  USDBRL vol 1y-2y                   14160.82
  USDBRL vol 2y+                         0.00     ← a opção vence em 2y
  soma (vol paralela)                28051.83
  vega Black (1 vol impl.)           28326.52
```

- A soma das vegas por faixa fica perto da vega Black, mas não é igual: parte da variância vem dos juros, e um choque de 1 ponto na vol do spot move a vol implícita em menos de 1 ponto.
- O que a mesa quer é a vega **por cotação**, `∂V/∂vol_imp(T_j)`. Pela regra da cadeia:

```
∂V/∂vol_imp_j = Σ_i ∂V/∂vol_faixa_i · ∂vol_faixa_i/∂vol_imp_j
```

O primeiro fator sai do AAD. O segundo é o Jacobiano do bootstrap, que é triangular (a faixa i só depende das cotações até i). Ele sai diferenciando o bootstrap, que é um conjunto de equações `G(vol_faixa, vol_imp) = 0`. Pelo **teorema da função implícita**, `∂vol_faixa/∂vol_imp = −(∂G/∂vol_faixa)⁻¹ ∂G/∂vol_imp`. É o exercício 3 abaixo.

O mesmo vale para os juros: a sensibilidade a `σ` do HW vira sensibilidade às vols de caplet pelo Jacobiano de `calibrate_hw_implied`.

---

## 8. Exercícios

1. **Curva real melhor.** Tire `REAL_1` e `REAL_2` do layout (`brl_layout()` em [`data.hpp`](../../include/qf/xasset/data.hpp)) e veja o que acontece com `a` e `σ` do IPCA.
2. **Frequência.** Mude o `build_market_data` para gravar fins de semana em vez de fins de mês. Confirme que o erro padrão da vol cai como 1/√n e que o do drift **não muda**.
3. **Vega por cotação.** Implemente o Jacobiano do bootstrap (por diferença finita das cotações ou pelo teorema da função implícita) e multiplique pelas vegas por faixa. Confira contra um bump direto da vol implícita seguido de nova calibração.
4. **HW com σ(t).** Troque `σ` constante por `σ` por faixa, como a vol do spot. Calibre aos 5 caplets exatamente, em vez de mínimos quadrados.
5. **Commodity de verdade.** Acrescente um petróleo em USD (`DriftMode::Constant`, `quanto_fx = 0`) com correlação com o USDBRL, e um produto "termo de petróleo liquidado em reais". Compare o PFE com drift zero e o preço neutro ao risco.
6. **Janela móvel.** Rode `estimate_historical` em janelas de 24 meses e plote a vol do USDBRL e a correlação DI × USDBRL ao longo do tempo. O quanto elas são estáveis diz o quanto confiar em "uma" vol histórica.
7. **Stress de correlação.** No mercado XVA, troque ρ(DI, USDBRL) por ±0,8 e meça o efeito no CVA do DI x USD. Se for grande, a correlação histórica é um risco de modelo relevante para essa carteira.
8. **Dados da empresa.** Substitua `data/implied_vols_ilustrativo.csv` pelas vols da mesa, e as colunas `USD_t` pelo cupom cambial da B3. Rode o `demo_calibration` e compare.

---

## 9. Checklist antes de confiar num número de PFE/XVA deste tipo

- [ ] O dado de cada fator é o que o trade referencia (DI e não título público; cupom onshore e não Treasury)?
- [ ] O vértice curto de cada curva é um dado ou uma extrapolação?
- [ ] O HW 1F reproduz a vol por prazo dos vértices que importam (tabela vol obs × HW)?
- [ ] O drift do PFE de cada fator foi **escolhido** (zero, forward ou histórico) e documentado?
- [ ] Quais parâmetros do mercado XVA são implícitos e quais são fallback histórico?
- [ ] A Cholesky precisou de shrinkage? Quanto?
- [ ] Os martingais passam (`E[D·S] = S0·P_for`, `E[D·V(t)] = V(0)`)?
- [ ] A call ATM no MC bate com Black na vol implícita?
