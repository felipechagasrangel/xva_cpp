# Documentação: XVA, AAD e Arquitetura

A documentação está dividida em três pastas por propósito:

- **`conceitos/`** — teoria, matemática e intuição com exemplos à mão.
- **`arquitetura/`** — guias de estruturação, memória, escala e decisões técnicas.
- **`integracao/`** — como ligar dados reais: formato dos arquivos, adapters e tarefas.

---

## Mapa por assunto

Os números entre parênteses são os dos capítulos citados nas trilhas e no glossário (`06 §3` é a seção 3 de `credito_csa_xva.md`).

### XVA: o que é e como se calcula

| Arquivo | Tema |
|---|---|
| [exemplo_a_mao.md](conceitos/exemplo_a_mao.md) (07) | XVA inteiro à mão em 4 cenários e 3 datas (`exemplo_a_mao`) |
| [credito_csa_xva.md](conceitos/credito_csa_xva.md) (06) | Crédito, netting set, CSA, CVA, DVA, FCA/FBA e portfólio |
| [theta_no_explain.md](conceitos/theta_no_explain.md) | O que é passagem do tempo no explain, por que a curva rola, e um dia refeito à mão |
| [kva.md](conceitos/kva.md) | KVA: da exposição ao capital de contraparte e de CVA, com exemplo à mão |
| [mva.md](conceitos/mva.md) | MVA: margem inicial e margem de variação, a conta à mão, e como o perfil é lido |
| [salto_cambio_default.md](conceitos/salto_cambio_default.md) | wrong-way risk com o dólar: salto do câmbio no default, com e sem CSA, no extinguisher, e quanto se perde se o cliente quebrar hoje |
| [fva_por_ftp.md](arquitetura/fva_por_ftp.md) | FVA para várias curvas de FTP sem nova simulação: o que gravar por netting set e quando a matriz de preços é necessária |

### Curvas, modelo e calibração

| Arquivo | Tema |
|---|---|
| [modelos_e_produtos.md](conceitos/modelos_e_produtos.md) (03) | Hull-White 1F, GBM e separação produto × modelo |
| [multifator_brl.md](conceitos/multifator_brl.md) (04) | Gerador multifator BRL, cubo de cenários, ajuste quanto e Jensen |
| [guia_hjm_mensal.md](arquitetura/guia_hjm_mensal.md) (08) | HJM em grade mensal até 25 anos: discretização, MPOR, RAM e testes |
| [hjm_multifator_vs_hull_white.md](conceitos/hjm_multifator_vs_hull_white.md) (09) | HJM 3F (Musiela/PCA) × HW markoviano, CR01/FTP01, AMC, MVA, WWR |
| [vol_hull_white.md](conceitos/vol_hull_white.md) | Hull-White como formato de vol do HJM: conversão da PCA, efeito no XVA, vega por parâmetro e quando vale a pena |
| [calibracao_e_medidas.md](conceitos/calibracao_e_medidas.md) (05) | Dados reais, medida real (PFE) × neutra ao risco (XVA), calibração |
| [calibracao_hjm.md](conceitos/calibracao_hjm.md) | Calibração do Monte Carlo HJM: PCA, nível da vol pelas opções, câmbio, vega por cotação |

### Produtos

