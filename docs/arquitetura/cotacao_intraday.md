# Cotação intraday e aprovação do FVA

Quando um cliente pede preço, a pergunta não é "qual o XVA deste trade?", e sim **"quanto este trade muda o XVA do netting set que já existe?"**.

```text
incremental = XVA(existentes + novos) − XVA(existentes)     ← o que se cobra
isolado     = XVA(só os novos)                              ← referência: quanto custaria sem netting
```

O mesmo swap pode custar R$ 10 mil para um cliente novo e **reduzir** o XVA de outro que já tem a posição contrária. Por isso o incremental pode ser negativo.

## Como rodar

```powershell
py tools/xva_quotes.py --open
```

Para ter também a carteira e o explain, com um menu entre as telas, use `py tools/xva_portal.py --open` no lugar deste.

O comando abre duas telas, cada uma com a sua chave no endereço:

1. O **Sales** preenche a tela em três passos (abaixo) e pede a cotação. CVA, DVA, ColVA, MtM e o perfil do PFE dos trades aparecem na hora; o FVA fica em aprovação.
2. O **trader** vê a distribuição do FVA, o MtM, o PFE, o efeito no netting set, os cenários e as sensibilidades. Pode recotar com ajustes. Aprova pela média, por um percentil ou por um valor manual com justificativa, e define a validade.
3. O **Sales** passa a ver o FVA e o total. Vencida a validade, o preço some e ele precisa pedir recotação, que volta ao trader.

### A tela do Sales

| Passo | O que se faz |
|---|---|
| 1. Cliente | **Cliente novo** (o padrão): rating e, se houver, os termos do CSA. **Netting set que já existe:** busca por nome, carteira, rating ou CSA (`carteira_2 bb`, `sem csa`); as opções aparecem conforme se digita. O CSA dele aparece, mas não se edita |
| 2. Operações | escolhe o **tipo** antes de ver os campos: swap com fluxos, taxa contra CDI, NDF, opção de câmbio ou de ação, e termo, NDF e opção de commodity (só com `--commodities`). "Incluir outra operação" repete a pergunta. Todas saem numa cotação só, com o netting entre elas |
| 3. Pedido | nome, observação |

**Commodity:** o pedido é em quantidade (barris, toneladas), e o notional sai dela ao preço de hoje. O campo **Câmbio** diz a forma do contrato: composite (strike em R$), strike em US$ ou quanto (com o câmbio fixo; em branco, vale o dólar de hoje). Nos asiáticos, **Conversão da média** escolhe entre a PTAX de cada dia e a do último dia, em qualquer NDF ou opção. A tela avisa se o prazo passa do último futuro cotado. Ver [commodities.md](../conceitos/commodities.md).

**CSA do cliente novo:** bilateral ou unilateral, e nesse caso de que lado. Pré x CDI de 5 anos, R$ 30 milhões, cliente A, mercado sintético, threshold zero e MTA de 500 mil:

| CSA | CVA | DVA |
|---|---|---|
| Sem CSA | 11.838 | 13.995 |
| Bilateral | 3.704 | 3.355 |
| Unilateral: só o cliente entrega | 1.683 | 16.030 |
| Unilateral: só nós entregamos | 14.526 | 1.812 |

O unilateral não é "metade bilateral, metade sem CSA", por causa do atraso do MPOR. Se só o cliente entrega, nunca temos colateral preso com ele: o CVA fica abaixo do bilateral. Mas, quando o MtM vira contra nós, ainda seguramos colateral dele por alguns dias: o DVA fica acima do sem CSA. No motor, quem não entrega tem um threshold que nunca se alcança.

Testes: `tests/test_csa.cpp` (motor) e `tests/test_csa.py` (tela, servidor, calculadora e banco). Os que valem refazer em outra implementação de CSA:

