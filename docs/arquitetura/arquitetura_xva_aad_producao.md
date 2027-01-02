# 10. Arquitetura de Referência: Motor de XVA com HJM, GBM e AAD

Este documento apresenta uma arquitetura de referência para evolução de uma calculadora de XVA multi-ativo baseada em contratos de entrada/saída via Protocol Buffers (`.proto`), simulação de curvas via **HJM gaussiano com PCA**, ativos spot via **GBM** e cálculo de sensibilidades por **AAD (Adjoint Algorithmic Differentiation)**.

O foco está em três objetivos simultâneos:

1. **Reduzir ordem de grandeza em tempo e memória**, eliminando gargalos estruturais antes de escalar infraestrutura.
2. **Substituir diferenças finitas por AAD / adjoint analítico** nos fatores de risco que dominam o custo computacional.
3. **Preservar governança, cobertura de produtos e manutenibilidade**, mantendo compatibilidade com o contrato `.proto` existente e permitindo validação contínua (*shadow run*).

> **Escopo:** a proposta restringe-se ao núcleo de cálculo (`entrada .proto → métricas e sensibilidades`). Construção de insumos, agendamento, mensageria e armazenamento permanecem inalterados.

---

## 1. Diagnóstico dos gargalos estruturais

Em arquiteturas de XVA que crescem organicamente ao longo dos anos, quase todo o custo de CPU e RAM costuma concentrar-se em três pontos independentes.

### 1.1 Materialização integral do cubo de cenários

Para um cenário de referência típico em `float64` (8 bytes), com `N = 5.000` caminhos, `T = 301` datas (grade mensal de 25 anos) e `M = 300` tenors por curva:

| Bloco | Dimensões | Memória (`float64`) |
|---|---|---:|
| 1 curva HJM | `5.000 × 301 × 300` | **3,61 GB** |
| 5 curvas HJM independentes | `5 × 5.000 × 301 × 300` | **18,06 GB** |
| ~1.980 fatores spot (FX, ações, commodities) | `1.980 × 5.000 × 301` | **23,84 GB** |
| **Total (sem cópias temporárias)** | — | **~41,90 GB** |

Com cópias intermediárias de matrizes de preço, aplicação de CSA e overhead de runtime, o consumo facilmente ultrapassa 64–96 GB. Quando há **CSA diário** (timestep diário até o vencimento do trade mais longo, podendo alcançar ~6.300 dias úteis), materializar todas as dimensões simultaneamente torna-se inviável sem particionamento complexo do portfólio por dependência de fator de risco e orquestração distribuída.

### 1.2 Precificação *single-pricing* ou serialização dentro do laço quente

Bibliotecas corporativas de precificação são normalmente otimizadas para avaliação isolada de operações (MtM de fechamento, boleta, risco linear): priorizam generalidade, abstração e flexibilidade contratual. Em uma chamada única, custos de dezenas a centenas de microssegundos (resolução de calendários, verificação de flags, alocações no heap, *virtual dispatch*, leitura de `.proto`) são irrelevantes.

Em XVA, o mesmo precificador é executado em ordem de grandeza muito maior:

```
N_caminhos × N_datas × N_trades  (ex.: 5.000 × 301 × 100 ≈ 150 milhões de chamadas/rodada)
```

Duas consequências práticas:

- **Chamada via API/RPC com serialização por cenário** é estruturalmente inviável para XVA: a latência de conversão domina o tempo total e inviabiliza diferenciação algorítmica através da fronteira.
- **Uso direto de precificadores generalistas em C++ dentro do laço quente** pode ficar **mais lento que um código vetorizado em Python/NumPy**, devido a perda de localidade de cache, ramificações (*branches*) excessivas, banda de memória e alocações repetidas.

### 1.3 Derivada numérica sobre milhares de fatores de risco

Com ~2.000 fatores de risco, diferenças finitas (*bump & revalue*) escalam linearmente com o número de entradas: `O(n_entradas)` rodadas completas de simulação/precificação (ou, na melhor das hipóteses, dezenas a centenas de rodadas quando particionadas por netting set ou bucket). Mesmo após otimizações locais, o custo marginal de cada novo fator permanece alto.

---

## 2. Arquitetura proposta

O princípio central é separar rigidamente **preparação contratual (1× por job)** de **avaliação numérica (milhões de vezes por job)**, processando cenários em **lotes pequenos ou caminho a caminho**.

