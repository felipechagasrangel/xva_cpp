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
| 10 | `margin` | O perfil da [margem inicial](../conceitos/mva.md) de hoje, se não é o de ontem andado um dia. Só o MVA muda | não |
| 11 | `other` | O que falta para o número oficial: CSA, aditivos, CDI ou SOFR diferentes da curva | não |

Quatro decisões importam aqui:

- **A posição vem por último.** O hedge de ontem foi montado sobre a carteira de ontem. Se os trades novos entrassem antes, o efeito de mercado incluiria um risco que ninguém tinha como hedgear, e o slippage sairia contaminado.
- **PD e rating são separados.** Se o spread do rating BBB abriu 10 bp e o cliente caiu para BB, a abertura vai para `pd` e a migração para `rating`.
- **Crédito e funding não custam simulação.** O CVA é linear na exposição, então basta reintegrar os perfis já calculados com as curvas novas (`integrate`).
- **`other` é o alarme.** A soma fecha por construção. Num dia sem evento, `other` tem de ser zero; se não for, algum dado está inconsistente.

A ordem afeta os números: o termo cruzado entre dois fatores cai no que anda depois. Escolha uma ordem e não a mude, ou o histórico deixa de ser comparável.

---

## 1b. A mesma variação em arquivos: standard, theta, market, pd, pos

A escada acumula as trocas. A outra leitura, comum nas mesas, troca **um grupo por vez, sempre a partir de uma rodada cheia**. É a primeira aba de `explain.html`.

| Arquivo | Dados |
|---|---|
| `standard` | nenhum bump: a rodada oficial do dia (há um de D-1 e um de D0) |
| `theta` | a carteira de D-1 na data D0, sem nenhuma novidade: a curva de ontem rolada |
| `market` | o `theta`, com o mercado de D0 |
| `pd` | o `theta`, com as curvas de PD e os ratings de D0 |
| `pos` | tudo de D0, com a posição de D-1 |

```
delta          = standard D0 - standard D-1
explain_theta  = theta - standard D-1
explain_market = market - theta
explain_pd     = pd - theta
explain_pos    = standard D0 - pos
cross          = delta - (explain_theta + explain_market + explain_pd + explain_pos)
slippage       = explain_market - hedges D-1 (DV01 e câmbio)
```

**Por que assim,** com um dia refeito à mão: [theta_no_explain.md](../conceitos/theta_no_explain.md). Em uma frase: se ontem a curva previa 10,02% para aquele vencimento e hoje a taxa é 10,02%, não houve movimento de mercado, só passou um dia.

**Exemplo** (CARTEIRA_1 do demo em 19/01/2026, total dos VAs, em R$ mil, com 2.000 cenários):
delta +70,3 = theta −2,8 + market +81,1 + pd +0,1 + pos −8,1 + cross −0,0.

**O que cai em cada arquivo.** Os nomes não definem tudo; aqui ficou assim:

| Dado | Arquivo |
|---|---|
| Curvas, câmbio, ativos, vols, correlações, FTP, remuneração do colateral | `market` |
| Curvas de PD dos clientes, dos terceiros (extinguisher) e a nossa; rating; LGD | `pd` |
| Trades novos e encerrados, aditivos, CSA, margem inicial | `pos` |
| Passagem do tempo, rolagem da curva, fluxos pagos e vencimentos | `theta` |
| Fixing oficial diferente do fechamento | `market` |

**O cross é só termo cruzado:** mercado e PD mudando juntos. Em dia calmo fica perto de zero. Em dia de estresse pode ser grande, e é informação.

**O hedge usa a variação contra a curva já rolada**, a mesma referência de `market`. É também a da escada, então o previsto das duas abas é o mesmo.

**O hedge é DV01 e câmbio.** `market` inclui o câmbio, então o hedge dele precisa entrar na conta: na CARTEIRA_2 do demo em 16/01/2026, o dia que mais mudou, só com DV01 o slippage seria de 70 mil, e com os dois é de 8 mil. Outros ativos (ações, índice de inflação, preço e curva futura das commodities) entram junto com o câmbio. O filtro **Hedges** troca a conta: só DV01, DV01 com câmbio e ativos (padrão), mais vols, ou tudo com funding.

**Da escada para os arquivos:**

