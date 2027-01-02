# Visões da carteira: fluxos, estresse, limite e tempo

A tela Carteira responde "quanto é o XVA hoje e de onde vem o risco". Estas quatro visões respondem as perguntas seguintes. O código está em `include/qf/xasset/views.hpp`, e o teste, em `tests/test_views.cpp`.

| Aba | Pergunta | Conferência |
|---|---|---|
| Fluxos | Quanto entra e sai, e quando? | soma dos valores presentes = MtM |
| Estresse | E se o mercado, o crédito ou o funding piorarem? | cada cenário = rodada completa com o mercado chocado |
| FTP | Quanto seria o FVA com outra curva de FTP? | com a curva do dia, a conta refaz o FVA oficial ([como funciona](fva_por_ftp.md)) |
| Bolsa | Quanto o XVA muda se o IBOV ou o S&P cair 1%? | a conta refeita dos CSVs, balde a balde ([como funciona](exposicao_bolsa.md)) |
| Memória de cálculo (Excel) | Como a auditoria refaz o XVA de um netting set? | a planilha refaz o XVA oficial ([como funciona](memoria_de_calculo.md)) |
| No tempo | Em que ano nasce o XVA de hoje? | soma dos períodos = XVA oficial |
| Exposição e limites | Quem está perto do limite de crédito? | usa o PFE já gravado |

Em todas, escolha **Todas** no filtro Carteira para ver as carteiras juntas. As contas são por netting set e só depois somadas: não há compensação entre clientes, e o FVA da carteira continua sendo a soma dos FVAs.

## Fluxos

Cada pagamento de cada perna vira um trade sozinho, e o motor o precifica. Assim opções, convexidade e fixings já ocorridos entram do mesmo jeito que no MtM oficial.

- **Valor presente:** o que o motor devolve para aquele pagamento.
- **Valor esperado:** valor presente ÷ fator de desconto até a data. Num fluxo fixo, é o próprio fluxo. Num período de CDI, é saldo × (1 / P − 1) mais a amortização.
- **Saldo:** o notional que falta amortizar. Sem perna CDI (NDF, opção), o notional sai no último pagamento.

Exemplo: 100 de saldo, DI contínuo de 12%, parcela de 40 em meio ano. Juros = 100 × (e^0,06 − 1) = 6,18. Valor esperado = 46,18. Valor presente = 46,18 × e^−0,06 = 43,49.

> O valor esperado é uma média neutra ao risco, não uma previsão de caixa. Para liquidez, use também um percentil ruim.

## Estresse

Os mesmos nove choques para todos os netting sets: rating de todos um degrau pior, juros ±100 bp, câmbio ±10%, vols +20%, funding +25 bp, um combinado e o dólar +20% no default do cliente. Com commodities no mercado há mais dois: preço em US$ +20% e −20%, com o dólar parado.

**Rating e funding não precisam de simulação nova.** A exposição não muda, só os pesos. Basta refazer a integral com as curvas novas. Os de mercado simulam de novo, com os mesmos sorteios, para a diferença não ser ruído.

**Resultado = variação do MtM − variação do XVA**, sem o hedge. Os choques são escolhas nossas, em `book_shocks()`: troque pelos cenários da sua área de risco.

### O salto do dólar no default

É diferente dos outros. "Câmbio +10%" pergunta o que acontece se o dólar subir **hoje**. O salto pergunta quanto perdemos a mais se o dólar subir **justamente quando o cliente quebra**. O MtM de hoje não muda. O modelo está em [salto_cambio_default.md](../conceitos/salto_cambio_default.md).

A aba tem três quadros sobre ele:

- **Quem piora:** direção (*wrong-way* ou *right-way*), CVA sem salto e com +20%, e quanto o CVA anda por ponto a mais. Ordenado pela alta do CVA.
- **Perda se o cliente quebrar hoje:** como está e com o dólar +20%. Um cliente por vez: não some como se todos quebrassem juntos.
- **CVA em cada salto,** de −20% a +30%.