```mermaid
flowchart TD
    A["Entrada (.proto)<br/>portfólio, netting sets, CSAs, mercado"] --> B["1. Compilação pré-MC (1x por job)<br/>calendários, fixings, fluxos,<br/>mapeamento de RFs ativos"]
    B --> C["2. Subsistema de mercado<br/>submatriz de correlação / Cholesky<br/>apenas dos RFs ativos"]
    C --> D{"3. Roteamento por produto"}
    D -->|"Produtos core (alto volume)"| E["Fast Path: kernel compilado<br/>double / AD, sem proto e sem if"]
    D -->|"Produtos novos / exóticos"| F["Fallback Path: biblioteca oficial<br/>(derivada numérica nos RFs do trade)"]
    E --> G["4. Agregação por lote / streaming<br/>netting, CSA (CVA), PFE, FVA"]
    F --> G
    G --> H["5. Pós-processamento analítico<br/>CR01, FTP01 (sem resimulação)"]
    E -.->|"Validação PV(t=0)"| F
    H --> I["Saída (.proto / métricas e sensibilidades)"]
```

### 2.1 Compilação pré-Monte Carlo (*compiled trades*)

Antes de iniciar qualquer simulação, cada instrumento é traduzido **uma única vez** em uma estrutura plana e contígua:

- Datas de fixing, exercício e pagamento convertidas em **índices inteiros** da grade de simulação.
- Valores de fluxo fixo, fatores de acumulação passados (`cdi_accrued`, *fixings* de índice/câmbio) e frações de ano já resolvidos.
- Identificadores numéricos diretos para curvas e fatores spot (sem *strings*, mapas ou *lookups* dentro do laço).
- Nenhum acesso a `.proto`, banco de dados ou biblioteca de calendários durante o Monte Carlo.

### 2.2 Estratégia de duas camadas para produtos (*Fast Path × Fallback Path*)

Reescrever todos os instrumentos corporativos em uma nova stack gera alto custo inicial e atrasa o lançamento de produtos novos. A arquitetura em duas camadas evita o "tudo ou nada":

1. **Fast Path (kernel nativo templated em `double` / AD):**
   - Cobre os produtos que concentram a maior parte do volume e do tempo de processamento (ex.: swaps pré, inflação, cupom cambial, NDFs, forwards e opções vanilla).
   - Avaliação de fatores de desconto em `O(1)` via somas acumuladas (*prefix sums*) da curva simulada (ver [hjm_mf.hpp](../../include/qf/xasset/hjm_mf.hpp)).
   - **Verificação automática em `t = 0`:** compara o PV do kernel contra a biblioteca oficial (uma chamada por trade — custo desprezível). Divergência acima da tolerância sinaliza erro ou ativa fallback.
2. **Fallback Path (biblioteca oficial):**
   - Garante cobertura imediata para produtos novos, estruturados ou de baixo volume.
   - Calcula sensibilidades apenas para os poucos fatores de risco efetivamente referenciados pelo instrumento.
   - Quando um produto ganha peso relevante no tempo do batch, é promovido ao *Fast Path*.

> **Evolução incremental possível:** caso a biblioteca oficial passe a expor uma interface leve de **extração de fluxos já resolvidos** (*cashflow leg extraction*), toda a lógica de calendários e convenções permanece centralizada em um único lugar, enquanto o núcleo de XVA executa apenas a avaliação numérica e a propagação adjunta.

### 2.3 Filtragem de fatores ativos e Cholesky sob demanda

A matriz completa de correlação `2.000 × 2.000` em `float64` ocupa apenas **~32 MB**, mas multiplicá-la de forma densa em `5.000 × 301` passos exige ~3 trilhões de operações FMA por rodada.

Duas medidas reduzem esse custo sem alterar o resultado matemático:

- **Submatriz ativa:** identificar, na compilação do portfólio (ou do netting set), apenas os índices de fatores de risco efetivamente referenciados pelos trades vivos e pelos fatores de câmbio/desconto necessários ao drift; extrair e fatorar apenas essa submatriz.
- **Ordem e estrutura da geração:** para juros, manter apenas os fatores principais da PCA (ex.: `DI: 3`, `DAP: 3`, `USD: 6`, `EUR: 4`, `SOFR: 4` → **20 fatores brownianos**; curvas derivadas por *spread*, como `NTN-B = DI + curve spread`, não demandam fator estocástico adicional).