| Arquivo | Tema |
|---|---|
| [taxas_flutuantes.md](conceitos/taxas_flutuantes.md) | CDI e SOFR diários numa grade mensal, SOFR 1D × Term SOFR e o que muda no XVA |
| [cap_floor.md](conceitos/cap_floor.md) | Cap e floor de CDI, SOFR 1D e Term SOFR: fórmula exata no HJM, efeito no XVA, como replicar sem AAD e o que a grade mensal não vê |
| [opcoes_de_cambio.md](conceitos/opcoes_de_cambio.md) | Call, put, collar, spread e digital: montagem, por que `N(d2)` erra com smile e quanto a vol dos juros pesa na opção longa |
| [barreiras.md](conceitos/barreiras.md) | Knock-in e knock-out: reflexão, ponte browniana na grade mensal, probabilidade no lugar do toque e vanna-volga |
| [lookback.md](conceitos/lookback.md) | Opção sobre o máximo ou o mínimo: sorteio exato dentro do mês, por que a vol dos juros não entra e smile nível a nível |
| [americana.md](conceitos/americana.md) | Exercício em qualquer dia: fórmula em vez de regressão, a fronteira de exercício e por que ela não pode ser congelada nos bumps |
| [swaps_e_curvas_reais.md](arquitetura/swaps_e_curvas_reais.md) | Swaps longos com cronograma, curvas de DI, DAP, cupom e SOFR da B3 e casos de teste |
| [asiaticas.md](conceitos/asiaticas.md) | NDF e opção sobre a média, com strike fixo ou flutuante: por que não precisam de AMC nem de grade diária, Levy e média em andamento |
| [cds.md](conceitos/cds.md) | CDS de um nome: hazard da referência como curva do HJM, os três estados no default do cliente e o wrong-way risk da quebra conjunta |
| [extinguisher.md](conceitos/extinguisher.md) | swap que acaba com o default do cliente ou de um terceiro: preço, CVA, colateral e choque comum |

### Dólar, outras moedas e commodities

| Arquivo | Tema |
|---|---|
| [ptax_e_fixings.md](conceitos/ptax_e_fixings.md) | O que é sorteado e o que já é número publicado: PTAX, preço oficial, PTAX diária ou final, arquivo de fixings |
| [moedas_sem_curva.md](conceitos/moedas_sem_curva.md) | Moedas sem curva de juros (taxa implícita no termo) e vol de câmbio por prazo |
| [commodities.md](conceitos/commodities.md) | Commodity em dólar liquidada em reais: curva futura, composite, strike em US$ e quanto, riscos, rodada diária e limites |
| [smile.md](conceitos/smile.md) | Vol por strike ou delta: o arquivo, a vol de cada produto, o composite e o que os cenários ainda ignoram |

### Sensibilidades (AAD)

| Arquivo | Tema |
|---|---|
| [aad.md](conceitos/aad.md) (01) | AAD do zero: fita, `Number` e propagação reversa |
| [memoria_aad_mc.md](conceitos/memoria_aad_mc.md) (02) | Marca na fita, RAM constante, threads e payoffs descontínuos |
| [adjoint_hibrido.md](conceitos/adjoint_hibrido.md) | Adjoint híbrido, integral `G_c(m)`, varredura reversa do CSA e MTA |

### A operação do dia: rodada, telas, cotação e auditoria

| Arquivo | Tema |
|---|---|
| [explain_diario.md](arquitetura/explain_diario.md) | Por que o XVA mudou de um dia para o outro, com fixing oficial e commodity separada do dólar; slippage, armazenamento e dashboards |
| [visoes_carteira.md](arquitetura/visoes_carteira.md) | Fluxos futuros, estresse, uso de limite e em que ano o XVA nasce: como cada número é feito e conferido |
| [exposicao_bolsa.md](arquitetura/exposicao_bolsa.md) | Quanto o XVA muda se o IBOV ou o S&P cair 1%, sem ter operação sobre índice: betas, hedge aproximado e limites |
| [cotacao_intraday.md](arquitetura/cotacao_intraday.md) | Quanto um trade novo muda o XVA do netting set, percentis do FVA e aprovação do trader antes do Sales |
| [fila_de_calculo.md](arquitetura/fila_de_calculo.md) | Como o site manda o pedido e recebe o resultado, o que acontece nas quedas e como usar RabbitMQ |
| [memoria_de_calculo.md](arquitetura/memoria_de_calculo.md) | Excel com fórmulas para a auditoria refazer o XVA de um netting set numa data do passado: conta, fluxos e fixings |
| [banco_sqlite.md](arquitetura/banco_sqlite.md) | Dos CSVs diários ao SQLite: carga, conferência, tabelas e consultas |

