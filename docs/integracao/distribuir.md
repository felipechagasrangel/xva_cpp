# Distribuir uma carteira em vários jobs

Uma carteira grande não precisa rodar numa máquina só. Cada job calcula alguns netting sets e grava o que achou. No fim, um programa junta tudo e dá **os mesmos números** da rodada única. Se cada netting set roda na sua própria simulação, os arquivos saem iguais byte a byte.

## 1. Como rodar

Primeiro, veja a divisão:

```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --planejar 2
```

Depois, cada máquina calcula o seu pedaço. `--job 1/2` quer dizer "o primeiro de dois":

```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --job 1/2 --por-cenario --saida out/job1
```
```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --job 2/2 --por-cenario --saida out/job2
```
```powershell
.\build\Release\agrupar_carteira.exe out/job1 out/job2 --saida out/total --perfil-diario
```

Ninguém precisa distribuir listas: a mesma pasta dá sempre o mesmo plano, e cada job o refaz sozinho. Use as mesmas opções em todos, inclusive no `--planejar`: com `--sensibilidades`, os custos mudam, e o plano também. Para escolher à mão, use `--netting-set C1-NS1,C2-NS2`.

Cada job lê a pasta inteira e calcula só os netting sets dele, cada um **na grade do próprio CSA**. Um CSA diário roda na diária, mesmo ao lado de um mensal.

## 2. Por que netting set inteiro

- **O CSA é do netting set.** O threshold vale para a soma dos trades.
- **O AAD também.** A derivada de um trade depende de o total do netting set ser positivo ou negativo em cada cenário. Com os trades espalhados, seria preciso somar, devolver os pesos e fazer a volta em outra etapa.

## 3. O que se soma

| Resultado | Como junta |
|---|---|
| MtM, VAs, EPE, ENE | soma |
| Sensibilidades | as de cada netting set, lado a lado, em `sensibilidades.csv`. A soma por carteira e a do total, em `sensibilidades_carteira.csv` |
| Erro padrão | dos cenários somados |
| **PFE da carteira** | em cada cenário, soma o que **cada netting set** nos deve. Só então tira o percentil |

**Por que o PFE precisa dos cenários.** Dois clientes, três cenários, R$ milhões:

| Cenário | Cliente A deve | Cliente B deve | Soma |
|---|---|---|---|
| 1 | 10 | 0 | 10 |
| 2 | 0 | 9 | 9 |
| 3 | 2 | 1 | 3 |
| **Maior** | 10 | 9 | **10**, e não 19 |

Um cliente que nos deve não é abatido por outro a quem devemos: soma-se só a parte positiva de cada netting set.

Isso só funciona porque o cenário 2 é **o mesmo mercado** nos dois. O motor garante, mesmo com grades diferentes, desde que os jobs recebam a mesma pasta, com a matriz de correlação inteira.

Na carteira de exemplo, em 28/06/2027, o PFE total é de R$ 25,5 milhões. A soma dos quatro PFEs daria R$ 31,3 milhões.

## 4. As datas do PFE

| Arquivo | Datas |
|---|---|
| `perfis.csv`, por netting set | as mensais e, se o CSA é mais curto, todas as da grade dele |
| `perfis_carteira.csv` | as mensais, que existem em todas as grades |
| `perfis_diarios.csv`, com `--perfil-diario` | todo dia útil. A coluna `origem` diz `calculado` ou `interpolado` |

**A ordem é: somar os cenários, tirar o percentil, e só depois interpolar.** Interpolar cada cenário apaga parte da incerteza do meio do mês.

**A interpolação não é uma reta no tempo.** A incerteza cresce com a raiz do prazo, então ela é reta em $\sqrt{t}$:

$$PFE(t) = PFE_0 + (PFE_1 - PFE_0)\,\frac{\sqrt{t}-\sqrt{t_0}}{\sqrt{t_1}-\sqrt{t_0}}$$

Medido num swap de dólar de 2 anos sem CSA, contra a simulação diária com os mesmos cenários:

| Onde | Maior erro | Com a reta no tempo |
|---|---|---|
| Primeiro mês | 2,3% | 38% |
| Outros meses | 3,0% | não medido |
| **Mês que acaba num cupom** | **15,9%** | não medido |

**O mês do cupom é o limite do método.** A exposição salta no dia do pagamento, e a interpolação espalha o salto pelo mês. Ela também não vê o pico entre um pagamento e a chamada de margem. Para um netting set com CSA diário isso não acontece: nada nele é interpolado.

O perfil diário para na última data calculada, que fica a menos de um mês do último vencimento.