---

## 3. Memória, redução de variância e debugabilidade

Abandonar o cubo completo na RAM **não** implica abrir mão de redução de variância nem de reprodutibilidade para investigação de problemas.

### 3.1 Comparativo de pegada de memória (5 curvas HJM + ~1.980 spots)

| Estratégia | 5 curvas (`301 × 300`) | ~1.980 spots (`301`) | Estado total estimado |
|---|---:|---:|---:|
| Cubo completo (`5.000` caminhos) | 18,06 GB | 23,84 GB | **~41,90 GB** |
| Lote de `128` caminhos | ~462 MB | ~610 MB | **~1,07 GB** |
| Caminho a caminho (estado Musiela) | ~12 KB | ~16 KB | **~28 KB** |

*(Além da redução de RAM, manter o conjunto de trabalho dentro dos caches L1/L2/L3 elimina gargalos de banda de memória e reduz a pressão por distribuição artificial de jobs.)*

Para **CSA diário**, não é necessário armazenar o histórico inteiro de cada curva: o cálculo sequencial de colateral exige apenas o saldo em carteira (`held`) e uma **janela circular** para a defasagem de `MPOR` (ou o par `(t, t - MPOR)`).

### 3.2 Redução de variância sem cubo completo

| Técnica | Custo extra de RAM | Como implementar em streaming / lotes |
|---|---|---|
| **Antithetic variates** (`+Z`, `-Z`) | **~0 bytes** | Reutilizar o mesmo vetor `Z` do caminho imediatamente com sinal invertido (ou parear no mesmo lote). |
| **Control variates** | **~0 bytes** | Manter acumuladores por data (`ΣX`, `ΣY`, `ΣXY`, `ΣY²`). |
| **Sobol / QMC** | **~0 bytes** | Gerar sequências de baixa discrepância por índice de caminho usando `inverse_normal` (ver [rng.hpp](../../include/qf/rng.hpp)). |
| **Moment matching** | Baixo ou **0 bytes** | Opção A: armazenar apenas os choques `Z` dos fatores independentes (ex.: 20 fatores de PCA × `5.000 × 301 × 8 B` ≈ **241 MB**, 75× menor que as curvas). Opção B: duas passadas determinísticas — uma para estimar média/variância empírica de `Z`, outra para normalizar e simular. |

### 3.3 Reprodutibilidade e debug

Com **semente determinística por índice de caminho** (`seed` derivada de `(global_seed, path_id)`, independentemente do número de threads ou tamanho do lote):

- Qualquer caminho específico pode ser reproduzido **bit a bit** via flag dedicada (ex.: `--dump-path 1234`), gerando exatamente os mesmos números da execução de produção.
- Um modo `--dump-cube` permanece disponível apenas para testes unitários, validação cruzada e exportação pontual para inspeção em Python/planilhas, sem penalizar a memória dos jobs regulares.

---

## 4. Netting, CSA e PFE

Na convenção em que o **CSA é aplicado apenas ao CVA** (e não ao FVA):

- Cada **grupo de colateral** (definido pelo CSA do netting set ou pelo CSA específico de um trade) agrega exclusivamente os valores dos trades pertencentes àquele grupo.
- Sobre o MtM agregado do grupo aplicam-se as regras contratuais (*threshold*, *MTA*, *rounding*, *independent amount*, *MPOR* e frequência de margem: diária, semanal, quinzenal ou mensal).
- Para trades que vencem dentro da janela de `MPOR`, o MtM defasado deve considerar apenas os trades ainda vivos na data de exposição, evitando picos artificiais no colateral (ver [netting.hpp](../../include/qf/xasset/netting.hpp) e [docs/conceitos/credito_csa_xva.md](../conceitos/credito_csa_xva.md)).
- O **FVA** utiliza a exposição `F = V - C_fund`, em que `C_fund` depende da política de colateral: sem CSA (`0`), com reuso (`C`), ou sem reuso (`min(C, 0)`, em que o colateral recebido não financia a posição, mas o entregue gera custo de captação).
- O **DVA** utiliza a ponta negativa `max(-E, 0)` com ponderação *first-to-default* (`Q_C`), e o **ColVA** remunera `max(C, 0)` e `max(-C, 0)` pelos spreads de colateral (`s_rec`, `s_post`) em relação à taxa livre de risco/numerário.
- O **PFE** atua como verificação diagnóstica essencial: a inspeção visual do perfil temporal evidencia imediatamente se *thresholds*, *MTAs*, *MPOR* e vencimentos estão atuando conforme esperado.