### Ligar dados reais

| Arquivo | Tema |
|---|---|
| [formato_da_carteira.md](integracao/formato_da_carteira.md) | A pasta de CSVs que o `calcular_carteira` lê: cada arquivo, coluna, unidade e convenção, e a comparação com outro sistema |
| [distribuir.md](integracao/distribuir.md) | Carteira grande em vários jobs: o que se soma, o PFE da carteira, o perfil diário, a divisão por custo e a fila |
| [como_preencher_a_entrada.md](integracao/como_preencher_a_entrada.md) | Diretrizes para o código que monta a pasta: ordem, unidades, zero e vazio, um construtor mínimo, e os erros que a conferência não pega |
| [guia_de_adapters.md](integracao/guia_de_adapters.md) | Como transformar a exportação de um sistema nessa pasta, em que ordem conferir e o que cada diferença costuma ser |
| [convencoes_modelo.md](integracao/convencoes_modelo.md) | Perguntas a responder, com prova, antes de escrever um adapter |
| [tarefas](integracao/tarefas/README.md) | A integração em oito tarefas curtas, uma por sessão |

### Engenharia e conferência

| Arquivo | Tema |
|---|---|
| [recorte_producao.md](arquitetura/recorte_producao.md) | **Comece aqui para avaliar o código:** o que é motor, o que é estudo, e o que falta para produção |
| [arquitetura_xva_aad_producao.md](arquitetura/arquitetura_xva_aad_producao.md) | Arquitetura de referência para motor XVA multi-ativo com HJM, GBM e AAD |
| [manual_debug_streaming.md](arquitetura/manual_debug_streaming.md) | Manual prático para encontrar, isolar e debugar cenários sem cubo na RAM |

### Tenho uma pergunta, onde leio?

