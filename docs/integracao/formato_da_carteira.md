# Formato da pasta da carteira

Uma carteira é uma **pasta de CSVs**. O programa `calcular_carteira` lê a pasta, confere, e calcula MtM, CVA, DVA, FVA, ColVA, MVA, EPE, ENE e PFE. Nada é inventado no caminho: o que falta vira erro.

Exemplo completo, com números inventados e todos os produtos: [data/carteira_exemplo](../../data/carteira_exemplo). Quem ainda vai transformar dados de outro sistema neste formato começa em [como_preencher_a_entrada.md](como_preencher_a_entrada.md) e segue em [guia_de_adapters.md](guia_de_adapters.md).

```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --validar
.\build\Release\calcular_carteira.exe data/carteira_exemplo --so-mtm --saida out/exemplo
.\build\Release\calcular_carteira.exe data/carteira_exemplo --saida out/exemplo
.\build\Release\comparar_referencia.exe out/exemplo data/carteira_exemplo
```

## 1. Regras que valem para todos os arquivos

| Assunto | Regra |
|---|---|
| Separador e decimal | vírgula entre colunas, ponto decimal, sem separador de milhar |
| Data | `AAAA-MM-DD` |
| Taxa, vol, PD, LGD, correlação | **fração**: 13% = `0.13`. Só `funding.csv` e `margem_inicial.csv` usam bp, no nome da coluna |
| Desconto | **fator de desconto** (`0.88`), nunca a taxa |
| Sim ou não | `sim` ou `nao` |
| Dinheiro | unidades, e não milhares |
| Comentário | linha que começa com `#` |
| Célula vazia | "não se aplica". Coluna preenchida que o produto não usa é **erro** |
| Sinal | o tamanho é sempre positivo. O lado vem de `lado`. Tudo é visto pelo banco |
| Pagamento de hoje | não conta. O MtM é o valor depois dos pagamentos do dia |

**Contagem de dias.** O programa conta sozinho, a partir das datas: dias úteis/252 com os feriados nacionais, ou dias corridos/360 nas pernas em dólar. Data que cai em feriado passa para o dia útil seguinte, com aviso.

**Mensagens.** O programa mostra todos os problemas de uma vez, com arquivo e linha. `ERRO` impede o cálculo. `AVISO` não impede, mas alguém precisa ler e explicar.

## 2. A rodada

### `rodada.csv` (obrigatório): `item,valor`

| item | O que é | Se faltar |
|---|---|---|
| `data` | data da carteira, dia útil | erro |
| `caminhos` | cenários do Monte Carlo, número par | 5000 |
| `semente` | semente do sorteio | fixa |
| `quantil_pfe` | `0.95` = 95% | 0.95 |
| `lgd_propria` | LGD do banco, para o DVA | 0.6 |
| `fva_abate_colateral` | o colateral do CSA reduz o que se financia? | `sim` |
| `ponderar_sobrevivencia` | os VAs contam só enquanto os dois lados estão vivos? | `sim` |

As duas últimas mudam o resultado: confirme com o sistema de referência antes de comparar VAs.

### `feriados.csv` (opcional): `data[,nome]`

Substitui o calendário nacional **inteiro**. Só use se o seu calendário for outro.

## 3. Mercado

### `curvas.csv` (obrigatório): `curva,data,desconto`

| curva | O que é |
|---|---|
| `DI` | desconto em reais e numerário. Obrigatória |
| `USD` | **cupom cambial**, que desconta fluxo em dólar pago em reais. Não é a SOFR |
| `SOFR` | projeta a taxa SOFR. Só projeção: quem desconta é a `USD` |
| `DAP` | juro real, para a inflação |
| outra | dividendo ou aluguel de um ativo, com o nome que quiser |

A curva precisa chegar até o último pagamento de quem a usa. Entre dois pontos, a taxa a termo é constante. O motor guarda uma taxa por mês (21 dias úteis), e avisa se isso muda algum desconto informado em mais de 1 bp.

### `ativos.csv` (obrigatório): `ativo,spot,curva`