> **Memória do PFE:** diferentemente de EPE/ENE (médias), o quantil requer a distribuição. Em portfólios grandes, pode-se manter apenas o vetor escalar agregado `max(E, 0)` por `(netting_set, data, caminho)` — muito menor que o cubo de fatores — ou adotar algoritmos de quantil em *streaming* quando necessário.

### 4.1 Regras de colateral e sobrevivência por medida

| Medida | Exposição | Peso de sobrevivência (`survival_weighting = true`) |
|---|---|---|
| **CVA** | `max(V - C, 0)` | `PD_C[t_i, t_{i+1}) · Q_B(t_i)` |
| **DVA** | `max(-(V - C), 0)` | `PD_B[t_i, t_{i+1}) · Q_C(t_i)` |
| **FVA (por netting set)** | `V - C_fund` | `Q_C(t_i) · Q_B(t_i)` |
| **FVA (líquido do portfólio)** | `Σ_ns (V_ns - C_fund,ns)` | `Q_B(t_i)` |
| **ColVA** | `C⁺ · s_rec - C⁻ · s_post` | `Q_C(t_i) · Q_B(t_i)` |

Convenção de sinal consolidada: `total = CVA - DVA + FCA - FBA + ColVA` (valor positivo = custo a deduzir de `V(0)`).

---

## 5. Estratégia de sensibilidades: separando em 3 famílias

Nem toda sensibilidade deve passar pela fita de AAD. Separar o risco por estrutura matemática maximiza o ganho de desempenho e simplifica a validação.

### 5.1 Família 1 — Crédito (CR01) e Funding (FTP01)

Sob independência entre exposição e default, `CVA`, `DVA`, `FCA` e `FBA` são somas lineares pós-simulação sobre os perfis `EPE*(t_i)` e `ENE*(t_i)`.

- **Sem AAD e sem resimulação:** qualquer deslocamento ou choque de vértice nas curvas de probabilidade de default / *hazard* ou de FTP é recalculado em milissegundos.
- **Extensão com Wrong-Way Risk (WWR):** utilizando o estimador suave com acumuladores `A_i = E[D V⁺ e^{-I(t_i)}]` e `B_i = E[D V⁺ e^{-I(t_{i+1})}]` (ver [wwr.hpp](../../include/qf/xasset/wwr.hpp)), o CR01 continua sendo obtido sem nova simulação.

### 5.2 Família 2 — Deltas de curva e spot (DV01, FX, ações, commodities)

Quando as curvas seguem **HJM gaussiano** (drift e volatilidade determinísticos) e os ativos spot seguem **GBM** com drift determinístico ou diferencial de taxas curtas (`r_dom - r_for`), as variáveis simuladas são **afins** nas condições iniciais:

- **Curvas HJM gaussianas:**
  $$f(t_i, T_j) = f_0(T_j) + \text{drift}(i, j) + \text{ruído}(i, j) \implies \frac{\partial f(t_i, T_j)}{\partial f_0(T_m)} = \delta_{jm}$$
  *(Para uma curva derivada por spread fixo, ex. `f_B = f_DI + spread`, o adjunto acumula simultaneamente na curva base e no spread.)*
- **Ativos spot em GBM:**
  $$S(t_i) = S_0 \exp\!\Big(\text{drift}(i) + \text{ruído}(i)\Big) \implies \frac{\partial S(t_i)}{\partial S_0} = \frac{S(t_i)}{S_0}$$
  *(No caso de FX com drift `r_dom - r_for`, o drift independe de `S_0`.)*

**Consequência arquitetural (adjoint híbrido analítico-algorítmico):**

1. **Não é necessário gravar a evolução do HJM, do GBM nem da fatoração/multiplicação de Cholesky na fita AD** para calcular os deltas em relação a `f_0` e `S_0`.
2. Grava-se a fita apenas na etapa de **precificação e aplicação do CSA** (com marca/reset por caminho ou por lote), obtendo os adjuntos em relação às forwards `f(t_i, T_j)`, ao numerário `ln B(t_i)` e aos spots `S(t_i)`.
3. A propagação até os parâmetros iniciais `f_0` e `S_0` é feita analiticamente por soma direta (incluindo o termo do numerário para passos anteriores a `t_i`), com custo quase desprezível e memória mínima de fita.