| Termo | Na escada |
|---|---|
| `explain_pos` | `exits` + `entries` + `margin` + `other`, exatamente |
| `explain_market` | `delta` + `fixing` + `vol`, exatamente em CVA e DVA; em FVA, ColVA e MVA, mais o `funding`, que a escada mede depois do crédito. O `delta` da escada é só curvas e ativos; o da mesa é a variação total |
| `explain_pd` | perto de `pd` + `rating` + `own_credit` |
| `explain_theta` | `time`, exatamente |
| `cross` | o que a ordem da escada espalha pelos degraus de crédito e funding |

Netting set novo ou encerrado fica todo em `explain_pos`.

**Custo:** nenhuma simulação a mais. `theta`, `market` e `pos` já são degraus da escada, e o `pd` só reintegra os perfis do `theta`, exceto com extinguisher, que pede outra simulação. Sem a escada e sem AAD, são duas rodadas cheias na data D0 (`theta` e `market`), e o `pd` sai de graça se os perfis do `theta` estiverem guardados.

**Rodadas antigas.** Até `runs.schema = 5` não havia theta: `market` e `pd` ficavam na data de D-1, os hedges comparavam no mesmo prazo, e o tempo caía no `cross`. Elas continuam abrindo, com aviso na tela. Os termos dos dois períodos não são comparáveis.

Os valores ficam em `explain_files`, e os termos na visão `explain_terms` do banco.

---

## 1c. Fixing oficial e commodity em dólar

**Fixing.** Num dia de fixing, três coisas acontecem com o câmbio, e cada uma tem o seu lugar:

| O que houve | Onde aparece |
|---|---|
| o dólar foi do fechamento de ontem ao de hoje | `delta`, fator `USDBRL` |
| a PTAX do dia não é o fechamento de hoje | `fixing` |
| aquele dia da média deixou de ser risco | nas sensibilidades de hoje, já sem aquele dia |

O degrau `fixing` não tem previsto: nenhuma sensibilidade de ontem o cobre. Nos arquivos da mesa ele está em `explain_market`. No demo ele vale poucos reais no XVA. No MtM pesa bem mais: ver o exemplo em [ptax_e_fixings.md](../conceitos/ptax_e_fixings.md#2-exemplo).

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
| `sensitivities` | netting set, fator, balde | CVA, DVA, FVA, ColVA, MVA |
| `exposure` | netting set, data futura | EPE, ENE, PFE |
| `market` | fator, balde | nível do dia (parte `mercado`), inclusive os fixings oficiais (`kind = fixing`) |
| `moves` | fator, balde | ontem (rolado), hoje, variação |
| `explain` | netting set, degrau, medida | realizado, previsto, convexidade |
| `explain_files` | netting set, medida | standard de D-1, market, pd, pos, standard de D0, os hedges de D-1 (DV01, ativos, vols, funding) e theta |
| `events` | evento | trade novo, encerrado, vencido, rating, CSA |
| `cashflows` | trade, pagamento | indexador, data, valor esperado, valor presente, amortização |
| `xva_profile` | netting set, período | CVA, DVA, FVA, ColVA e MVA que nascem no período |
| `stress` | netting set, cenário | MtM e VAs com o choque aplicado |
| `default_jumps` | netting set, salto do dólar | CVA e perda se o cliente quebrar hoje; `official` marca o salto da rodada |
| `capital` | netting set | EAD e capital de hoje, KVA de contraparte e de CVA, método e motivo ([KVA](../conceitos/kva.md#8-nas-telas)) |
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

**MVA** (`runs.schema = 9`). Antes dele, a rodada não tem linha nem coluna de MVA, e as telas a mostram sem MVA. No dia da mudança, o explain do MVA parte do valor de D-1 que ele mesmo refez, porque o gravado não existe.

**PFE em simulação própria** (`runs.schema = 4`). Com `Snapshot::pfe` preenchido, a rodada oficial faz uma segunda simulação, sem sensibilidades, com a vol histórica. Ela só alimenta a coluna `pfe` e o uso de limite. VAs, sensibilidades e explain não mudam. No demo, a "história" são as vols do primeiro dia, paradas. Custo medido: a rodada oficial fica 50% mais cara em CPU, cerca de 10% do total com explain, fluxos e estresse. As colunas `va_vols` e `pfe_vols` ficam vazias nas rodadas antigas. A `explain_files` existe a partir de `runs.schema = 5`, a `default_jumps`, de `runs.schema = 7`, e a `capital`, de `runs.schema = 8`.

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