- **MPOR zero:** o unilateral é exatamente metade perfeito, metade sem CSA. Logo, toda a diferença da tabela vem do atraso.
- **Espelho:** inverter a carteira e o lado que entrega troca EPE com ENE.
- **MTA zero:** o saldo unilateral é a parte positiva (ou negativa) do bilateral, cenário a cenário. Por isso o ColVA bilateral é a soma dos dois unilaterais.
- **Conta fechada:** um NDF com o cliente entregando acima de H tem EPE = E[min(V⁺, H)], uma trava de duas calls de Black.
- **Quem não entrega:** threshold infinito dos dois lados = sem CSA.

No bilateral, threshold e MTA são de cada lado (o nosso vazio = igual ao do cliente). No unilateral, há um threshold só, e o MTA vale também para a devolução. Os demais termos: MPOR de 0 a 60 dias úteis, frequência da margem, e se o colateral recebido pode ser reusado. A cotação roda na frequência da margem: diária, semanal, quinzenal ou mensal; sem CSA, mensal ([a regra e o tempo de cada uma](../conceitos/credito_csa_xva.md#35-a-frequência-da-margem-escolhe-a-grade)). Os perfis saem sempre por mês. Sem reuso, ele protege do default, mas não financia a posição: o CVA é o mesmo e o FVA sobe.

**Rating do cliente novo:** a tela não sugere nenhum. Com `--credit-curves`, a chance de default vem da [curva da ANBIMA](#rating-pela-anbima); sem ele, de curvas inventadas, e a tela diz qual dos dois.

Em **SOFR x CDI**, o tenor escolhe entre SOFR diário (1D) e Term SOFR (1M, 3M, 6M, 12M), e a taxa é o spread sobre ela ([detalhes](../conceitos/taxas_flutuantes.md)). 

Swaps longos, com vários pagamentos e amortização, são montados perna a perna. As curvas são as da B3 ([como montar e de onde vêm](swaps_e_curvas_reais.md)).

Em **Cap e floor de juros**, o indexador é o CDI (e a tela pergunta de quanto em quanto tempo paga), a SOFR diária ou a Term SOFR. O strike é em % ao ano ([a conta e os limites](../conceitos/cap_floor.md)).

Em **Opção de câmbio** há call, put, collar, call e put spread e digital. O collar com um strike vazio sai de custo zero; na digital, o valor pedido é o que se paga ([a conta e os limites](../conceitos/opcoes_de_cambio.md)). Há também americana ([americana.md](../conceitos/americana.md)), knock-in, knock-out e lookback; o trader vê o preço com e sem o ajuste do smile ([barreiras.md](../conceitos/barreiras.md), [lookback.md](../conceitos/lookback.md)).

Taxa ou strike vazios: o motor acha o nível que zera o MtM (opções: à vista; cap e floor: o strike em que os dois valem o mesmo).

Os asiáticos de dólar (NDF, call e put) estão nos tipos **NDF de câmbio** e **Opção de câmbio**. O campo "Dias da média" é a janela, em dias úteis, que termina 2 dias antes do pagamento. Nos produtos "strike = média", o strike é a própria média, e o câmbio final é o do último dia dela. A conta está em [asiaticas.md](../conceitos/asiaticas.md).

Todo trade tem o campo **Extingue se quebrar**: o próprio cliente ou um terceiro, por rating. A taxa ao par já conta a chance de extinção. A conta está em [extinguisher.md](../conceitos/extinguisher.md).

**Configuração.** A tela `/config`, com a chave do trader, muda as premissas de todas as cotações:

| Premissa | Padrão | O que muda |
|---|---|---|
| MPOR | o de cada CSA | um número para todos os CSAs, novos e existentes. O Sales deixa de preencher o campo |
| Cenários | 5.000 | de 500 a 20.000 |
| Percentil do PFE | 95% | só o PFE |
| Câmbio no PFE | anda pelos juros | só o PFE; os VAs usam sempre o diferencial de juros |

- Cada cotação guarda a configuração com que foi calculada, e o trader a vê. O que já foi calculado não muda; recalcular ou recotar usa a atual.
- As mudanças ficam em `config.jsonl`, na pasta das cotações, com data e nome. A última linha vale também depois de reiniciar, no lugar do que foi passado na linha de comando.
- Não vale para o `calcular_carteira`: lá cada CSA tem o seu `mpor_dias`.

**MPOR 0** supõe que o cliente quebra no mesmo dia da última chamada. O risco que sobra é o que o threshold e o MTA deixam descoberto; com os dois em zero, CVA e DVA são zero. Num swap pré x CDI de 5 anos com CSA mensal, 5.000 cenários e números inventados:

| Threshold e MTA | CVA, MPOR 10 | CVA, MPOR 0 |
|---|---|---|
| zero | 1.888 | 0 |
| threshold zero, MTA de 500 mil | 5.976 | 5.692 |

**O MVA fica fora.** Na fileira dos VAs ele aparece com um traço, e não com zero. A margem inicial da carteira de hoje é conhecida, mas não a que o trade novo pediria ([mva.md](../conceitos/mva.md)).

**Custo do capital (KVA)** aparece só para o trader: o incremental e o "Total com KVA" na fileira dos VAs, e a conta num quadro abaixo, com o antes e o depois. Não entra no total nem na aprovação. Ele supõe que o cliente é o único do banco, então o capital de CVA sai maior que na carteira ([kva.md](../conceitos/kva.md#8-nas-telas)).

**Salto do dólar no default do cliente** vale para o netting set inteiro. É uma premissa de risco: o Sales não preenche, e o pedido sai com 0. O trader vê sempre o cenário de +20% e um quadro com o CVA e a perda de hoje em cada salto, de −20% a +30%. Ele pode impor outro número em *Ajustar premissas*. A conta está em [salto_cambio_default.md](../conceitos/salto_cambio_default.md).

**De onde vem a vol.** São dois mercados, com as mesmas curvas e os mesmos preços de hoje, e duas simulações:

| | Vol | Arquivo | Opção |
|---|---|---|---|
| CVA, DVA, FVA, ColVA | implícita | `data/implicito_DATA.txt` | `--market` |
| PFE | histórica | `data/mercado_DATA.txt` | `--market-pfe` |

Sem opção nenhuma, os dois são achados sozinhos pela data. O primeiro sai de `calibrar_mercado --quotes` ([como gerar](../conceitos/calibracao_hjm.md)). Se ele não existir, os VAs usam a vol histórica, e a tela do trader avisa. O trader sempre vê a origem das duas vols e quais fatores ficaram sem cotação de opção.

- **Opções:** no PFE, o câmbio anda com a vol histórica, mas o valor futuro da opção usa a implícita.
- **Drift do câmbio no PFE:** diferencial de juros. Com `--pfe-fx-drift zero`, o câmbio fica parado em média. O termo usado no MtM não muda.
- **Ajustes e cenários:** juros e câmbio valem para as duas simulações. O choque de vol só mexe nos VAs (e no valor das opções dentro do PFE).
- **Custo medido:** cotação de 0,68 s para 0,79 s num netting set existente; de 0,17 s para 0,20 s num cliente novo.

### Outras moedas

Sem mais nada, a moeda estrangeira é só o dólar. Para oferecer outras, passe o arquivo delas:

```powershell
py tools/xva_portal.py --open --currencies data/moedas_ilustrativo.csv --commodities data/commodities_ilustrativo.csv
```

Para apreçar cada opção com a vol do strike dela, acrescente `--smile data/smile_ilustrativo.csv` ([smile.md](../conceitos/smile.md)). O trader vê a vol no dinheiro e a usada; o Sales, não.

Esses arquivos são **inventados**, e o nome deles aparece no topo das telas. A lista de moedas vem do mercado carregado. Valem para câmbio x CDI, NDF, opções, asiáticas e a perna de taxa fixa do swap; SOFR só existe em dólar.

| O que muda | Sales | Trader |
|---|---|---|
| De onde veio a taxa da moeda | aviso ao escolher a moeda | aviso no topo |
| Trade passa do último termo cotado | aviso: taxa extrapolada | idem |
| Taxa é premissa | aviso | **só aprova com justificativa**, que fica no registro |
| Quanto o XVA muda se a taxa subir 1 ponto | não vê | tabela "E se a taxa da moeda estiver errada?" |

- **O choque de câmbio** dos cenários move todas as moedas juntas.
- **O salto no default** é só do dólar. Num trade em peso mexicano, o risco de o câmbio disparar junto com o default do cliente fica de fora, e as telas avisam.
- **Se o arquivo de mercado já tiver as moedas** (`calibrar_mercado --currencies`), não passe `--currencies` de novo: moeda repetida é erro.

Como a taxa sai do termo: [moedas_sem_curva.md](../conceitos/moedas_sem_curva.md).

**Vol de juros** troca a vol da PCA por Hull-White de 1, 2 ou 3 fatores na recotação, para ver quanto do FVA depende do modelo. Ver [vol_hull_white.md](../conceitos/vol_hull_white.md).

## Média, percentil e erro padrão

O FVA de cada cenário é o custo de financiar os trades naquele caminho de mercado.

| Número | O que diz | Para que serve |
|---|---|---|
| Média | custo esperado | é o preço do modelo |
| Percentil 75 | em 75% dos cenários o custo é menor ou igual a este | cobrar uma margem de risco sobre a média |
| Erro padrão | imprecisão da média por ter poucos cenários | decidir se precisa de mais cenários; **não** é risco de mercado |

A conta é feita **cenário a cenário**: FVA com os novos menos FVA sem eles, no mesmo sorteio (`stable_draws`). A diferença entre o P75 "com" e o P75 "sem" seria outra coisa, porque percentis não se subtraem.

## Com e sem o trade: VAs e PFE

Toda cotação já faz a conta **duas vezes**, com os mesmos cenários: o netting set como está e com os trades novos. O trader vê quatro linhas:

| Linha | O que é |
|---|---|
| Antes | o netting set de hoje |
| Depois | com os trades novos |
| Incremental | depois − antes: o que o trade causa. É o que se cobra |
| Só os novos, isolados | os novos num netting set só deles, com o mesmo CSA |

Incremental menor que o isolado: o netting ajuda. Os VAs são médias, então o incremental é uma subtração exata.

**O PFE é um quantil, e quantis não se somam.** Por isso o PFE do trade isolado não é o quanto ele acrescenta, e a comparação é feita data a data. A tela mostra dois números, porque respondem perguntas diferentes:

- **Pico depois, contra o limite:** o netting set cabe no limite com o trade?
- **Maior aumento, e quando:** onde o trade consome limite? O pico pode nem se mexer. Exemplo do demo: um NDF de 2 anos num netting set cujo pico é no ano 5. O pico não muda, mas o PFE sobe até 12 milhões perto do fim do segundo ano.

O percentil é 95% (`pfe_quantile`, em `gmc/config.hpp`). As telas mostram o percentil gravado em cada resultado; os que não o têm são de quando o padrão era 97,5%.

O Sales vê só o perfil e o pico do PFE dos trades pedidos, isolados. Não vê o PFE do netting set nem o limite. Cliente novo não tem limite cadastrado, e a tela diz isso.

Custo: a rodada "antes" é a mesma para todas as cotações daquele netting set no dia. Se a cotação ficar lenta, guarde-a de manhã, com os valores por cenário, e só a rodada "depois" é feita na hora. Aqui as duas são refeitas a cada pedido.

## Tempo e gregas na tela

**Tempo.** Nada é calculado antes do pedido. Enquanto calcula, a tela conta os segundos. Os cenários de estresse vão num [pedido à parte](fila_de_calculo.md) e aparecem depois do preço, sem apagar o que o trader estiver digitando. Depois, o Sales vê o tempo total, e o trader vê também cada etapa: fila, preparação, PFE, VAs, gregas e, à parte, o estresse. O servidor mede a fila e a calculadora inteira (eventos `priced` e `stressed`); a calculadora mede as próprias partes (`timing` no resultado).

VAs e gregas saem da mesma simulação. O tempo dos VAs é o de uma simulação sem gregas, medido nos cenários de estresse que a refazem; o que a simulação oficial leva a mais é o das gregas. Até o estresse chegar, os dois aparecem somados.

O tempo só vale para o número de cenários, o netting set e a máquina em que foi medido. O cartão mostra os três.

**DV01 por vértice.** Uma tabela por curva, com o vencimento de cada vértice: `DI1F28`, 03/01/2028. As datas, a conta e a diferença para a visão por faixa estão em [visoes_carteira.md](visoes_carteira.md#dv01-por-faixa-e-por-vértice). Cotação calculada antes desta visão não a mostra; recalcular resolve.

**Gregas por faixa de prazo.** O trader escolhe a medida (CVA, DVA, FVA, ColVA ou total) e vê cada fator aberto por prazo. Nos juros, as faixas são 0-3m, 3-6m, 6-12m e um por ano, e o choque é nos **forwards** da faixa. No crédito e no funding, são as faixas da curva.

## Ajustes e cenários

- **Ajuste** (trader): rating, juros, câmbio, vols e funding. Refaz a cotação inteira, com e sem os novos. A taxa dos trades não muda: ela foi definida no mercado do pedido.
- **Cenários** (tabela pronta): o mesmo choque, para ver a sensibilidade do preço. O de juros move a curva DI, e o de câmbio não mexe no IPCA. Rating e funding só reintegram os perfis; juros, câmbio e vol pedem duas simulações sem deltas cada.

## Rating pela ANBIMA

A ANBIMA publica por dia [curvas de spread de crédito por rating](https://www.anbima.com.br/pt_br/informar/precos-e-indices/curvas/curvas-de-credito.htm), extraídas de debêntures. A API [`curvas-credito`](https://developers.anbima.com.br/en/documentacao/precos-indices/apis-de-precos/debentures/) devolve `vertice_anos`, `aaa`, `aa` e `a`, e pede credencial.

```powershell
py tools/anbima_curvas.py curvas.json --unit pct -o out/curvas_credito.csv
```

```powershell
py tools/xva_quotes.py --credit-curves out/curvas_credito.csv --open
```

Três cuidados:

- **É curva por rating, não o rating do cliente.** O rating de cada contraparte vem do seu cadastro interno ou das agências.
- **Só há AAA, AA e A.** Para BBB e abaixo, o código aplica a variação da curva A sobre a curva que já existia, e a tela avisa que é extrapolação. Use a curva do risco de crédito se houver.
- **Spread não é PD pura.** A conversão é `H(T) = s(T)·T / LGD`, com LGD de 60%. O spread de debênture inclui prêmio de liquidez, então a PD sai alta.

A documentação não informa a unidade, então `--unit` é obrigatório: confira um valor conhecido. O conversor foi testado com arquivos no formato documentado, **não com um arquivo real da ANBIMA**.

## O que fica gravado

```text
<store>/quotes/date=AAAA-MM-DD/Q0001/
  request.csv      o pedido
  swaps.txt        os cronogramas, se houver swap com fluxos
  v1.json, v2.json cada cálculo, inclusive os recotados
  stress1.json ... os cenários de estresse de cada cálculo
  events.jsonl     quem fez o quê e quando; só cresce
```

O cálculo roda fora do site, numa calculadora que pega o pedido numa fila: veja [fila_de_calculo.md](fila_de_calculo.md). O evento `priced` guarda quem calculou e a versão do motor.

O estado da cotação é deduzido dos eventos. Isso dá a trilha de auditoria: média do modelo, valor aprovado, base escolhida, justificativa e quem aprovou.

## Desfecho e histórico

Depois da aprovação, o Sales registra se o cliente **fechou** ou **não fechou**, com motivo opcional. Vale também para uma aprovação vencida. O registro é final: para outro preço, é uma cotação nova. Fechada, a cotação continua mostrando o FVA ao Sales; perdida, não.

A tela **Histórico** (`/history`, só com a chave do trader) lê as cotações de todas as datas, até 250, e agrupa por trader, cliente, Sales, base, produto ou rating:

- **Margem** = FVA aprovado menos a média do modelo. Em bp ao ano, é a soma das margens dividida pela soma do valor de 1 bp: cotação grande e longa pesa mais.
- **Taxa de fechamento** = fechadas ÷ (fechadas + perdidas). Cotação sem desfecho registrado não entra; se o Sales só registra o que fecha, a taxa fica inflada.

Comparar margem e taxa de fechamento por cliente mostra onde a margem está custando negócios. Com poucas cotações por grupo, a taxa é só ruído.

## Excluir cotações (perfil admin)

A tela `/admin` tem chave própria: as chaves do Sales e do trader não excluem nada. Nela se marcam as cotações, de qualquer data, e se informa quem está excluindo e o motivo, que é obrigatório quando a cotação teve FVA aprovado.

**Excluir esconde, não apaga.** A cotação sai das telas do Sales e do trader, do histórico e das médias dele, e do SQLite na carga seguinte. No disco, é só mais uma linha em `events.jsonl` (`deleted`, com hora, nome e motivo), porque esse arquivo é a prova de quem aprovou qual FVA. A **Lixeira** da mesma tela restaura (`restored`), e a cotação volta na situação em que estava. O número de uma excluída não é reaproveitado.

Se uma cotação da lista não existe ou já foi excluída, nenhuma é excluída. A tela do admin não mostra VAs nem FVA.

No portal, quem entra pela página inicial vê todas as telas, inclusive esta. Para separar os perfis de verdade, falta o login corporativo.

## Onde o sigilo é garantido

No **servidor**, não na tela. No portal, a carteira e o explain também mostram FVA, então só abrem com a sessão de quem entrou pela página inicial; o link do Sales não a tem. Na cotação: a resposta ao Sales não contém o FVA, os percentis, os cenários nem os deltas antes da aprovação. Depois dela, só o valor aprovado e o total; a média do modelo e os ajustes continuam com o trader. O Sales é avisado de que houve ajuste, sem saber qual.

## Para levar ao trabalho

- **Login.** As chaves no endereço e o nome digitado servem ao protótipo. Troque pelo login corporativo.
- **Netting set real.** `demo_quote` usa carteiras sintéticas. Troque `sample::DailyBooks` pelo seu `Snapshot`; `price_quote` não muda.
- **Duas cotações ao mesmo tempo.** Cada uma é calculada contra a carteira oficial, sem as outras cotações abertas. Se as duas fecharem, a segunda foi cobrada sem contar a primeira: recote ao fechar.
- **FVA pelo líquido do livro.** Aqui o FVA é por netting set. Se o financiamento é do livro inteiro, o incremental correto é contra o livro.
- **Upfront com CSA.** Sem `set.balance`, o colateral de hoje é o exigido em V(0) já com os trades novos. Ao par não muda nada; com upfront relevante, informe o saldo real.

Código: `include/qf/xasset/quote.hpp` (cálculo), `apps/demo_quote.cpp` (calculadora), `tools/xva_quotes.py` (fluxo e servidor), `tools/web/quote_*` (telas). Testes: `tests/test_quote.cpp` e `tests/test_xva_quotes.py`.