### 5.3 Família 3 — Vega, correlação e derivadas de 2ª ordem

- **Vega:** a vol entra em cada passo do gerador. No HJM gaussiano o passo é uma soma, então dá para andar de trás para a frente desfazendo os incrementos, sem fita (implementado em [generic_mc.hpp](../../include/qf/xasset/generic_mc.hpp); explicação na [seção 6 do adjoint híbrido](../conceitos/adjoint_hibrido.md)). Num gerador qualquer, use AAD com marca na fita ([engine.hpp](../../include/qf/engine.hpp)) ou *bump* nos poucos fatores da PCA.
- **Correlação:** *bump* direcionado.
- **2ª ordem (Gamma / cross-gamma):** a exposição de CVA contém a função `max(V - C, 0)`, cuja 1ª derivada *pathwise* é um degrau (`0` ou `1`) e cuja **2ª derivada *pathwise*** é uma delta de Dirac (`0` quase sempre e singular na quina). Por isso, **não se deve aplicar AAD-sobre-AAD puro** em `max(V - C, 0)`. A prática robusta de mercado é ***bump-on-AAD*** (diferenças finitas sobre os deltas obtidos por AAD com as mesmas sementes) ou suavização controlada do payoff.

### 5.4 Cuidado com descontinuidades do CSA no AAD (MTA e *rounding*)

Regras como **MTA** e **rounding** introduzem degraus no colateral em função de `V`. A derivada *pathwise* ignora saltos pontuais — e, nos experimentos com MTA relevante, **o viés pode ser substancial** mesmo quando o delta do cenário sem MTA e com *threshold* bate perfeitamente.

Além disso, um **bump minúsculo (ex.: `1e-6`) pode enganar**: quase nenhum caminho cruza o limiar do MTA, fazendo o bump concordar falsamente com a derivada *pathwise* enviesada. A validação deve sempre usar choques realistas (ex.: **1 a 10 bp**) e múltiplas sementes.

Recomenda-se validar separadamente os seguintes regimes contra *bump & revalue* com **Common Random Numbers (CRN)**:

1. Netting set **sem CSA** (deve bater com precisão alta);
2. CSA com **threshold apenas** (contínuo por partes — comportamento liso);
3. CSA com **MTA e/ou rounding** — duas abordagens eficazes para o MTA:
   - **Método de fronteira (`MtaMethod::Boundary`):** mantém o **preço exato** (sem suavizar a simulação) e adiciona analiticamente a contribuição da travessia do limiar de MTA na média das derivadas: `K_w(s*) · [XVA(abaixo) - XVA(acima)] · ds*`, aplicável simultaneamente a CVA, DVA, FVA (com CSA) e ColVA.
   - **Fallback seletivo por *bump*:** nos poucos netting sets com MTA alto e/ou `rounding > 0`, executar diferenças finitas diretamente (viável dado o baixo custo do motor em *streaming*).

---

## 6. Decisões tecnológicas

### 6.1 Comparativo de stacks para o motor numérico

| Critério | AD manual em Python puro | Framework AD em Python (JAX / PyTorch) | Kernel C++ + AD (próprio ou lib madura) |
|---|---|---|---|
| **Desempenho** | Inviável (overhead de interpretador/GC) | Bom quando 100% vetorizado em tensores | Máximo (controle de cache, SIMD, zero overhead) |
| **Controle de RAM (HJM + CSA diário)** | Inviável | Requer `batching` + `lax.scan` + `checkpointing` | Explícito (`O(1)` em caminhos com marca/streaming) |
| **Precisão numérica** | `float64` | Exige habilitar `float64` explicitamente (`x64`) | `float64` nativo |
| **Workers efêmeros** | — | Tempo de compilação JIT/XLA pode pesar em jobs curtos | Arranque instantâneo |
| **Curva de aprendizado** | — | Menor (mantém paradigma funcional em Python) | Maior (fronteira Python↔C++, templates, build) |
| **Reuso futuro da lib oficial C++** | — | Distante (stacks separadas) | Natural (mesma linguagem para fallback/fluxos) |