Ativos com curva própria: `USDBRL,5.40,USD`, `IPCA,1,DAP`, uma ação com a sua curva de dividendo. O `IPCA` de hoje é sempre `1`: a inflação passada entra no `acumulado` de cada perna.

### `vols_curvas.csv` (obrigatório): `curva,fator,mes,vol`

Vol **normal** ao ano da taxa a termo que está `mes` meses à frente. `0.010` = 100 bp. `fator` é o número do componente principal: 0, 1, 2. Entre os meses informados, reta; depois do último, constante.

Toda curva precisa de vol. Se a curva não se mexe, uma linha com vol `0`. Duas podem ficar sem, com aviso: a `DAP` passa a andar junto com a `DI`, e a `SOFR` com a `USD`. Com cap ou floor de SOFR na carteira, dê a vol dela: sem isso, a opção sai com a vol do cupom cambial ([por quê](../conceitos/taxas_flutuantes.md#a-sofr-anda-sozinha-ou-colada-no-cupom)). A SOFR com vol entra também em `correlacoes.csv`, como `SOFR#0`.

### `vols_ativos.csv` (obrigatório): `ativo,meses,vol`

Vol ao ano **média de hoje até o prazo**, como o mercado cota no dinheiro. Vazio em `meses`: uma vol só. A vol de opção de câmbio já traz dentro dela a vol dos juros. Em prazo longo, isso conta: ver [calibracao_hjm.md](../conceitos/calibracao_hjm.md).

### `correlacoes.csv` (obrigatório): `a,b,correlacao`

Uma linha por par. Nome de curva leva o fator: `DI#0`. Ativo vai só com o nome. Fatores da mesma curva não precisam de linha. Um par que falte entre os outros é erro: se for zero, escreva `0`.

### `vols_curvas_pfe.csv`, `vols_ativos_pfe.csv`, `correlacoes_pfe.csv` (opcionais)

Mesmo formato, com vols **históricas**. Só o PFE usa. O que faltar vem do arquivo sem `_pfe`, com aviso.

### Arquivos com documento próprio (opcionais)

| Arquivo | Para quê | Colunas | Documento |
|---|---|---|---|
| `moedas.csv` | moeda sem curva: termo, vol e correlação | `moeda,item,chave,valor` | [moedas_sem_curva.md](../conceitos/moedas_sem_curva.md) |
| `commodities.csv` | curva futura em US$, vol, correlação | `commodity,item,chave,valor` | [commodities.md](../conceitos/commodities.md) |
| `cds.csv` | spreads da referência de um CDS | `referencia,item,chave,valor` | [cds.md](../conceitos/cds.md) |
| `smile.csv` | vol por strike ou delta | `ativo,anos,tipo,chave,vol` | [smile.md](../conceitos/smile.md) |
| `fixings.csv` | valores já publicados | `data,ativo,valor` | [ptax_e_fixings.md](../conceitos/ptax_e_fixings.md) |

Em `fixings.csv`, `USDBRL` é a PTAX. Commodity vai pelo nome curto e em US$ (`BRENT`). Todo dia que um trade já fixou, inclusive hoje, precisa estar aqui.

## 4. Crédito e funding

### `credito.csv` (obrigatório): `rating,anos,pd`

PD **acumulada** de hoje até o prazo. O rating `PROPRIO` é o do banco; sem ele o DVA sai zero. Se a fonte traz spread, uma aproximação é `pd = 1 - exp(-spread × anos / LGD)`.

### `funding.csv` (obrigatório): `curva,ate_anos,spread_bp`

Spread sobre o CDI, em **bp**, de cada trecho. O último trecho fica com `ate_anos` vazio.

| curva | O que é |
|---|---|
| `captacao` | custo de captar, usado no FCA |
| `aplicacao` | ganho de aplicar, usado no FBA |
| `colateral_recebido`, `colateral_entregue` | remuneração do colateral, usada no ColVA |

## 5. Netting sets

### `netting_sets.csv` (obrigatório)

| Coluna | O que é |
|---|---|
| `netting_set`, `carteira` | identificadores. A carteira é a soma dos seus netting sets |
| `rating` | um rating de `credito.csv` |
| `lgd` | 1 − recuperação |
| `csa` | `sim` ou `nao`. Com `nao`, todas as colunas de colateral ficam vazias |
| `threshold_cliente`, `threshold_nosso` | em reais. `nunca` = esse lado não entrega colateral (CSA unilateral) |
| `mta_cliente`, `mta_nosso` | transferência mínima, em reais |
| `mpor_dias` | dias úteis entre a última margem e o fechamento, de 0 a 60. Com 0, o colateral é o do próprio dia |
| `frequencia_margem` | `diaria`, `semanal`, `quinzenal` ou `mensal`: de quanto em quanto tempo o CSA chama margem. O netting set roda nessa mesma frequência; sem CSA, na mensal ([a regra](../conceitos/credito_csa_xva.md#35-a-frequência-da-margem-escolhe-a-grade)) |
| `reuso` | o colateral recebido pode ser reutilizado? |
| `valor_independente`, `arredondamento` | opcionais, em reais |
| `saldo_colateral` | opcional. Colateral de hoje, em reais: positivo se está conosco. Vazio: o que o CSA exigiria para o valor de hoje |
| `limite_pfe` | opcional, em reais |
| `salto_dolar` | opcional. Salto do dólar no default do cliente: `0.15` = sobe 15% |

"Cliente" é quem entrega: `threshold_cliente` é a exposição que aceitamos antes de o cliente entregar.

### `margem_inicial.csv` (opcional)

Colunas: `netting_set,data,margem_postada,moeda,remuneracao_bp`, todas obrigatórias.

A margem inicial que **nós** postamos, segregada. Não é a margem do CSA, que segue o valor da carteira. Sem o arquivo, ou num netting set que não está nele, o [MVA](../conceitos/mva.md) é zero.

| Coluna | O que é |
|---|---|
| `data` | a partir de quando o valor vale. A primeira de cada netting set é a data da rodada, e as outras vêm em ordem |
| `margem_postada` | quanto estará depositado, na moeda da linha, ≥ 0. Não inclua a margem recebida do cliente |
| `moeda` | `BRL`, `USD` ou uma moeda de `moedas.csv`. Uma só por netting set |
| `remuneracao_bp` | o que a margem rende, em bp ao ano **acima da curva livre de risco** da moeda. Não é a taxa inteira: em reais, 100% do CDI é `0` |

**Entre duas datas** vale o valor da primeira. **Depois da última**, o valor continua até o fim da carteira: se a margem acaba antes, termine com uma linha de valor zero. Margem positiva a partir de uma data depois do último vencimento é erro.

O custo usa a curva `captacao` de `funding.csv`.

## 6. Trades

### `trades.csv` (obrigatório): uma linha por trade

Sempre `trade`, `netting_set` e `produto`. O resto depende do produto. Tirando swap, cap e floor, todos pedem também `lado` (`compra` ou `venda`), `ativo`, `quantidade` e `vencimento` (a data do **pagamento**).

| produto | Colunas a mais | Paga na compra |
|---|---|---|
| `swap` | duas pernas em `pernas.csv`; `ativo` só se não for `USDBRL` | — |
| `cap_floor` | uma ou mais pernas em `pernas.csv` | — |
| `ndf` | `strike`, `fixing` | S − K |
| `call`, `put` | `strike`, `fixing` | max(S − K, 0) ou max(K − S, 0) |
| `ndf_media`, `call_media`, `put_media` | `strike` e as datas da média | troca S pela média |
| `ndf_media_flutuante`, `call_media_flutuante`, `put_media_flutuante` | `fixing` e as datas da média | S − média, e as opções sobre isso |
| `collar` | `strike` < `strike2`, `fixing` | compra a call do `strike2`, vende a put do `strike` |
| `call_spread`, `put_spread` | `strike` < `strike2`, `fixing` | diferença das duas opções |
| `digital_call`, `digital_put` | `strike`, `fixing` | `quantidade` em **reais**, se S > K ou se S < K |
| `call_knock_in`, `put_knock_in`, `call_knock_out`, `put_knock_out` | `strike`, `fixing`, `barreira`, `barreira_tipo`, `observacao`; `tocou` | a opção, se tocou ou se não tocou |
| `call_americana`, `put_americana` | `strike`, `fixing` (último dia de exercício) | exercício em qualquer dia |
| `call_lookback`, `put_lookback` | `fixing`, `observacao`; `strike` e `extremo` | sobre o máximo ou o mínimo. Sem `strike`, ele é o extremo oposto |
| `cds` | `strike` = spread contratado ao ano; `quebra_conjunta` | compra = comprar proteção |

| Coluna | Detalhe |
|---|---|
| `ativo` | `USDBRL`, um ativo de `ativos.csv`, um par de `moedas.csv` (`EURBRL`), uma commodity (`BRENT`) ou uma referência de `cds.csv` |
| `quantidade` | em unidades do ativo: dólares, barris, ações. No CDS, na moeda da referência |
| `fixing` | dia em que o preço é observado. No dólar, em geral dois dias úteis antes do pagamento, com a PTAX da véspera. **Confirme no contrato** |
| `media_inicio`, `media_fim` | todos os dias úteis entre as duas, com peso igual. Outra regra: `medias.csv` |
| `barreira_tipo` | `alta` (toca subindo) ou `baixa` (toca caindo) |
| `observacao` | `continua` ou `diaria` |
| `tocou` | `sim` se a barreira já foi tocada antes de hoje |
| `extremo` | máximo ou mínimo já observado |
| `quebra_conjunta` | peso do default simultâneo do cliente e da referência, 0 a 1 |

**Só commodity** (`ndf`, `call`, `put` e as três `_media`), sempre com liquidação em reais:

| `liquidacao` | `strike` em | Câmbio |
|---|---|---|
| `reais` | R$ | preço em US$ × PTAX |
| `dolar` | US$ | o resultado em US$ × PTAX |
| `fixo` | US$ | o resultado em US$ × `cambio_fixo` |

Em média com `reais` ou `dolar`, `ptax` diz se a PTAX é a de cada dia (`diaria`) ou a do último (`final`).

### `medias.csv` (opcional): `trade,data,peso`

Para médias que não são "todos os dias úteis de um intervalo". Os pesos somam 1. Deixe `media_inicio` e `media_fim` vazias.

### `extinguishers.csv` (opcional): `trade,referencia[,quebra_conjunta,recuperacao,salto_dolar]`

O trade acaba no default de alguém: `cliente`, ou o rating de um terceiro. Ver [extinguisher.md](../conceitos/extinguisher.md).

### `pernas.csv`: uma linha por perna de swap, cap ou floor

| Coluna | O que é |
|---|---|
| `trade`, `perna` | a perna é um nome livre, único no trade |
| `lado` | `recebe` ou `paga`. O swap tem uma de cada |
| `tipo` | tabela abaixo |
| `notional` | **original**, no `inicio`, na moeda da perna |
| `inicio` | início da perna, mesmo que já tenha passado |
| `taxa`, `percentual_cdi`, `tenor` | conforme o tipo |
| `acumulado` | fator do período em curso até hoje, **sem** o spread da perna: `1.0123` |
| `fixing`, `fixing_seguinte` | taxa Term SOFR já fixada do período em curso e do próximo |

| tipo | `taxa` | `acumulado` |
|---|---|---|
| `pre` | exponencial, úteis/252 | não usa |
| `cdi` | spread sobre o CDI, exponencial/252 (vazio = 0). `percentual_cdi`: 110% = `1.10` | CDI desde o início do período, **já com** o percentual |
| `ipca` | cupom real, exponencial/252, com principal corrigido | IPCA desde o **início da perna** |
| `ipca_reset` | idem, com a correção paga a cada período | IPCA desde o início do **período** |
| `usd` | linear, corridos/360 | não usa |
| `sofr` | spread linear/360 (vazio = 0). `tenor`: `1D`, `1M`, `3M`, `6M`, `12M` | só no `1D`. Nos outros, use `fixing` |
| `cap_cdi`, `floor_cdi` | strike, exponencial/252 | CDI do período |
| `cap_sofr`, `floor_sofr` | strike, linear/360 | como na `sofr` |

Numa perna com período em curso, `acumulado` ou `fixing` é obrigatório.

### `fluxos.csv`: `trade,perna,data,amortizacao`

Todas as datas de pagamento desde o `inicio`, **inclusive as passadas**, em ordem. O juro é calculado pelo programa. `amortizacao` é a parte do notional que sai naquela data, e a soma precisa dar o `notional`. Num swap bullet, zero em todas e o notional inteiro na última.

## 7. Saída

### `resultado.csv`: `nivel,id,grupo,medida,valor,erro_padrao,notional_brl`

`nivel`: `trade`, `perna` (id = `trade/perna`), `netting_set`, `carteira` ou `total`.

| medida | Sinal e significado |
|---|---|
| `mtm` | valor para o banco |
| `cva` | custo do default do cliente. Positivo = custo |
| `dva` | benefício do nosso default. Positivo = benefício |
| `fca`, `fba`, `fva` | custo de captar, ganho de aplicar, e `fva = fca − fba`. Positivo = custo |
| `colva` | efeito da remuneração do colateral. Positivo = custo |
| `mva` | custo de financiar a margem inicial que postamos. Positivo = custo. Não é simulado: `erro_padrao` vazio |

`erro_padrao` é o ruído do Monte Carlo. O FVA da carteira é a soma dos FVAs dos netting sets.

### `perfis.csv`: `netting_set,data,medida,valor`

As três são líquidas de colateral. `epe` e `ene` saem **descontadas** até hoje, e a `ene` é positiva. `pfe` é o quantil da exposição na data, sem desconto.

`epe` e `ene` saem nas datas mensais. O `pfe` sai também nas datas da grade do CSA, quando ela é mais curta que um mês.

O desconto fica **dentro** da média, cenário a cenário. Se a referência traz a EPE sem desconto, multiplicá-la pelo desconto do `DI` só aproxima: exposição e juros andam juntos. Trate a sobra como diferença de definição.

### `perfis_carteira.csv`: `nivel,id,data,medida,valor`

As mesmas medidas para cada `carteira` e para o `total`, nas datas mensais. O `pfe` é o quantil da soma por cenário, e não a soma dos PFEs. Só sai com todos os netting sets calculados.

### `perfis_diarios.csv` (com `--perfil-diario`): `nivel,id,data,pfe,origem`

Um PFE por dia útil. `origem`: `calculado` ou `interpolado`. Como interpola, e onde erra: [distribuir.md](distribuir.md#4-as-datas-do-pfe).

### `cenarios/` (com `--por-cenario`)

A exposição e os VAs de cada cenário, para juntar vários jobs: [distribuir.md](distribuir.md).

### `sensibilidades.csv` (com `--sensibilidades`)

Deltas, vegas e crédito de cada VA, por netting set, fator e faixa de prazo.

### `sensibilidades_carteira.csv` (com `--sensibilidades`): `nivel,id,tipo,fator,faixa,anos,cva,dva,fva,colva,mva`

A soma por `carteira` e do `total`. No crédito, cada netting set é um fator: fica uma linha por cliente. Só sai com todos os netting sets calculados.

## 8. Comparação com outro sistema

`referencia.csv` (`nivel,id,medida,valor[,erro_padrao]`) e, se houver, `referencia_perfis.csv` (`netting_set,data,medida,valor`) e `referencia_perfis_carteira.csv` (`nivel,id,data,medida,valor`) ficam na própria pasta da carteira, com as mesmas chaves e **a mesma convenção de sinal** da saída.

| O que | Aceito se |
|---|---|
| `mtm` de trade, perna ou netting set | diferença ≤ 0,5 bp do notional (`--mtm-bp`) |
| VAs | diferença ≤ 3 erros padrão + 2% (`--sigmas`, `--va-pct`) |
| perfis | diferença ≤ 5% do pico (`--perfil-pct`) |

O detalhe sai em `diferencas.csv`, ao lado do resultado, com a `situacao` (`ok`, `fora`, `falta_aqui`, `sem_referencia`) e uma `pista` quando a diferença parece um erro comum, como sinal trocado ou fator 100. A referência pode ser parcial.