| Pergunta | Onde |
|---|---|
| A PTAX dentro do Monte Carlo é o USDBRL? | [ptax_e_fixings §1](conceitos/ptax_e_fixings.md#1-a-regra) |
| Composite, strike em US$ ou quanto: quem fica com o risco do dólar? | [commodities §3](conceitos/commodities.md#3-os-produtos-três-formas-de-câmbio) |
| A média vira reais todo dia ou só no fim? | [ptax_e_fixings §3](conceitos/ptax_e_fixings.md#3-ptax-de-cada-dia-ou-ptax-final) |
| Opção sobre a média com strike em US$: o exercício é em dólar ou em reais? | [commodities §3](conceitos/commodities.md#opção-com-strike-em-us-e-ptax-de-cada-dia-uma-troca) |
| Quando o smile faz diferença? | [smile §1](conceitos/smile.md#1-a-ideia) e [commodities §6](conceitos/commodities.md#6-smile) |
| O CVA também fica certo com o smile? | [smile §4](conceitos/smile.md#4-o-que-fica-de-fora-os-cenários): só em parte |
| Cap e floor precisam de AMC? | [cap_floor §2](conceitos/cap_floor.md#2-a-fórmula): não |
| Posso confiar num cap de CDI de 3 meses? | [cap_floor §5](conceitos/cap_floor.md#5-limites-medidos): no prêmio, sim; a exposição fica uns 12% baixa |
| A vol da opção de dólar é só a do dólar? | [opcoes_de_cambio §3](conceitos/opcoes_de_cambio.md#3-a-vol-dos-juros-também-entra): não, os juros entram, e muito em prazos longos |
| A grade mensal enxerga uma barreira? | [barreiras §2](conceitos/barreiras.md#2-o-toque-entre-dois-nós-da-grade-mensal): com a ponte browniana, sim |
| Por que a digital não é só `N(d2)`? | [opcoes_de_cambio §2](conceitos/opcoes_de_cambio.md#2-a-digital-é-um-call-spread-estreito) |
| A média fixa antes de pagar: isso muda o preço? | [asiaticas §2](conceitos/asiaticas.md#o-câmbio-fixa-antes-o-dinheiro-vem-depois): sim, pouco em 21 dias e bastante em 1 ano |
| Preciso de grade diária para uma média diária? | [asiaticas §2](conceitos/asiaticas.md#2-a-média-é-diária-e-a-grade-é-mensal) |
| Por que o XVA mudou de ontem para hoje? | [explain_diario §1](arquitetura/explain_diario.md#1-o-explain-é-uma-escada-de-reprecificações) |
| Standard, theta, market, pd, pos, cross, slippage: o que é cada um? | [explain_diario §1b](arquitetura/explain_diario.md#1b-a-mesma-variação-em-arquivos-standard-theta-market-pd-pos) |
| O que é o theta, e por que a curva rola? | [theta_no_explain](conceitos/theta_no_explain.md) |
| Como separo o dólar da commodity no hedge e no explain? | [explain_diario §1c](arquitetura/explain_diario.md#1c-fixing-oficial-e-commodity-em-dólar) |
| Como provo um XVA antigo ao auditor? | [memoria_de_calculo](arquitetura/memoria_de_calculo.md) |
| Quanto um trade novo custa em FVA? | [cotacao_intraday](arquitetura/cotacao_intraday.md) |
| Como dividir a carteira em várias máquinas, e juntar o PFE? | [distribuir](integracao/distribuir.md) |
| Como atender mais cotações com mais máquinas? | [fila_de_calculo](arquitetura/fila_de_calculo.md) |
| Vol histórica ou implícita? | [calibracao_e_medidas §3](conceitos/calibracao_e_medidas.md) |

---

## Trilha 1: XVA (comece por aqui)

| ordem | leitura | essencial | pode pular na 1ª vez |
|---|---|---|---|
| 1 | [**07, o exemplo à mão**](conceitos/exemplo_a_mao.md), com a planilha ao lado | tudo | — |
| 2 | [06 §1–§3](conceitos/credito_csa_xva.md): o que é XVA, curvas de crédito, netting e CSA | §1, §2.1–2.2, §3.1–3.4 | §2.3 (bootstrap de CDS), §3.5 |
| 3 | [06 §4–§6](conceitos/credito_csa_xva.md): exposição, CVA, FVA | §4, §5.1–5.2, §5.4, §6.1–6.3 | §5.3 (fórmula fechada do HW), §6.4 |
| 4 | [06 §9](conceitos/credito_csa_xva.md): portfólio, CSA por trade, FVA no líquido | §9.1–9.5 | §9.7 (alocação) |
| 5 | [05 §3 e §6](conceitos/calibracao_e_medidas.md): medida real (PFE) x neutra ao risco (XVA) | §3, §6.1–6.2 | §4 e §5 (detalhes de calibração) |
| 6 | [04](conceitos/multifator_brl.md): arquitetura gerador → cubo → produto | "Arquitetura", "Os swaps" | Cholesky, Jensen, RAM |
| 7 | 06 §7, §8, §10–§12: sensibilidades, uso, limitações, exercícios, checklist | §10 e §12 | — |
| 8 | [**08, replicando no trabalho**](arquitetura/guia_hjm_mensal.md): HJM, grade mensal, MPOR, RAM | §1, §7 (ordem de implementação), §8 (perguntas para a equipe) e §10.3 (a vol do passo decide a EPE) | §3.2 (drift discreto) se o seu HJM for gaussiano |
| 9 | [**09, HJM multifator x Hull-White**](conceitos/hjm_multifator_vs_hull_white.md): os argumentos medidos, AMC, CR01/FTP01, MVA, GPU, wrong-way risk | §1, §6 (descorrelação), §7 (custo), §12 (a tabela dos argumentos) | §4 (a conta do estado markoviano), §9.3 |

**Como estudar cada etapa:**

1. Leia o trecho.
2. Rode o programa correspondente:
   - `exemplo_a_mao` para o capítulo 7;
   - `demo_xva` para o 6;
   - `demo_calibration` para o 5;
   - `demo_brl` para o 4.
3. Abra o teste correspondente em `tests/`. **Os testes são a especificação**: cada `check(...)` é uma propriedade que um cálculo de XVA correto precisa ter, e a maioria dá para portar para o seu sistema.
4. Faça um ou dois exercícios do fim do capítulo.

**O mínimo para replicar.** Se você só tiver tempo para isto, leia:

1. o capítulo 7 inteiro;
2. no capítulo 6: §3.4 (o laço do colateral), §5.1 (a fórmula do CVA), §6.3 (a exposição de funding), §9.4–9.5 (o que soma e o que não soma no portfólio) e §12 (o checklist).

---

## Trilha 2: AAD (sensibilidades)

| ordem | leitura | o que levar |
|---|---|---|
| 1 | [01, AAD do zero](conceitos/aad.md) | a fita, o `Number`, a propagação reversa num exemplo à mão |
| 2 | [02, AAD + MC e RAM](conceitos/memoria_aad_mc.md) | a **marca** na fita: memória constante no número de caminhos; payoffs descontínuos |
| 3 | [03, modelos e produtos](conceitos/modelos_e_produtos.md) | Hull-White e GBM; o produto não conhece o modelo |
| 4 | [04, "Sua pergunta: Jensen"](conceitos/multifator_brl.md) | por que convexidade não quebra a troca derivada ↔ média |
| 5 | [05 §7](conceitos/calibracao_e_medidas.md) | AAD através da calibração |

---

## Trilha 3: dólar, médias e commodities

| ordem | leitura | o que levar |
|---|---|---|
| 1 | [ptax_e_fixings](conceitos/ptax_e_fixings.md) | futuro é cenário, passado é número publicado |
| 2 | [asiaticas](conceitos/asiaticas.md) §1 a §4 | a média não pede AMC nem grade diária; o que já fixou abate o strike |
| 3 | [commodities](conceitos/commodities.md) §1 a §3 | o preço em reais é uma "moeda"; as três formas de câmbio |
| 4 | [commodities](conceitos/commodities.md) §4 e §6 | cada risco com o resto parado; onde o smile pesa |
| 5 | [smile](conceitos/smile.md) | nível da calibração, forma do arquivo; preço corrigido, cenários não |
| 6 | [moedas_sem_curva](conceitos/moedas_sem_curva.md) | a mesma ideia, com a taxa tirada do termo |

## Trilha 4: a operação do dia

| ordem | leitura | rode |
|---|---|---|
| 1 | [explain_diario](arquitetura/explain_diario.md) §1 a §2 | `demo_carteiras --commodities ... --fixings ...` |
| 2 | [banco_sqlite](arquitetura/banco_sqlite.md) | `py tools/xva_db.py load out/xva_store` |
| 3 | [visoes_carteira](arquitetura/visoes_carteira.md) | `py tools/xva_portal.py --open` |
| 4 | [cotacao_intraday](arquitetura/cotacao_intraday.md) | a tela do Sales e a do trader, no mesmo portal |
| 5 | [memoria_de_calculo](arquitetura/memoria_de_calculo.md) | `py tools/memoria.py out/xva.db --set C1-NS1` |

---

## Pré-requisitos (e onde revisar)

| conceito | o mínimo necessário | onde aparece |
|---|---|---|
| Esperança, média amostral, quantil | `E[X] ≈ (1/N) Σ X_n`; o quantil de 97,5% é o valor abaixo do qual estão 97,5% dos cenários | 07, passo 2; PFE no 05 §6.3 |
| Erro de Monte Carlo | o erro cai como `1/√N`: 4× mais caminhos dão metade do erro | 06 §12 (checklist) |
| Desconto e numerário | `D(t) = 1/β(t)`, com `β` a conta DI capitalizada. Preço = `E[D(T)·payoff]` | 04 "Os swaps"; 07 |
| Medida neutra ao risco x real | neutra: preços (XVA); real: estatística do que vai acontecer (PFE, limites) | 05 §3 |
| Martingal | `E[D(t)V(t)] = V(0)`: o valor descontado não tem tendência | 06 §12, primeiro item do checklist |
| Hull-White 1F | taxa curta com reversão à média `a` e vol `σ`; o preço de um título é `A·e^{−B·x}` | 03 |
| Probabilidade de sobrevivência | `Q(t) = exp(−∫λ)`; PD num intervalo = diferença das Q | 07 passo 1; 06 §2.1 |

---

## Notação

| símbolo | significado | no código |
|---|---|---|
| `V(t)`, `V_k(t)` | MtM líquido do netting set, ou do trade k, em t (+ = a contraparte nos deve) | `Trade::mtm`, `v` em `profile_sets` |
| `C(t)`, `C_g(t)` | colateral em carteira (+ = nós recebemos), total ou do grupo g | `held`, `collateral_mean` |
| `E(t) = V − C` | exposição colateralizada | |
| `F(t)` | necessidade de funding (= E com reuso) | `fund_pos_disc`, `fund_neg_disc` |
| `D(t)` | fator de desconto do caminho (1/conta DI) | `ScenarioCube::discount` |
| `EPE*(t)`, `ENE*(t)` | `E[D max(E,0)]`, `E[D max(−E,0)]` (descontadas) | `epe_disc`, `ene_disc` |
| `λ(t)` | hazard rate (intensidade de default) | `CreditCurve::hazard` |
| `Q_C(t)`, `Q_B(t)` | sobrevivência da contraparte e nossa (B de *bank*) | `CreditCurve::survival` |
| `PD[a,b)` | `Q(a) − Q(b)` | `CreditCurve::default_prob(a, b)` |
| `LGD = 1 − R` | perda dado o default; R = recuperação | `CreditCurve::lgd` |
| `s_b`, `s_l` | spread de captação (*borrow*) e de aplicação (*lend*) sobre o CDI | `SpreadCurve::at` |
| `t_i`, `Δt_i` | datas da grade de exposição e o tamanho de cada intervalo | `NettingSetProfile::t` |

---

## Glossário (PT ↔ EN)

**Exposição**
- **MtM** (*mark-to-market*): valor justo do trade hoje, ou num cenário futuro.
- **EE** (*expected exposure*): média de `max(E, 0)` numa data. **EPE** (*expected positive exposure*) é o mesmo nome no contexto de XVA; em Basileia, EPE é a média no tempo da EE.
- **ENE** (*expected negative exposure*): média do que **nós** devemos. Alimenta o DVA.
- **PFE** (*potential future exposure*): quantil alto de `max(E, 0)`; a calculadora usa 95%. É uma medida de **limite de risco**, calculada na medida real; não é um preço.
- **Perfil de exposição**: EPE, ENE e PFE em função de t.
- **Cubo de cenários**: os fatores de risco simulados, indexados por (cenário, data). O produto lê o cubo e não conhece o modelo.

**Contratos**
- **Netting set** (*conjunto de compensação*): os trades que se compensam no default, sob o mesmo **ISDA** (no Brasil, **CGD**, contrato global de derivativos).
- **CSA** (*Credit Support Annex*): o anexo de garantias. Também chamado de *margin agreement*.
  - **Threshold**: parte da exposição que fica sem colateral, por acordo.
  - **MTA** (*minimum transfer amount*): transferência mínima.
  - **IA** (*independent amount*): colateral fixo, além do variável.
  - **Rounding**: arredondamento das transferências.
- **VM / IM** (*variation / initial margin*): margem de variação (a que o CSA calcula aqui) e margem inicial (a do MVA, com o perfil informado por fora).
- **MPOR** (*margin period of risk*): o tempo entre a última chamada de margem honrada e o fechamento das posições após o default. 10 dias úteis no bilateral.
- **Reuso** (*rehypothecation*): poder usar o colateral recebido, por exemplo para financiar o hedge.
- **Grupo de colateral**: os trades cobertos pelo mesmo CSA dentro de um netting set (código: `CollateralGroup`).

**Crédito**
- **Hazard rate / intensidade** (λ): probabilidade de default por unidade de tempo, dado que não houve default antes.
- **Sobrevivência** (*survival*, Q) e **PD** (*probability of default*).
- **Recuperação** (*recovery*, R) e **LGD** (*loss given default*).
- **CDS** (*credit default swap*): seguro contra o default. O **spread par** é o prêmio anual que zera o valor. **RPV01** é o valor de 1 bp de prêmio.
- **Triângulo de crédito**: `λ ≈ s/LGD`.
- **Proxy de crédito**: a curva usada para uma contraparte sem spread observável (por rating e setor).

**Ajustes**
- **CVA** (*credit valuation adjustment*): perda esperada pelo default da contraparte.
- **DVA** (*debit valuation adjustment*): o espelho do CVA, com o nosso default. **BCVA** = CVA − DVA.
- **FVA** (*funding valuation adjustment*) = **FCA** (*funding cost adjustment*) − **FBA** (*funding benefit adjustment*).
- **Wrong-way risk**: exposição e default correlacionados de forma adversa, quando a exposição cresce justamente quando a contraparte piora. Modelado no capítulo 9, §13 (intensidade CIR++ ou gaussiana). **Right-way risk** é o contrário.
- **CIR++**: intensidade de default CIR (positiva) mais um deslocamento determinístico que reproduz a curva de crédito de mercado.
- **Survival weighting / first to default**: multiplicar pelo Q do outro lado, porque quem quebra primeiro encerra o contrato.

**Portfólio e alocação**
- **Compensação de funding**: a tesouraria capta o líquido do livro, então o FVA não soma.
- **Incremental**: XVA(livro + trade) − XVA(livro). É o que vai para o preço de um trade novo.
- **Alocação de Euler / marginal**: divide um total não aditivo de forma que as partes somem o total.
- **SA-CCR**: o método padrão de Basileia para exposição de contraparte (capital). Ele usa netting sets e *margin agreements*, com os mesmos conceitos daqui.

**Simulação**
- **Grade de exposição**: as datas em que a exposição é calculada (`max_dt`).
- **Ponto da esquerda** (*left-point rule*): usar a EPE do início do intervalo na soma do CVA. Gera viés quando a grade é grossa.
- **Calibração histórica x implícita**: vols das séries (medida real, PFE) x vols de opções (neutra ao risco, XVA).
- **Ajuste quanto**: correção de drift quando uma variável estrangeira é simulada na medida doméstica.
- **HJM** (*Heath-Jarrow-Morton*): modelo da curva forward inteira. Hull-White é um caso particular markoviano dele.
- **Musiela**: o HJM escrito por tenor (t + τ) em vez de vencimento; numa grade uniforme com passo = espaçamento, o passo é um deslocamento do vetor.
- **Markoviano**: o futuro depende só de um estado pequeno (os 3 números do HW 3F), não da curva inteira nem do caminho.
- **AMC** (*American Monte Carlo*, regressão de Longstaff-Schwartz): estima o valor futuro de um trade por regressão entre caminhos, sem Monte Carlo aninhado (09 §9).
- **MVA** (*margin valuation adjustment*): custo de financiar a margem inicial ([mva.md](conceitos/mva.md); a margem por cenário está em 09 §10). **SIMM**: o modelo padrão de IM bilateral, baseado em sensibilidades.
- **CR01 / FTP01**: variação do XVA por 1 bp no spread de crédito / na curva de funding (FTP = preço de transferência de funding).
- **PCA**: decomposição da covariância das variações da curva em fatores (nível, inclinação, curvatura).

**Opções de juros**
- **Cap / floor**: teto / piso da taxa, período a período. **Caplet / floorlet**: a opção de um período. **Collar**: compra um e vende o outro.
- **Opção de IDI**: opção da B3 sobre o CDI acumulado até o vencimento.

**Dólar e commodities**
- **PTAX**: a taxa de câmbio publicada pelo Banco Central, média de quatro consultas entre 10h e 13h. Os contratos costumam usar a de venda.
- **Fixing**: o valor que o contrato observa numa data. Futuro: simulado. Passado: o publicado.
- **Composite**: ativo em dólar com strike em reais; o payoff olha o preço convertido.
- **Quanto**: ativo em dólar, pago em reais por um câmbio **fixo** no contrato. O preço depende da correlação entre ativo e dólar.
- **Curva futura** (*futures curve*): preço por vencimento. **Contango**: sobe com o prazo. **Backwardation**: cai.
- **Smile**: a vol implícita muda com o strike. **Sticky strike**: quando o ativo anda, a vol de cada strike fica parada; **sticky delta**: a vol acompanha a distância até o forward.

**A rodada diária**
- **Explain**: a variação de D-1 para D aberta por causa. **Slippage**: o que o hedge de ontem não cobriu.
- **Standard, theta, market, pd, pos**: as rodadas que trocam um grupo de dados por vez. **Theta**: só o tempo passou. **Cross**: o que sobra, mercado e PD mudando juntos.
- **Vol dos VAs × vol do PFE**: implícita nos preços, histórica no limite.

**AAD**
- **AAD** (*adjoint algorithmic differentiation*): todas as derivadas de um resultado em uma passada reversa.
- **Fita** (*tape*): o registro das operações.
- **Adjunto**: a derivada do resultado em relação a um nó.
- **Marca** (*mark*): ponto da fita para onde se volta entre caminhos. É o que mantém a memória constante.

---

## Os programas e o que cada um mostra

| programa | capítulo | o que roda |
|---|---|---|
| `exemplo_a_mao` | 07 | o XVA em 4 cenários, conferido com a biblioteca |
| `demo_hjm` | 08 §10 | HJM gaussiano com drift discreto: nível exato, vol do passo x EPE, tempo e RAM |
| `demo_modelos` | 09 | HJM 3F (Musiela, PCA) x HW 1F/3F: drift, descorrelação, custo, RAM, CR01/FTP01, AAD x bump, wrong-way risk |
| `demo_xva` | 06 | curvas de crédito, netting set real, CSAs, portfólio, sensibilidades |
| `demo_calibration` | 05 | dados reais, calibração histórica x implícita, perfis de exposição |
| `calibrar_mercado` | [calibracao_hjm](conceitos/calibracao_hjm.md) | calibra vols e correlações do HJM e grava o arquivo de mercado |
| `demo_moedas` | [moedas_sem_curva](conceitos/moedas_sem_curva.md) | CVA e FVA de moedas sem curva, e quanto pesa errar o drift |
| `demo_carteiras` | [explain_diario](arquitetura/explain_diario.md) | rodada oficial, explain, fluxos e estresse de 4 carteiras por vários dias, com moedas, commodities, fixings e smile opcionais |
| `demo_quote` | [cotacao_intraday](arquitetura/cotacao_intraday.md) | XVA incremental de um pedido; é o motor por trás da tela de cotação |
| `demo_memoria` | [memoria_de_calculo](arquitetura/memoria_de_calculo.md) | refaz um netting set de uma data passada para o Excel |
| `demo_brl` | 04 | gerador multifator, swaps BRL, AAD x bump, RAM |
| `demo_swap`, `demo_cap`, `demo_options`, `demo_ndf`, `demo_memory` | 01–03 | AAD em produtos simples |

Todos estão em `build/Release/`. O `ctest --test-dir build -C Release` roda os testes e o `exemplo_a_mao`.
