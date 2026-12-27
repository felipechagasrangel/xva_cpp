# Explain diário, slippage e armazenamento

Todo dia a mesa responde duas perguntas: **quanto é o XVA da carteira e de onde vem o risco**, e **por que o número mudou desde ontem**. Este guia mostra como o projeto calcula as duas respostas, como guarda os dados e como gera os dois dashboards.

```powershell
.\build\Release\demo_carteiras.exe --store out/xva_store
```

```powershell
py tools/xva_dashboards.py out/xva_store --open
```

| Dashboard | Responde |
|---|---|
| `carteira.html` | Nível dos VAs, evolução, sensibilidades da carteira por prazo, e qual netting set gera cada uma |
| `explain.html` | Variação do dia de todas as carteiras, aberta por causa e por netting set, e o slippage do hedge |

Para incluir commodities e fixings oficiais (exemplos inventados):

```powershell
.\build\Release\demo_carteiras.exe --store out/xva_store --commodities data/commodities_ilustrativo.csv --fixings data/fixings_ilustrativo.csv
```

As carteiras são sintéticas (`CARTEIRA_1` a `CARTEIRA_4`), com eventos de propósito: trades novos e encerrados, migração de rating, CSA renegociado e um dia de estresse.

Código: [`explain.hpp`](../../include/qf/xasset/explain.hpp) (cálculo), [`xva_store.hpp`](../../apps/xva_store.hpp) (gravação), [`xva_dashboards.py`](../../tools/xva_dashboards.py) (telas) e [`xva_db.py`](../../tools/xva_db.py) (leitura, conferência e banco).

---

## 1. O explain é uma escada de reprecificações

Cada degrau troca **um** grupo de dados de ontem pelo de hoje. A diferença entre dois degraus é o efeito daquele grupo.

| Ordem | Efeito | O que troca | Simula de novo? |
|---|---|---|---|
| 1 | `time` | Passam os dias. A curva rola sobre os próprios forwards; spots e vols ficam parados | sim |
| 2 | `delta` | Cada curva e cada ativo, um por vez, para o nível de hoje. Se há fixing no dia, ele anda junto com o seu ativo | 1 por fator |
| 2b | `fixing` | O fixing oficial (PTAX, preço da bolsa) no lugar do spot. Só com o arquivo de fixings | se houver |
| 3 | `vol` | Vols e correlações | sim, com deltas e vegas |
| 4 | `pd` | Curva de crédito de hoje, com o **rating de ontem**, e a LGD | não |
| 5 | `rating` | Rating de hoje | não |
| 6 | `own_credit` | Nosso crédito | não |
| 7 | `funding` | Captação, aplicação e remuneração do colateral | não |
| 8 | `exits` | Trades encerrados antes do vencimento | se houver |
| 9 | `entries` | Trades novos | se houver |
| 10 | `other` | O que falta para o número oficial: CSA, aditivos, CDI ou SOFR diferentes da curva | não |

Quatro decisões importam aqui:

- **A posição vem por último.** O hedge de ontem foi montado sobre a carteira de ontem. Se os trades novos entrassem antes, o efeito de mercado incluiria um risco que ninguém tinha como hedgear, e o slippage sairia contaminado.
- **PD e rating são separados.** Se o spread do rating BBB abriu 10 bp e o cliente caiu para BB, a abertura vai para `pd` e a migração para `rating`.
- **Crédito e funding não custam simulação.** O CVA é linear na exposição, então basta reintegrar os perfis já calculados com as curvas novas (`integrate`).
- **`other` é o alarme.** A soma fecha por construção. Num dia sem evento, `other` tem de ser zero; se não for, algum dado está inconsistente.

A ordem afeta os números: o termo cruzado entre dois fatores cai no que anda depois. Escolha uma ordem e não a mude, ou o histórico deixa de ser comparável.

---

## 1b. A mesma variação em arquivos: standard, market, pd, pos

A escada acumula as trocas. A outra leitura, comum nas mesas, troca **um grupo por vez, sempre a partir de uma rodada cheia**. É a primeira aba de `explain.html`.

| Arquivo | Dados |
|---|---|
| `standard` | nenhum bump: a rodada oficial do dia (há um de D-1 e um de D0) |
| `market` | tudo de D-1, com o mercado de D0 |
| `pd` | tudo de D-1, com as curvas de PD e os ratings de D0 |
| `pos` | tudo de D0, com a posição de D-1 |