## 5. O que o job grava

Em `SAIDA/cenarios/`:

| Arquivo | Conteúdo |
|---|---|
| `00001_exposicao.f32` | exposição do PFE, `float32`, `[mês][cenário]`. Em reais, sem desconto, depois do CSA |
| `00001_vas.f64` | CVA, DVA, FVA e ColVA de cada cenário, `float64`, `[cenário][4]` |
| `indice.csv` | todos os netting sets da pasta, quais este job calculou, e o hash de cada arquivo |
| `lote.csv` | o que precisa ser igual em todos os jobs |
| `dias.csv` | a data de cada dia útil. O mês `m` é o dia útil `21 m` |

O número do arquivo é a coluna `ordem` do índice. Para ler em Python: `numpy.fromfile(arquivo, "<f4").reshape(-1, cenarios)`.

**Tamanho:** 4 bytes × cenários × meses. Com 5.000 cenários e 25 anos, 6 MB por netting set. O agrupador lê um por vez e guarda só as somas.

**Memória do job:** com CSA diário, o PFE usa 4 bytes × cenários × dias enquanto calcula. Em 25 anos e 5.000 cenários, cerca de 126 MB.

## 6. O que o agrupador recusa

| Situação | Mensagem |
|---|---|
| falta um netting set | `faltam netting sets: ...`, com os nomes |
| o mesmo em dois jobs | `netting set X repetido`, com as duas pastas |
| outra pasta, semente, data, programa ou número de cenários | qual item difere, e os dois valores |
| arquivo cortado ou trocado | o nome do arquivo |
| job que parou no meio | `sem cenarios/indice.csv`: o índice é o último a ser gravado |

`programa` é a data e a hora da compilação. Use **o mesmo executável** em todas as máquinas: compilar de novo em cada uma conta como outra versão.

## 7. Vários netting sets num Monte Carlo só

O job junta netting sets **da mesma frequência de margem** numa simulação. O mercado é simulado uma vez, e cada netting set tem o seu CSA, o seu rating e o seu funding.

40 netting sets inventados, em 20 threads, com os arquivos incluídos. Uma medição de cada:

| Trades em cada um | Sem sensibilidades | Com deltas e vegas |
|---|---|---|
| 1 | 4,1 s → 2,2 s (1,9x) | 2,6 s → 1,4 s (1,9x) |
| até 3 | 12,5 s → 7,2 s (1,7x) | 8,3 s → 5,2 s (1,6x) |
| até 10 | 21,3 s → 13,6 s (1,6x) | 17,6 s → 12,6 s (1,4x) |

A primeira coluna usou 5.000 cenários, e a segunda, 2.000: compare os ganhos, e não os segundos. Com mais trades por netting set o ganho cai, porque o preço dos trades passa a pesar mais do que o mercado, e ele não se divide.

**As derivadas saem separadas.** O motor guarda os deltas e as vegas de cada netting set numa conta própria. Só a simulação do mercado é comum, na ida e na volta do AAD.

**Os números não mudam:** os VAs, o EPE, o PFE e as sensibilidades de cada netting set diferem só no arredondamento (menos de uma parte em um bilhão). Para conferir, rode de novo com `--um-por-vez`.

**Quem roda sempre sozinho:**

| Netting set | Por quê |
|---|---|
| com média, barreira, lookback ou americana | o preço usa as datas da grade, e a grade conjunta tem as datas de pagamento dos vizinhos. O número mudaria com a companhia: pouco (até R$ 5 num CVA de R$ 60 mil, mas 0,4% no de um trade pequeno), só que o VA de um cliente não pode depender de quem está no job |
| com CDS, trade que se extingue ou salto do dólar | o crédito abre várias contas por cenário só para ele |

O job junta no máximo 32 de cada vez, e menos se a exposição passar de 256 MB.

## 8. Como o plano divide

Do netting set mais caro ao mais barato, cada um vai para o job que fica menos carregado com ele. O custo é relativo:

$$\text{custo} = N\,(100 + 15F) + \text{trades vivos} + 1{,}2\,\text{fluxos vivos} + \text{extra}$$

$N$ é o número de datas da grade e $F$ o de curvas e ativos. Trades e fluxos vivos são somados em todas as datas. O extra é das opções que olham o caminho.

Com sensibilidades, a conta é multiplicada por uns 3, e o CR01 de quem depende do crédito pede rodadas a mais.

Quem entra num job onde já há netting sets da mesma frequência **só paga o que acrescenta**: curvas que ainda não estavam lá e prazo maior. Por isso o plano tende a juntar quem usa os mesmos fatores.