> **Recomendação geral:** evitar AD artesanal em Python puro. Se o time priorizar velocidade máxima, controle estrito de memória e integração futura com precificadores oficiais C++, adotar **núcleo C++ fino exposto ao Python** (via `nanobind` ou `pybind11`), mantendo toda a orquestração e o contrato `.proto` na camada superior.

### 6.2 Fita própria vs biblioteca de AD madura

- **Implementação própria minimalista** (como [tape.hpp](../../include/aad/tape.hpp) e [number.hpp](../../include/aad/number.hpp)): excelente para estudo, prototipagem e validação conceitual.
- **Produção com risco operacional reduzido:** avaliar bibliotecas maduras de AD em C++ (como **CoDiPack**, **XAD** ou **AADC**, conforme requisitos de licença e suporte), que já trazem alocação em blocos fixos, otimizações de memória/vetorização e reduzem a dependência de um único especialista (*bus factor*).

---

## 7. Roteiro de implementação e critérios de aceite

Cada fase tem um entregável verificável e só avança após cumprir seu critério de saída (*go/no-go*).

| Fase | Escopo | Critério de aceite |
|---|---|---|
| **0. Baseline e profiling** | Medir a calculadora atual decompondo tempo e RAM em: leitura/conversão, simulação, precificação, CR01/FTP01, deltas/vegas numéricos e CSA. | Tabela de onde realmente está cada % do custo; seleção de 1–2 netting sets representativos (com e sem CSA). |
| **1. Streaming + kernel compilado (`double`)** | Implementar compilação pré-MC, processamento em lotes/streaming (com antithetic), Cholesky filtrada nos RFs ativos e kernels *Fast Path* para os produtos dominantes. | Mesmo PV(`t = 0`), martingal `E[D·V] = V(0)`, perfis EPE/ENE/PFE batendo com o baseline dentro do erro MC; queda comprovada de RAM (cálculo integral sem explosão de memória). |
| **2. Sensibilidades em 3 camadas** | CR01/FTP01 pós-simulação + adjoint híbrido analítico para `f_0` e `S_0` (e/ou AD via lib madura). | Deltas de curva e spot batendo com *bump & revalue* com CRN em netting sets sem CSA e com threshold; medição real do *speedup* (incluindo conversão de entrada no cronômetro). |
| **3. CSA completo e Fallback** | Suporte a frequências diária, semanal, quinzenal e mensal, trades vencendo no `MPOR`, MTA/rounding e roteamento para biblioteca oficial nos produtos não cobertos. | Convergência ao refinar a grade; análise documentada de desvios AAD vs bump em CSAs com MTA; 100% do portfólio elegível sem bloqueio de novos produtos. |
| **4. *Shadow run* e validação** | Execução paralela em lotes históricos/reais comparando saída `.proto` legada vs nova. | Relatório de reconciliação (PV, EPE, PFE, CVA, FVA, CR01, FTP01, DV01, deltas FX/Eq/Cmdty) aprovado por Risco/Validação. |
| **5. Governança e operação** | Integração em CI com testes determinísticos, *runbook* de diagnóstico (`--dump-path`) e documentação de onboarding. | Qualquer membro da equipe consegue rodar os testes, reproduzir um caminho específico e acionar fallback de produto. |

### Testes de especificação sugeridos (aproveitáveis deste repositório)

| Propriedade | Referência no repositório |
|---|---|
| CVA/DVA/FCA/FBA passo a passo | `exemplo_a_mao` ([docs/conceitos/exemplo_a_mao.md](../conceitos/exemplo_a_mao.md)) |
| Martingal `E[1/B(t)] = P(0,t)` e `E[P(t,T)/B(t)] = P(0,T)` | `tests/test_hjm.cpp`, `tests/test_hjm_mf.cpp` |
| Equivalência HJM × Hull-White e fórmula fechada de EPE | `tests/test_hjm_mf.cpp`, `tests/test_xva.cpp` |
| Netting, trades espelhados, trades vencendo no MPOR | `tests/test_xva.cpp` |
| CSA (perfeito, threshold infinito, MTA, MPOR) | `tests/test_xva.cpp` |
| AAD × diferenças finitas com CRN | `tests/test_main.cpp`, `tests/test_xasset.cpp` |
| WWR e CR01 sem resimular | `tests/test_wwr.cpp` |

---

## 8. Resultados medidos no protótipo de referência (`generic_mc.hpp`)