```
delta          = standard D0 - standard D-1
explain_market = market - standard D-1
explain_pd     = pd - standard D-1
explain_pos    = standard D0 - pos
cross          = delta - (explain_market + explain_pd + explain_pos)
slippage       = explain_market - hedges D-1 (DV01 e câmbio)
```

**Exemplo** (CARTEIRA_1 do demo, em R$ mil): standard vai de 1.777,7 para 1.745,3, com market 1.747,7, pd 1.787,8 e pos 1.747,0.
delta −32,4 = market −30,0 + pd +10,1 + pos −1,7 + cross −10,9 (há arredondamento).

**O que cai em cada arquivo.** Os nomes não definem tudo; aqui ficou assim:

| Dado | Arquivo |
|---|---|
| Curvas, câmbio, ativos, vols, correlações, FTP, remuneração do colateral | `market` |
| Curvas de PD dos clientes, dos terceiros (extinguisher) e a nossa; rating; LGD | `pd` |
| Trades novos e encerrados, aditivos, CSA | `pos` |
| Passagem do tempo | `cross` |

**O cross não é só termo cruzado.** `market` e `pd` ficam na data de D-1, então nenhum dos dois vê o dia passar. No exemplo, o tempo sozinho vale −11,0 dos −10,9. A tela mostra os dois números lado a lado. Se o cross for grande e o tempo não explicar, mercado e PD (ou posição) andaram muito juntos.

**O hedge usa a variação no mesmo prazo**, sem descontar a rolagem da curva, porque a data do `market` não anda. Na escada, desconta. Por isso o previsto das duas abas difere um pouco.

**O hedge é DV01 e câmbio.** `market` inclui o câmbio, então o hedge dele precisa entrar na conta: nas carteiras do demo, só com DV01 o slippage do maior dia seria de 108 mil, e com os dois é de 4 mil. Outros ativos (ações, índice de inflação, preço e curva futura das commodities) entram junto com o câmbio. O filtro **Hedges** troca a conta: só DV01, DV01 com câmbio e ativos (padrão), mais vols, ou tudo com funding.

**Da escada para os arquivos:**

| Termo | Na escada |
|---|---|
| `explain_pos` | `exits` + `entries` + `other`, exatamente |
| `explain_market` | perto de `delta` + `vol` + `funding`. O `delta` da escada é só curvas e ativos; o da mesa é a variação total |
| `explain_pd` | perto de `pd` + `rating` + `own_credit` |
| `cross` | `time` e o que a ordem da escada espalha pelos degraus |

Netting set novo ou encerrado fica todo em `explain_pos`.

**Custo:** uma simulação a mais por netting set, a do `market` (17% do CPU do explain no demo). O `pd` só reintegra os perfis, exceto com extinguisher, que pede outra simulação. O `pos` já é um degrau da escada. Sem AAD, o ganho é o mesmo: o arquivo `pd` não precisa de simulação nova se os perfis de exposição do `standard` de D-1 estiverem guardados.

Os valores ficam em `explain_files`, e os termos na visão `explain_terms` do banco.

---

## 1c. Fixing oficial e commodity em dólar

**Fixing.** Num dia de fixing, três coisas acontecem com o câmbio, e cada uma tem o seu lugar:

| O que houve | Onde aparece |
|---|---|
| o dólar foi do fechamento de ontem ao de hoje | `delta`, fator `USDBRL` |
| a PTAX do dia não é o fechamento de hoje | `fixing` |
| aquele dia da média deixou de ser risco | nas sensibilidades de hoje, já sem aquele dia |