**O quanto confiar:** a fórmula foi ajustada a tempos medidos em trades comuns, um netting set por vez. Nos mais comuns ela acerta dentro de uns 30%. O extra das opções de caminho, do crédito e das sensibilidades é uma estimativa grosseira. O plano equilibra jobs; não prevê minutos. Use mais jobs do que máquinas, e um erro de custo se dilui.

Um netting set nunca é cortado: se um só vale metade do custo, nenhum plano termina antes dele.

## 9. Pela fila

Em vez de ligar cada job à mão, um comando divide, calcula e agrupa:

```powershell
py tools/carteira_fila.py enviar data/carteira_exemplo --jobs 3 --saida out/lote
```

Várias pastas de uma vez, como a base e os choques, vão para uma subpasta da saída cada uma:

```powershell
py tools/carteira_fila.py enviar BASE CHOQUE1 CHOQUE2 --jobs 8 --saida out/noite --sensibilidades
```

Assim tudo roda nesta máquina. Com outras máquinas, a fila é o RabbitMQ, e o depósito é uma pasta que todas enxergam. O endereço vem de `XVA_RABBIT_URL`.

```powershell
py tools/carteira_fila.py calcular --fila rabbit --deposito PASTA_COMPARTILHADA
```
```powershell
py tools/carteira_fila.py enviar PASTA --jobs 8 --saida SAIDA --fila rabbit --deposito PASTA_COMPARTILHADA
```

O primeiro roda em cada máquina de cálculo. O segundo, só na que envia e recebe.

```text
 enviar ──pedidos──> [ carteira.pedidos.VERSAO ] ──> calcular (máquina 1), (máquina 2) ...
   ^                                                     │ saída de cada job
   │                                                     v
   └──avisos── [ carteira.resultados ]              [ depósito ] ──> agrupa, com todos prontos
```

**O pedido é pequeno.** Os CSVs vão para o depósito com o nome do próprio conteúdo. Num choque que muda só o dólar, apenas `ativos.csv` é um arquivo novo.

| Situação | O que acontece |
|---|---|
| uma pasta tem erro | nada é enviado, e a mensagem diz o arquivo e a linha |
| a máquina cai no meio de um job | o pedido volta para a fila. Na terceira queda, vira erro |
| um job falha | só aquela carteira fica sem resultado. As outras fecham |
| o envio é interrompido | o mesmo comando continua: o que já foi calculado está no depósito |
| o mesmo pedido chega duas vezes | o segundo devolve o que já está guardado, sem recalcular |
| a carteira já estava pronta | `ja estava pronta`, sem calcular nada |
| o programa foi recompilado, ou um CSV mudou | é outro lote, calculado do zero |

O resultado antigo é apagado no começo: se o lote falhar, ninguém toma o de ontem pelo de hoje. A situação fica em `lote.json`, na pasta de saída.

**Cuidados:**

- **Use `--caminhos` e `--sensibilidades` iguais aos da rodada que você quer comparar.** Eles fazem parte do lote.
- **Um envio por vez** no mesmo `vhost` do RabbitMQ. O segundo espera o primeiro. Para várias carteiras, passe todas as pastas no mesmo comando.
- **Jobs curtos.** O RabbitMQ costuma tomar de volta, depois de 30 minutos, um pedido sem confirmação (`consumer_timeout`). Se um job passar disso, aumente o número de jobs ou peça outro limite.
- **Os CSVs ficam no depósito** depois de agrupar, e uma cópia em cada máquina, em `out/carteira_fila`. São os dados da carteira: limpe de tempos em tempos e controle quem lê a pasta.

> **Não testado contra um RabbitMQ de verdade, nem em várias máquinas.** O teste usa um servidor simulado: confere a queda antes da confirmação, a repetição e a separação das filas.

## 10. O que ainda não faz

- **Dividir um netting set gigante** por cenários.
- **KVA da carteira.** O capital de CVA não se soma por cliente ([kva.md](../conceitos/kva.md#3-o-capital-de-cva-não-se-soma-por-cliente)).

Código: [group.hpp](../../include/qf/xasset/book_io/group.hpp) (a soma), [plan.hpp](../../include/qf/xasset/book_io/plan.hpp) (o plano) e [jobs.hpp](../../include/qf/xasset/book_io/jobs.hpp) (os arquivos). Testes: `test_jobs` e `test_planner`, em `tests/test_carteira.py`, `tests/test_gradients_by_set.cpp`, `tests/test_pfe.cpp` e `tests/test_carteira_fila.py` (a fila).
