# AAD + Monte Carlo em C++

## O núcleo em 15 minutos

O repositório tem um **motor de XVA** e, em volta dele, muito material de estudo. Para entender só o motor:

1. **O que é motor e o que não é** (3 min): [recorte_producao.md](docs/arquitetura/recorte_producao.md).
2. **A conta à mão** (5 min): os passos 1 a 3 de [exemplo_a_mao.md](docs/conceitos/exemplo_a_mao.md).
3. **Uma carteira inventada, calculada e conferida** (2 min, depois de [compilar](#build-e-execução)):

```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --saida out/exemplo
```

```powershell
.\build\Release\comparar_referencia.exe out/exemplo data/carteira_exemplo
```

4. **O código** (5 min), nesta ordem, em `include/qf/xasset/gmc/`: `trades.hpp` (o que entra), `results.hpp` (o que sai) e `engine_run.hpp` (a simulação, do começo ao fim).

Tempo e memória, com uma tabela pronta: `py tools/benchmark_resumo.py`.

## A biblioteca

Biblioteca didática, header-only, de **AAD (Adjoint Algorithmic Differentiation)** com **Monte Carlo**:

- **Modelos:** Hull-White 1F (taxa curta, simulação exata), GBM (ação / câmbio) e um **gerador multifator BRL** (DI, cupom de IPCA, cupom cambial, USDBRL e IPCA correlacionados, com Cholesky).
- **Produtos:** swap, cap, call/put europeia, asiática aritmética, NDF e os swaps **DI x Pré, DI x IPCA e DI x USD**.
- **XVA:** curvas de crédito e de funding, **portfólio** de netting sets, CSA do netting set ou **por trade**, trades em andamento, **CVA, DVA e FVA** (FCA/FBA, com o funding compensado no líquido do livro).
- **Sensibilidades:** todas numa passada só, com memória **constante** no número de caminhos.

Cada resultado é conferido de três formas: fórmula fechada (quando existe), AAD sobre a fórmula fechada e bump & revalue com os mesmos números aleatórios.

## Por onde começar

**Comece por [docs/README.md](docs/README.md)**: ele organiza a documentação por assunto (`docs/conceitos/` e `docs/arquitetura/`), traz as trilhas de leitura, a notação e um glossário PT ↔ EN. Para XVA, o primeiro passo é [docs/conceitos/exemplo_a_mao.md](docs/conceitos/exemplo_a_mao.md) (`exemplo_a_mao`).

### Conceitos (`docs/conceitos/`)
- **AAD e sensibilidades:** [aad.md](docs/conceitos/aad.md) · [memoria_aad_mc.md](docs/conceitos/memoria_aad_mc.md) · [adjoint_hibrido.md](docs/conceitos/adjoint_hibrido.md)
- **Modelos e dados:** [modelos_e_produtos.md](docs/conceitos/modelos_e_produtos.md) · [taxas_flutuantes.md](docs/conceitos/taxas_flutuantes.md) · [cap_floor.md](docs/conceitos/cap_floor.md) · [opcoes_de_cambio.md](docs/conceitos/opcoes_de_cambio.md) · [barreiras.md](docs/conceitos/barreiras.md) · [lookback.md](docs/conceitos/lookback.md) · [americana.md](docs/conceitos/americana.md) · [cds.md](docs/conceitos/cds.md) · [multifator_brl.md](docs/conceitos/multifator_brl.md) · [calibracao_e_medidas.md](docs/conceitos/calibracao_e_medidas.md) · [calibracao_hjm.md](docs/conceitos/calibracao_hjm.md) · [moedas_sem_curva.md](docs/conceitos/moedas_sem_curva.md) · [hjm_multifator_vs_hull_white.md](docs/conceitos/hjm_multifator_vs_hull_white.md)
- **Dólar e commodities:** [ptax_e_fixings.md](docs/conceitos/ptax_e_fixings.md) · [commodities.md](docs/conceitos/commodities.md) · [smile.md](docs/conceitos/smile.md) · [asiaticas.md](docs/conceitos/asiaticas.md) · [moedas_sem_curva.md](docs/conceitos/moedas_sem_curva.md)
- **XVA, crédito e CSA:** [exemplo_a_mao.md](docs/conceitos/exemplo_a_mao.md) · [credito_csa_xva.md](docs/conceitos/credito_csa_xva.md) · [theta_no_explain.md](docs/conceitos/theta_no_explain.md)

### Arquitetura e replicação (`docs/arquitetura/`)
- [guia_hjm_mensal.md](docs/arquitetura/guia_hjm_mensal.md): HJM, grade mensal, MPOR, RAM e ordem de implementação.
- [arquitetura_xva_aad_producao.md](docs/arquitetura/arquitetura_xva_aad_producao.md): arquitetura de referência para XVA multi-ativo com HJM, GBM e AAD.
- [explain_diario.md](docs/arquitetura/explain_diario.md): explain de um dia para o outro, slippage, armazenamento diário e dashboards.
- [cotacao_intraday.md](docs/arquitetura/cotacao_intraday.md): XVA incremental de trades novos, percentis do FVA, aprovação do trader e curvas da ANBIMA.
- [fila_de_calculo.md](docs/arquitetura/fila_de_calculo.md): site e calculadora separados por uma fila, mensagens, quedas e RabbitMQ.
- [swaps_e_curvas_reais.md](docs/arquitetura/swaps_e_curvas_reais.md): swaps com cronograma de fluxos, curvas reais da B3 e 15 casos de teste.
- [memoria_de_calculo.md](docs/arquitetura/memoria_de_calculo.md): Excel com fórmulas que refaz o XVA de um netting set, para a auditoria (`tools/memoria.py`).
- [fva_por_ftp.md](docs/arquitetura/fva_por_ftp.md): FVA para várias curvas de FTP sem nova simulação (`tools/ftp.py` e aba FTP).
- [banco_sqlite.md](docs/arquitetura/banco_sqlite.md): carga dos CSVs diários num SQLite, consultas e dashboards ao vivo.

Depois, leia o código nesta ordem: `tape.hpp` → `number.hpp` → `engine.hpp` (função `mc_aad`) → `hull_white.hpp`.

### O que é motor e o que é estudo

A lista completa, com a validação e os limites, está em [recorte_producao.md](docs/arquitetura/recorte_producao.md).

- **Motor:** `include/qf/xasset/generic_mc.hpp`, a porta de entrada, e as partes em `gmc/`. É o que `calcular_carteira`, `demo_carteiras`, `demo_quote` e `demo_generic_mc` usam. `explain.hpp` e `book_io/` rodam em cima dele.
- **Apoio do motor:** alguns headers fora de `gmc/`, como `netting.hpp` (CSA), `scenarios.hpp`, `market.hpp`, `brl_swaps.hpp` e as fórmulas de barreira, lookback e americana. Não são legado: sem eles o motor não compila.
- **Trilha didática:** `qf/models/`, `qf/products/`, `qf/engine.hpp`, `xasset/xva.hpp`, `hjm.hpp` e `wwr.hpp`. São os modelos dos primeiros capítulos, e alguns servem de referência nos testes. Nenhum programa do motor depende deles.
- **Nos dois papéis:** `hjm_mf.hpp` é capítulo de estudo e também a base da calibração (`hjm_calibration.hpp`).

## Estrutura

```
include/
├── aad/
│   ├── tape.hpp           fita: nós de 40 B, marca, propagação reversa
│   ├── number.hpp         aad::Number: operadores e funções que gravam na fita
│   └── gradient.hpp       aad::gradient(f, x) para qualquer lambda genérico
└── qf/
    ├── rng.hpp            xoshiro256** + inversa da normal, semente por caminho
    ├── scenario.hpp       contrato produto <-> modelo (SampleDef / Sample)
    ├── curve.hpp          curva zero (cada vértice vira entrada do AAD)
    ├── engine.hpp         mc_price / mc_aad / mc_fd, com threads
    ├── analytic.hpp       fórmulas fechadas templated (swap, cap HW, BS, NDF)
    ├── models/            hull_white.hpp, gbm.hpp
    ├── products/          rates.hpp (swap, cap), equity_fx.hpp (europeia, asiática, NDF)
    └── xasset/            multifator BRL: market, scenarios (gerador + cubo), brl_swaps, engine,
                           data (CSV), calibration (historica + implicita), exposure (EE, PFE),
                           credit (hazard, CDS, funding), netting (Trade, Csa, NettingSet, Portfolio), xva (CVA, FVA),
                           hjm (HJM gaussiano 1F com drift discreto), hjm_mf (HJM multifator Musiela + PCA, HW multifator markoviano), hull_white_vol (Hull-White como vol do HJM, a partir da PCA), hjm_calibration (história + opções -> vols e correlações do generic_mc), currency (moeda sem curva: taxa implícita no termo), commodity (commodity em dólar, liquidada em reais), smile (vol por strike), barrier_formula e barrier_smile (barreira: reflexão e vanna-volga), lookback_formula, american_formula, cds (CDS de um nome: curva de hazard e spread justo), wwr (intensidade estocástica, CVA com WWR), generic_mc (Monte Carlo dirigido por metadados: híbrido x fita x bump, deltas e vegas; docs/arquitetura/arquitetura_xva_aad_producao.md; é só a porta de entrada, o código está em gmc/), generic_mc_sample (mercado e carteira sintéticos), book_io/ (lê, confere e compara uma carteira em CSVs), views (fluxos, estresse e XVA por período), wrong_way (perda no default e CVA por salto do dólar), explain e explain_sample (explain diário e carteiras sintéticas)
        └── gmc/           as partes do generic_mc, um arquivo por assunto (nenhum passa de 500 linhas):
                           market, trades, config (o que entra), builders (trades numa linha), results e spreads (o que sai),
                           engine (a classe: interface e índice do resto), engine_types, engine_work, engine_tape (fita),
                           engine_worlds (defaults de terceiros), engine_compile e engine_compile_trades, engine_vol e engine_fixings (variâncias),
                           engine_simulation, engine_price, engine_asian, engine_commodity, engine_path_options (barreira, lookback, americana),
                           engine_exposure (CSA e perfis), capital (KVA), engine_adjoint, engine_run
apps/                      demo_swap, demo_cap, demo_options, demo_ndf, demo_memory, demo_brl, demo_calibration, demo_xva, exemplo_a_mao, demo_hjm, demo_modelos, demo_generic_mc, demo_hull_white, calibrar_mercado (gera o mercado_*.txt calibrado), demo_moedas, demo_carteiras, demo_memoria (chamado por tools/memoria.py), demo_quote (chamado por tools/xva_quotes.py), calcular_carteira, agrupar_carteira e comparar_referencia (carteira em CSVs; docs/integracao/)
tools/                     fetch_market_data.ps1 (download), build_market_data.cpp (brutos -> CSV mensal), benchmark_resumo.py (tabela de tempo e memória), plot_xva.py + xva_report_template.html (JSON do demo_generic_mc -> relatório HTML), mercado_b3.py (curvas da B3), vol_sofr.py (vol própria da SOFR, de curvas diárias), vertices.py (DV01 por vértice), casos_swaps.py (casos de teste), memoria.py + xlsx.py (memória de cálculo em Excel), ftp.py (FVA para várias curvas de FTP), bolsa.py + estimar_betas.py (exposição do XVA a IBOV e S&P), demo.py (demonstração do portal com dados inventados), xva_portal.py (todas as telas num endereço), xva_dashboards.py + web/ (armazenamento do demo_carteiras -> dashboards), integracao/ (peças e exemplo de adapter, lote de casos)
data/                      market_history.csv (61 meses reais), mercado_*.txt e b3_vertices_*.csv (curvas da B3), casos_swaps.* (15 swaps fictícios), implied_vols_ilustrativo.csv,
                           credit_spreads_ilustrativo.csv, commodities_ilustrativo.csv, moedas_ilustrativo.csv, fixings_ilustrativo.csv, cds_ilustrativo.csv e smile_ilustrativo.csv (inventados), raw/ (brutos)
tests/                     test_main.cpp (26 checagens), test_xasset.cpp (24), test_calibration.cpp (27)
                           test_xva.cpp (49), test_hjm.cpp (11), test_hjm_mf.cpp (11), test_wwr.cpp (6), test_generic_mc.cpp (141, em 3 partes: base, estresse e vega), test_explain.cpp (28), test_explain_commodity.cpp (20), test_quote.cpp (13), test_pfe.cpp (19), test_csa.cpp (45), test_commodity.cpp (51), test_smile.cpp (18), test_cap_floor.cpp (21), test_fx_options.cpp (11), test_barrier.cpp (15), test_lookback.cpp (18), test_american.cpp (16), test_cds.cpp (16), test_asian_rates.cpp (3), test_hull_white_vol.cpp (10), test_hjm_calibration.cpp (21), test_fx.cpp (21), test_float.cpp (13), test_sofr_vol.cpp (12), test_swaps.cpp (7), test_views.cpp (13), test_wrong_way.cpp (10), test_kva.cpp (27), test_mva.cpp (22), test_asian.cpp (15), test_extinguisher.cpp (22), test_xva_quotes.py (101), test_csa.py + csa_form.js (53), test_commodity.py + commodity_form.js (48), test_cap_floor.py + cap_floor_form.js (18), test_fx_options.py + fx_option_form.js (55), test_cds.py + cds_form.js (26), test_xva_db.py (56), jump_view.js, test_carteira.py (157), test_memoria.py (22), test_vertices.py (16), test_vol_sofr.py (11), test_bolsa.py (25) e test_xva_portal.py (20), test_fila.py (38), via ctest; o exemplo_a_mao também roda no ctest
docs/
├── README.md              índice, trilhas, notação e glossário
├── conceitos/             teoria e intuição (XVA, AAD, adjoint híbrido, HJM, calibração)
└── arquitetura/           guias de engenharia e arquitetura de referência
```

## Dados

As curvas da B3 (`mercado_*.txt`, `b3_vertices_*.csv`) e os arquivos brutos (`data/raw/`) **não vêm no repositório**. Sem as curvas, o CMake desliga cinco testes e avisa. Para baixar da fonte:

```powershell
py tools/mercado_b3.py 2026-12-23
```

Depois, rode o `cmake` de novo. Os arquivos `*_ilustrativo.csv` são inventados.

## Build e execução

No VSCode: **CMake: Select Variant → Release**, depois **F7**. Pelo terminal:

```bash
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```bash
cmake --build build --config Release
```

```bash
ctest --test-dir build -C Release --output-on-failure
```

```bash
build/Release/demo_swap.exe 200000
```

O argumento opcional de cada demo é o número de caminhos.

### Todas as telas num lugar só

```powershell
py tools/xva_portal.py --open
```

Abre a página inicial, com carteira, explain, cotação, aprovação do FVA, histórico de cotações e os relatórios que existirem em `out/`. O menu do topo aparece em todas as telas. **Carteira** abre Sensibilidades e Explain; **Cotação** abre Nova cotação, Aprovação do FVA, Histórico de cotações e Excluir cotações ([perfil admin](docs/arquitetura/cotacao_intraday.md#excluir-cotações-perfil-admin)). O botão no canto (sol ou lua) troca entre claro e escuro; até ser usado, vale o modo do sistema, e a escolha fica no navegador. O terminal mostra também um link só para o Sales, que não dá acesso ao resto. Para o banco da carteira e do explain, veja [Dashboards diários](#dashboards-diários-carteira-e-explain) abaixo.

Cada tela também roda sozinha, como descrito a seguir. Não deixe `xva_portal.py` e `xva_quotes.py` abertos ao mesmo tempo sobre a mesma pasta: os dois numerariam as mesmas cotações.

### Relatório interativo de XVA

O `demo_generic_mc` grava os resultados em JSON, e um script (Python 3, só biblioteca padrão) gera um HTML único, que abre sem servidor e sem internet:

```powershell
.\build\Release\demo_generic_mc.exe --csa mta --vega --export out/xva_report.json
```

```powershell
py tools/plot_xva.py out/xva_report.json --open
```

Tem cascata de XVA, exposição com e sem CSA, deltas, vegas, CR01/FTP01 e a validação contra bump. Para acrescentar um cenário isolado, exporte-o com `--export-path ID out/path.json` e passe os dois arquivos ao script. Os números já saem em R$ por +1 bp (curvas e spreads) ou por +1% (spots e vols).

### Calcular a sua carteira

```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --saida out/exemplo
.\build\Release\comparar_referencia.exe out/exemplo data/carteira_exemplo
```

A carteira é uma pasta de CSVs. O programa confere tudo antes de calcular, e o segundo compara com os números de outro sistema. Formato: [formato_da_carteira.md](docs/integracao/formato_da_carteira.md). Para converter dados de outro sistema: [guia_de_adapters.md](docs/integracao/guia_de_adapters.md).

### Dashboards diários: carteira e explain

```powershell
.\build\Release\demo_carteiras.exe --store out/xva_store
```

Com commodities, PTAX e preços oficiais (arquivos inventados; [commodities.md](docs/conceitos/commodities.md), [ptax_e_fixings.md](docs/conceitos/ptax_e_fixings.md)):

```powershell
.\build\Release\demo_carteiras.exe --store out/xva_store --commodities data/commodities_ilustrativo.csv --fixings data/fixings_ilustrativo.csv
```

```powershell
py tools/xva_dashboards.py out/xva_store --open
```

Gera `out/carteira.html` (VAs, sensibilidades, limites, fluxos futuros, estresse e XVA no tempo, por carteira ou no total; [visoes_carteira.md](docs/arquitetura/visoes_carteira.md)) e `out/explain.html` (variação do dia por mercado, posição, PD e rating, e slippage do hedge). Como funciona e como adaptar: [explain_diario.md](docs/arquitetura/explain_diario.md).

Para histórico longo, carregue num SQLite e abra as telas ao vivo ([banco_sqlite.md](docs/arquitetura/banco_sqlite.md)):

```powershell
py tools/xva_db.py load out/xva_store
```

```powershell
py tools/xva_dashboards.py out/xva.db --serve --open
```

## Resultados (16 threads, Release)

| demo | AAD (todas as sens) | bump & revalue | fita com marca | fita sem marca |
|---|---|---|---|---|
| swap 10y semestral, 200k caminhos | 3,1× o preço | 19,6× | 40 MB | ~4,6 GB |
| cap 1y–10y trimestral, 200k caminhos | 3,0× | 17,6× | 40 MB | ~8,5 GB |
| asiática 12 fixings, 500k caminhos | 2,5× | 8,1× | 40 MB | ~1,2 GB |
| DI x IPCA fwd 1y–5y, 50k caminhos, 39 parâmetros | 4,3× | 81× | 40 MB | ~3,9 GB |

Os 40 MB são quase só a reserva inicial (2,5 MB por fita × 16 threads), e cada caminho usa poucos KB.

## Exercícios sugeridos

Mais ou menos em ordem de dificuldade:

1. **Digital suavizada:** implemente uma digital `1{S>K}` e veja o AAD dar delta zero. Depois suavize com um call spread e compare com o bump.
2. **Swaption europeia no HW:** o payoff é `(Σ τ (L - K) P)^+` no início do swap. Confira com Jamshidian.
3. **Curvas de desconto e projeção separadas** (multi-curva): as entradas do AAD dobram, e o custo do AAD continua o mesmo.
4. **Perfil de exposição:** feito no capítulo 6 (`netting_set_profile`). Como exercício, refaça-o para um swap com fluxos periódicos, em que `mtm` precisa excluir os fluxos já pagos.
5. **CVA com AAD:** agregue `CVA = LGD Σ EPE(t_k) ΔPD_k` dentro do payoff e derive só o escalar final. São todas as sensibilidades de CVA ao mercado numa propagação (exercício 7 do capítulo 6).
6. **Fita em blocos:** troque o `std::vector<Node>` por uma lista de blocos fixos e meça o pico de memória.
7. **Sobol + Brownian bridge** no lugar do xoshiro: o `inverse_normal` já está pronto para isso.
