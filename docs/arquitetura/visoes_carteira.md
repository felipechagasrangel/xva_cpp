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

A aba tem um quadro só dele, "Quem sofre", ordenado pela alta do CVA. Como ler:

- **Alta grande com CSA** é o caso a olhar primeiro. O CVA de hoje é pequeno e parece seguro, mas o colateral foi chamado antes do salto.
- **Variação negativa** é o cliente para quem vendemos dólar a termo: ele nos deve menos no pior momento.
- **"Vezes" alto com CVA pequeno** pode ser pouco dinheiro. Olhe a variação em reais antes.

O mesmo +20% vale para todos, e isso é uma simplificação: serve para achar os nomes. Para cobrar, use um salto por cliente, na cotação.

Só simula quem tem trade em dólar. Nos outros, nada muda.

O pior rating da escala não tem degrau abaixo e fica onde está. Por isso alguns clientes mostram zero nesse cenário.

## No tempo

O CVA é uma soma sobre as datas futuras: exposição × probabilidade de default no intervalo × LGD. A visão só não faz a última soma. O mesmo vale para DVA, FVA e ColVA.

"Quanto resta em 2 anos" é a parte do XVA de hoje que vem depois daquela data: a liberação esperada se nada mudar e ninguém quebrar. **Não é o XVA que será publicado daqui a 2 anos.** Faltam o juro sobre o saldo, a sobrevivência do cliente até lá e os trades novos.

## Uso do limite

Uso = pico do PFE 97,5% ÷ limite do netting set. No demo, os limites são inventados por rating. No trabalho, eles vêm do cadastro de crédito, e a definição de uso (pico, por prazo, com ou sem CSA) precisa ser a mesma da área de crédito.

## Custo

Medido no demo (12 datas, 16 netting sets, 1.000 cenários): 85 s de CPU, contra 39 s da rodada oficial e 109 s do explain. Quase tudo é o estresse, com seis simulações por netting set, mais uma para quem tem dólar. Os fluxos usam 2 cenários, e a visão no tempo, nenhum.

## Para levar ao trabalho

1. **No tempo** é o mais barato: grave a parcela de cada data antes de somar.
2. **Limite** só precisa do PFE que já existe e de um cadastro.
3. **Fluxos** saem do seu pricer, chamado por pagamento em t = 0. A soma com o MtM é o teste.
4. **Estresse** custa uma simulação por cenário de mercado. Sem AAD, isso é pouco perto dos bumps de delta. Comece por rating e funding, que não simulam nada.

Troque também o calendário: o demo só pula fins de semana ao gerar as datas de pagamento.