As contas estão em [salto_cambio_default.md, seção 8](../conceitos/salto_cambio_default.md#8-quanto-se-perde-e-quanto-disso-é-o-salto). A tabela gravada é a `default_jumps`. Rodadas de antes dela mostram só o quadro antigo, com +20%.

Como ler o primeiro:

- **Alta grande com CSA** é o caso a olhar primeiro. O CVA de hoje é pequeno e parece seguro, mas o colateral foi chamado antes do salto.
- **Variação negativa** é o cliente para quem vendemos dólar a termo: ele nos deve menos no pior momento.
- **"Vezes" alto com CVA pequeno** pode ser pouco dinheiro. Olhe a variação em reais antes.

O mesmo +20% vale para todos, e isso é uma simplificação: serve para achar os nomes. Para cobrar, use um salto por cliente, na cotação.

Só simula quem tem trade em dólar. Nos outros, nada muda.

O pior rating da escala não tem degrau abaixo e fica onde está. Por isso alguns clientes mostram zero nesse cenário.

## Capital

Quanto capital cada netting set consome e quanto custa carregá-lo até o vencimento (KVA). Os campos de custo e de capital/RWA mudam os números na hora.

- O KVA aparece **ao lado** do XVA total, e nunca dentro dele. A Visão geral mostra o KVA junto dos outros VAs e o "Total com KVA", com o custo e o capital/RWA digitados aqui. O "Total a deduzir do MtM" continua sem ele, e inclui o [MVA](../conceitos/mva.md).
- "KVA CVA" já tem a diversificação entre todas as contrapartes, mesmo com uma carteira só na tela. "Se sozinho" é sem ela.
- "Exposição por" diz se foi SA-CCR simplificado ou só EPE. Um aviso embaixo diz o motivo de cada EPE.

Contas e limites em [kva.md](../conceitos/kva.md#8-nas-telas). Tabela gravada: `capital`. Rodadas de antes dela mostram um aviso no lugar.

## No tempo

O CVA é uma soma sobre as datas futuras: exposição × probabilidade de default no intervalo × LGD. A visão só não faz a última soma. O mesmo vale para DVA, FVA e ColVA.

"Quanto resta em 2 anos" é a parte do XVA de hoje que vem depois daquela data: a liberação esperada se nada mudar e ninguém quebrar. **Não é o XVA que será publicado daqui a 2 anos.** Faltam o juro sobre o saldo, a sobrevivência do cliente até lá e os trades novos.

## Uso do limite

Uso = pico do PFE 95% ÷ limite do netting set. No demo, os limites são inventados por rating. Numa mesa real, eles vêm do cadastro de crédito, e a definição de uso (pico, por prazo, com ou sem CSA) precisa ser a mesma da área de crédito.

## Custo

Medido no demo (12 datas, 16 netting sets, 1.000 cenários): 85 s de CPU, contra 39 s da rodada oficial e 109 s do explain. Quase tudo é o estresse, com seis simulações por netting set, mais uma para quem tem dólar. A escada do salto soma cinco para quem tem dólar, e não entrou nessa medição. Os fluxos usam 2 cenários, e a visão no tempo, nenhum.

## Para levar ao trabalho

1. **No tempo** é o mais barato: grave a parcela de cada data antes de somar.
2. **Limite** só precisa do PFE que já existe e de um cadastro.
3. **Fluxos** saem do seu pricer, chamado por pagamento em t = 0. A soma com o MtM é o teste.
4. **Estresse** custa uma simulação por cenário de mercado. Sem AAD, isso é pouco perto dos bumps de delta. Comece por rating e funding, que não simulam nada.

Troque também o calendário: o demo só pula fins de semana ao gerar as datas de pagamento.

## DV01, por faixa e por vértice

A aba Sensibilidades e a tela do trader têm as duas visões do mesmo risco de juros:

| | Por faixa de prazo | Por vértice da curva |
|---|---|---|
| O que sobe 1 bp | os **forwards** da faixa, por exemplo de 1 a 2 anos | a **taxa zero** de um vencimento, com as dos outros paradas |
| Serve para | ver em que período está o risco | montar o hedge com o contrato daquele vencimento |

| Curva | Vértices | Taxa |
|---|---|---|
| DI | contratos de DI1: 3 primeiros meses, trimestres até 2 anos, depois janeiros | 252, composta |
| USD | os mesmos meses, com o código do DDI | linear/360 |
| DAP, NTNB | 15 de maio dos anos ímpares e 15 de agosto dos pares, como as NTN-B | 252, composta |
| SOFR e as outras moedas | 1, 3, 6 meses, 1 a 5, 7, 10, 15, 20 e 30 anos | linear/360 |
| Curva futura de commodity | os mesmos prazos padrão, e não os vencimentos dos contratos | inclinação ao ano, contínua |

- **Datas:** feriado e fim de semana passam para o dia útil seguinte, sempre no calendário nacional, inclusive no dólar.
- **Conta:** nada é recalculado. O motor já dá o risco de cada mês, e entre dois vértices a forward é constante. Subir o vértice sobe os forwards desde o anterior e desce os até o próximo. Por isso vértices vizinhos podem ter sinais contrários.
- **Soma:** a dos vértices é um pouco menor que a das faixas no DI, porque 1 bp na taxa 252 composta vale `1/(1+r)` bp na contínua que o motor usa.
- **Taxa zero, e não par:** no DI é a taxa do próprio contrato. No SOFR, o swap de mercado cota a taxa par, e o DV01 dele é outro.
- **SOFR e USD:** o da SOFR sobe só ela, com a USD parada. O da USD sobe as duas, com o spread parado.
- **Trocar os vértices:** `RULES`, em `tools/vertices.py`.

Teste: `tests/test_vertices.py` sobe a taxa de cada vértice, remonta a curva dia a dia e compara. Com forward constante, a diferença relativa é de 1e-11. Com degraus entre os vértices chega a 6e-4, porque o motor guarda a média do mês e o vértice pode cair no meio dele.