Medições obtidas em **Release (16 threads)** no motor genérico dirigido por metadados ([generic_mc.hpp](../../include/qf/xasset/generic_mc.hpp)), com dados e carteiras sintéticas, incluindo o tempo de compilação dos trades no cronômetro.

### 8.1 Escala e comparação entre métodos de sensibilidade

Cenário de escala: **25 anos, 5.000 cenários (antithetic), 5 curvas HJM (tenor mensal de 21 du), 40 ativos spot, 100 trades e 1.817 deltas** (um cubo completo ocuparia **~34 GB** apenas para as variáveis de mercado).

| Configuração | Só XVA | Adjoint Híbrido (todos os deltas) | AAD na fita completa | Bump (projetado) |
|---|---:|---:|---:|---:|
| **CVA + FVA** (protótipo inicial) | 1,56 s | **3,1 s** (2,0×) · **27 MB** | 81 s · 1,7 GB | ~1h35 |
| **CVA + DVA + FVA (CSA + reuso) + ColVA** | 1,96 s | **5,3 s** (2,7×) · **30 MB** | — | ~2h |

Observações principais:

- O **adjoint híbrido** manteve custo de **2,0× a 2,7×** o cálculo puro e **~30 MB de RAM** para 1.817 deltas simultâneos — cerca de **26× mais rápido** e **63× menos memória** que a fita completa na mesma medição de CVA+FVA.
- No cenário padrão de validação (5 anos, 2.000 cenários, 184 deltas, 4 XVAs), o tempo foi de **0,026 s** (só XVA) vs **0,055 s / 7 MB** (híbrido) vs **9,5 s** (bump projetado).
- Precisão validada contra fita completa (`~1e-13`) e contra bump com CRN (`< 1e-5` nos regimes sem MTA); na escala de 25 anos, a conferência por bump foi amostral (4 fatores).

### 8.2 Efeito da correção de fronteira no MTA (`MtaMethod::Boundary`)

Em um caso com **MTA alto** (ex.: swap de 10M, *threshold* de 50k, MTA de 200k–500k), a derivada *pathwise* diverge fortemente do bump (de 1 a 10 bp) nas medidas afetadas pelo colateral. Com o termo de fronteira (`MtaMethod::Boundary`), o erro cai para o nível do ruído amostral mantendo o preço exato:

- **DVA (exemplo medido com MTA alto):** `6,73` sem correção → **`2,68`** com `Boundary`, contra **`2,65`** no bump.
- **CVA (antes da correção, apenas como ilustração da magnitude do viés):** com MTA de 200k, `-12,37` (pathwise) vs `-7,85` (bump 5 bp); com MTA de 500k, `-24,45` (pathwise) vs `-17,43` (bump 5 bp).

### 8.3 Limites conhecidos do protótipo

- Mercado e carteira são sintéticos (mix de swaps, forwards e opções).
- Largura de balde fixa em 1 mês (21 dias úteis).
- Na grade mensal com CSA, incluem-se datas `t - MPOR` (600 nós em 25 anos), mas a chamada de margem é avaliada uma vez por mês; para margem mais frequente utiliza-se `GridKind::FromCsa`, que roda na frequência do CSA (diária, semanal, quinzenal ou mensal).
- O **MVA** ([mva.md](../conceitos/mva.md)) usa um perfil de margem informado por fora e não entra nesta medição. A **vega** tem medição própria em 8.4 e não entra na tabela 8.1.
- Sensibilidade à correlação não está implementada.

### 8.4 Vega (`GenericConfig::vega`)

Cenário de 25 anos e 5.000 cenários da tabela 8.1:

| | Tempo | × só XVA | Pico de RAM |
|---|---:|---:|---:|
| Só XVA | 1,99 s | 1,0 | |
| Híbrido, só deltas | 4,78 s | 2,4 | 32 MB |
| Híbrido, deltas + 3.306 vegas | 8,83 s | **4,4** | 49 MB |
| Bump de 11 fatores PCA + 17 spots (projetado, sem os deltas) | 114 s | 57 | |

Na carteira padrão (5 anos), o híbrido bate com a fita em `2e-15` e com o bump em `1,5e-5` da maior vega. Com MTA, a vega sem o termo de fronteira erra por um fator de 2 a 3: ver a [seção 6 do adjoint híbrido](../conceitos/adjoint_hibrido.md).