O degrau `fixing` não tem previsto: nenhuma sensibilidade de ontem o cobre. Nos arquivos da mesa ele cai no `cross`, junto com a passagem do tempo, porque `market` fica na data de D-1. No demo ele vale poucos reais no XVA. No MtM pesa bem mais: ver o exemplo em [ptax_e_fixings.md](../conceitos/ptax_e_fixings.md#2-exemplo).

**Commodity.** O motor simula o preço em reais, mas o explain separa três causas: o dólar (`USDBRL`), o preço em US$ (`BRENT`) e a curva futura (`BRENT curva`, inclinação em bp ao ano). A tabela do que se move e do que fica parado está em [commodities.md](../conceitos/commodities.md#4-riscos).

**Como fazer isso num motor sem essas coordenadas.** Só a ordem das trocas muda:

1. Degrau do juro em dólar: troque a curva USD e some a mesma variação à "taxa" da commodity. Os futuros não saem do lugar.
2. Degrau da curva futura: troque a "taxa" pela de hoje. O que resta nela é só a inclinação.
3. Degrau do dólar: multiplique o dólar **e** o preço em reais pelo mesmo fator.
4. Degrau da commodity: troque o preço em reais pelo de hoje. O que resta nele é só o preço em US$.

As sensibilidades seguem a mesma regra: a do dólar é a soma das duas do motor. Se só um dos lados for mudado, o previsto deixa de casar com o realizado.

---

## 2. Slippage

A pergunta é: se o trader tivesse zerado as sensibilidades de ontem, quanto sobraria?

```
previsto   = Σ sensibilidade(D-1) × variação do fator
realizado  = efeito da reprecificação completa (delta + vol)
slippage   = realizado - previsto
```

A variação é medida contra a curva de ontem **já rolada** para hoje. Sem isso, a passagem do tempo entraria como movimento de mercado.

O slippage se abre em duas partes:

```
convexidade    = ½ Σ (sensibilidade no fim do movimento - sensibilidade(D-1)) × variação
não explicado  = slippage - convexidade
```

- **Convexidade grande:** a sensibilidade mudou durante o movimento. É normal em dia de estresse, e a saída é rebalancear mais vezes ou comprar gamma.
- **Não explicado grande:** salto de MTA, fator sem sensibilidade ou erro de dado. É o que merece investigação.

No teste, um choque de 50 bp no DI tem slippage 4 vezes maior que um de 25 bp, como manda a segunda ordem, e a convexidade o explica quase por inteiro.

Se a mesa não hedgeia vega, escolha “Curvas e ativos” no filtro **Hedge de**: o efeito de vol sai da conta.

---

## 3. Duas opções do motor que tornam isso possível

**`event_nodes`.** Amanhã todas as datas de pagamento andam um dia e saem dos múltiplos de 21 dias da grade mensal. Com esta opção, elas viram nós extras de simulação. A exposição continua medida só nos meses.

**`stable_draws`.** Por padrão, um trade novo muda a lista de fatores ou de datas, e com ela todos os números aleatórios. A variação do dia passaria a incluir ruído de Monte Carlo. Com esta opção, o browniano de cada cenário é uma função fixa dos dias, e a grade só escolhe em que dias olhar. Consequências:

- os dois lados de cada degrau usam os mesmos cenários;
- a soma dos netting sets rodados separadamente é igual à carteira inteira, com 15 casas, nos XVAs. Cada netting set pode ir para uma máquina.

As duas são desligadas por padrão. O funding precisa ser por netting set (`FundingScope::NettingSet`): o funding sobre o líquido do livro não se divide por contraparte.

---

## 4. Armazenamento

```
<raiz>/<tabela>/date=AAAA-MM-DD/<carteira>.csv
```

Uma pasta por tabela e por data, um arquivo por carteira. Várias máquinas gravam ao mesmo tempo sem disputa, e refazer um dia é regravar os arquivos dele. É o particionamento que pandas, DuckDB e Spark leem direto; para volume grande, troque CSV por Parquet e mantenha as colunas.

| Tabela | Uma linha por | Colunas |
|---|---|---|
| `measures` | netting set, medida | valor, erro padrão |
| `netting_sets` | netting set | rating, LGD, CDS de 5 anos, MtM, trades, termos do CSA |
| `positions` | trade | produto, notional, prazo |
| `sensitivities` | netting set, fator, balde | CVA, DVA, FVA, ColVA |
| `exposure` | netting set, data futura | EPE, ENE, PFE |
| `market` | fator, balde | nível do dia (parte `mercado`), inclusive os fixings oficiais (`kind = fixing`) |
| `moves` | fator, balde | ontem (rolado), hoje, variação |
| `explain` | netting set, degrau, medida | realizado, previsto, convexidade |
| `explain_files` | netting set, medida | standard de D-1, market, pd, pos, standard de D0 e os hedges de D-1 (DV01, ativos, vols, funding) |
| `events` | evento | trade novo, encerrado, vencido, rating, CSA |
| `cashflows` | trade, pagamento | indexador, data, valor esperado, valor presente, amortização |
| `xva_profile` | netting set, período | CVA, DVA, FVA e ColVA que nascem no período |
| `stress` | netting set, cenário | MtM e VAs com o choque aplicado |
| `limits` | netting set | limite de PFE |
| `runs` | carteira | versão do esquema, data anterior, cenários, semente, tempos, origem da vol dos VAs e do PFE |

Regras do esquema:

- **`sensitivities` e `moves` usam a mesma unidade e a mesma chave** (`kind`, `factor`, `bucket`). O previsto é a soma do produto das duas tabelas:

  | `kind` | Unidade |
  |---|---|
  | `curve`, `credit`, `own_credit`, `borrow`, `lend`, `col_rec`, `col_post` | por +1 bp |
  | `future` (inclinação da curva futura da commodity) | por +1 bp ao ano |
  | `spot` (na commodity, o preço em US$) | por +1% relativo |
  | `curve_vol` | por +1 bp de vol normal |
  | `spot_vol` | por +1 ponto de vol |

- **`runs` é gravada por último.** Se a carteira está em `runs`, as outras tabelas dela estão completas. O leitor ignora o resto.
- **Tudo é por netting set.** Carteira e total são somas feitas na leitura. PFE é a exceção: quantis não se somam.

Para histórico longo, há um [banco SQLite](banco_sqlite.md) carregado a partir desta pasta.

Antes de gerar os dashboards a partir dos CSVs, `xva_dashboards.py` (ou, no banco, a carga) refaz duas contas só com os arquivos e para com erro se não baterem: XVA de D-1 mais efeitos igual ao XVA de D, e previsto igual a sensibilidades vezes variações. Nas quatro tabelas novas confere mais duas somas: fluxos = MtM e XVA por período = XVA. O que cada uma mostra está em [visoes_carteira.md](visoes_carteira.md).

As rodadas com `runs.schema = 1` são de antes dessas quatro tabelas. Continuam válidas, só que sem as visões novas. A `funding_profile` ([FVA para outras curvas de FTP](fva_por_ftp.md)) existe a partir de `runs.schema = 3`.

**PFE em simulação própria** (`runs.schema = 4`). Com `Snapshot::pfe` preenchido, a rodada oficial faz uma segunda simulação, sem sensibilidades, com a vol histórica. Ela só alimenta a coluna `pfe` e o uso de limite. VAs, sensibilidades e explain não mudam. No demo, a "história" são as vols do primeiro dia, paradas. Custo medido: a rodada oficial fica 50% mais cara em CPU, cerca de 10% do total com explain, fluxos e estresse. As colunas `va_vols` e `pfe_vols` ficam vazias nas rodadas antigas. A `explain_files` existe a partir de `runs.schema = 5`.

---

## 5. Custo

Medido no demo (16 netting sets, 1.000 cenários, até 5 anos): **6,3 simulações extras** por netting set e por dia. Em CPU, o explain custa **cerca de 2,8 vezes** a rodada oficial com todos os deltas e vegas.

- O previsto do slippage é de graça: usa sensibilidades que a rodada oficial já gravou.
- Para cortar custo, agrupe fatores no degrau `delta` (todas as curvas de uma vez) ou rode com menos cenários. Com os mesmos sorteios nos dois lados, a diferença entre degraus tem bem menos ruído que o nível.

---

## 6. Para levar ao trabalho

1. **Preencha um `Snapshot` por dia:** mercado, hazard por rating, nosso crédito, funding e as carteiras com seus netting sets. O demo faz isso com dados inventados em [`explain_sample.hpp`](../../include/qf/xasset/explain_sample.hpp); troque só essa parte.
2. **Guarde o `Snapshot` inteiro de D-1**, inclusive os trades. O explain reprecifica a carteira de ontem. O armazenamento daqui guarda mercado e resultados, mas não os fluxos dos trades.
3. **Mantenha o `id` do trade estável.** Trade renumerado aparece como saída mais entrada.
4. **Fatores novos vão no fim** da lista de mercado, para não trocar os sorteios dos anteriores. No dia em que um fator entra, o explain recusa a comparação, porque ontem ele não existia.
5. **O motor sem AAD também serve.** A escada só precisa de reprecificação. O que muda é o custo do previsto e da convexidade, que pedem sensibilidades.

### Limitações

- O CDI entre D-1 e D acumula a taxa curta de ontem. Um CDI ou SOFR publicado diferente cai em `other`. PTAX e preços oficiais têm degrau próprio.
- Com `--smile`, a mudança da razão do smile entra no degrau `vol`, mas não no previsto ([smile §5](../conceitos/smile.md#5-onde-aparece)).
- A vega da commodity é a do preço em reais. A mudança de correlação entra no degrau `vol`, mas não no previsto.
- O calendário do demo não tem feriados.
- As sensibilidades de curva são em taxa **forward** por mês. Boletas em vértices de taxa zero pedem a conversão.
- Com MTA, os deltas usam `mta_smooth = 0.10`. Sem isso, o previsto erra mesmo em dia calmo (ver [adjoint_hibrido.md](../conceitos/adjoint_hibrido.md)).