---

### 8.5 Resumo reproduzível

Um comando refaz as tabelas abaixo ([benchmark_resumo.py](../../tools/benchmark_resumo.py)). Os cenários diferem um pouco dos de 8.1 e 8.4: aqui entram também o MVA e o KVA.

```powershell
py tools/benchmark_resumo.py --saida out/benchmark.md
```

Medido em 02/01/2027, com 16 threads. Processador: Intel64 Family 6 Model 186 Stepping 2, GenuineIntel.

**Tempo e memória**

|  | 5 anos, mensal | 2 anos, diária | 25 anos, mensal, grande |
| --- | ---: | ---: | ---: |
| Cenários | 2.000 | 2.000 | 5.000 |
| Trades | 20 | 20 | 100 |
| Deltas | 184 | 76 | 1.817 |
| Vegas | 299 | 119 | 3.306 |
| Só os VAs | 0,031 s | 0,111 s | 3,1 s |
| VAs + todos os deltas | 0,061 s (2,0×) | 0,270 s (2,4×) | 7,5 s (2,4×) |
| VAs + deltas + vegas | 0,080 s (2,6×) | 0,316 s (2,9×) | 11,4 s (3,6×) |
| Bump de todos os deltas, projetado | 11,6 s | 24,6 s | 3,3 h |
| Ganho nos deltas | 190× | 91× | 1.569× |
| Pico de RAM, com deltas e vegas | 10 MB | 16 MB | 55 MB |
| Maior diferença contra o bump | 2e-08 (12 fatores) | 5e-07 (8 fatores) | 2e-06 (2 fatores) |

**Valores, em R$ (± 1 erro padrão)**

|  | 5 anos, mensal | 2 anos, diária | 25 anos, mensal, grande |
| --- | ---: | ---: | ---: |
| CVA | 170.846 ± 449 | 81.631 ± 697 | 2.408.015 ± 14.413 |
| − DVA | -18.294 ± 280 | -15.984 ± 328 | -1.590.424 ± 15.425 |
| FVA | 113.041 ± 269 | 50.823 ± 313 | 837.902 ± 5.478 |
| ColVA | 3.258 ± 96 | 934 ± 27 | 101.642 ± 400 |
| MVA | 505.867 | 338.368 | 727.718 |
| **Total** | 774.719 | 455.771 | 2.484.853 |
| KVA (fora do total) | 256.055 | 74.835 | 13.728.301 |

- Carteira e mercado inventados, com CSA (threshold), reuso do colateral e margem inicial. O KVA usa a EPE como exposição.
- Entre parênteses: quantas vezes o tempo de calcular só os VAs. A compilação dos trades está incluída.
- O bump é projetado: poucos fatores medidos, multiplicados pelo número de deltas. O pico de RAM é o do processo inteiro.
- Diferença contra o bump: sobre o maior delta da medida na amostra. Os mesmos cenários nos dois lados.

O ganho é contra a **reprecificação completa de cada fator**, sem nenhuma otimização. Um sistema que já evita parte dessas contas ganha menos.

---

## Anexo A. Protocolo para comparar benchmarks e protótipos

Ao avaliar ganhos de desempenho de qualquer prova de conceito (interna ou externa), compare sempre nas mesmas condições:

1. **Modelo e dimensionalidade:** HJM multifator com os mesmos fatores de PCA e número de tenors (e não um modelo 1F simplificado).
2. **Grade e caminhos:** mesmo `N_caminhos` e mesma grade (mensal × diária para CSA diário), incluindo o mesmo método de redução de variância.
3. **Escopo de risco:** quantos fatores de risco efetivos estão incluídos (ex.: apenas uma curva vs todas as curvas + FX + ações + commodities + curvas derivadas por spread).
4. **Realismo contratual:** presença de fixings de trades em andamento, cupons periódicos, amortizações e CSA real (threshold, MTA, rounding, MPOR).
5. **Tempo total medido:** incluir no cronômetro a conversão/compilação do `.proto` até a geração das métricas finais.
6. **Cálculo de 2ª ordem:** confirmar explicitamente se o Gamma/cross-gamma usa *bump-on-AAD* ou payoff suavizado (e não derivada 2ª *pathwise* ingênua sobre `max(V - C, 0)`).
7. **Execução:** número de threads, hardware utilizado e pico de memória RSS durante o cálculo.
