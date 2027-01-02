# Guia de adapters

Um **adapter** lê a exportação de um sistema e grava a [pasta da carteira](formato_da_carteira.md). Ele traduz convenções, e não calcula preço. O motor não muda para caber num dado.

```
exportação do sistema  ->  adapter  ->  pasta da carteira  ->  calcular_carteira  ->  comparar_referencia
```

Exemplo pronto, com dados inventados em outro formato (`;`, vírgula decimal, dia/mês/ano, taxas em %):

```powershell
py tools/integracao/adapter_exemplo.py data/adapter_exemplo out/adapter_exemplo
.\build\Release\calcular_carteira.exe out/adapter_exemplo --validar
```

Vai escrever o seu próprio código, em vez de copiar o exemplo? As diretrizes, e os erros que a conferência não pega, estão em [como_preencher_a_entrada.md](como_preencher_a_entrada.md).

## 1. Onde fica cada coisa

| Lugar | Conteúdo |
|---|---|
| `tools/integracao/` | peças comuns: ler números, converter taxas, gravar a pasta, rodar lotes |
| `trabalho/` | adapters preenchidos, dados, resultados e a tabela de convenções. O git ignora esta pasta. **Nada dela vai para o repositório** |

Sugestão: `trabalho/origem/` (exportações), `trabalho/adapters/`, `trabalho/casos/<nome>/` (uma pasta por carteira e data), `trabalho/saida/`.

## 2. A tabela de convenções

A maior parte das diferenças entre dois sistemas é convenção, e não modelo. Por isso, antes de escrever um adapter, preencha [convencoes_modelo.md](convencoes_modelo.md). Cada linha tem uma **prova**: um número da origem refeito à mão. Convenção sem prova é palpite.

Quem decide a convenção é a pessoa responsável pelos dados. O adapter só a aplica.

## 3. Como escrever

1. Copie `adapter_exemplo.py` para `trabalho/adapters/`.
2. Uma função por arquivo de origem.
3. Use as peças de `formato.py`:

| Peça | Para quê |
|---|---|
| `rows(arquivo)` | linhas como dicionários, com `_linha` para as mensagens |
| `br_number`, `br_percent`, `br_date` | `1.234,56`, `13,75%`, `31/12/2026` |
| `df_exp252`, `df_lin360`, `df_cont` | taxa para desconto, conforme a convenção |
| `pd_from_spread` | spread para PD acumulada |
| `bd`, `add_bd`, `adjust`, `schedule`, `amortization` | dias úteis, cronogramas e amortizações |
| `Folder` | grava os CSVs e recusa coluna que não existe |

4. **Nunca preencha em silêncio.** Campo vazio, produto novo ou código desconhecido param com erro, mostrando arquivo e linha.
5. Conte: trades lidos = trades gravados + trades recusados, com o motivo de cada um.

Dentro de `trabalho/adapters/`, o começo do arquivo precisa achar `formato.py`:

```python
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools", "integracao"))
```

## 4. Como conferir, na ordem

Cada etapa só começa quando a anterior fecha:

| Etapa | Comando | O que prova |
|---|---|---|
| 1. A pasta é válida | `--validar` | formato, unidades, datas. Todo `AVISO` tem explicação |
| 2. MtM das pernas | `--so-mtm` | curva, contagem de dias, acumulado |
| 3. MtM dos trades | `--so-mtm` | lado, strike, fixing |
| 4. MtM dos netting sets | sem opção | nenhum trade faltando |
| 5. EPE, ENE e PFE | sem opção | vols, correlações, CSA |
| 6. CVA, DVA, FVA, ColVA e, se houver, MVA | sem opção | crédito, LGD, funding, margem inicial |

O MtM vem primeiro porque não tem ruído de Monte Carlo: a diferença é toda de dado ou convenção. Comparar VAs com MtM errado é perder tempo.

## 5. O que uma diferença costuma ser

| Sintoma | Suspeitos |
|---|---|
| sinal trocado em todos | ponto de vista do banco ou do cliente |
| fator 100, 1.000 ou 10.000 | %, milhares, bp |
| cresce com o prazo | convenção da taxa, ou curva errada (SOFR no lugar do cupom) |
| só nos trades antigos | `acumulado`, fixing, notional atual no lugar do original |
| só na perna em dólar | corridos/360 contra úteis/252, ou o spot do dia |
| um dia de juro | pagamento de hoje, ou data em feriado |
| só nas opções | vol à vista × a termo, smile, vol sem a parte dos juros |
| EPE bate, CVA não | PD condicional × acumulada, LGD, sobrevivência |
| EPE com CSA não bate | MPOR, MTA, threshold, saldo de hoje |
| EPE diverge mais no longo prazo | EPE com ou sem desconto |
| CVA bate, FVA não | curva de funding, colateral abatido ou não |

Quando sobrar uma diferença, reduza: um trade, uma perna, um pagamento, e refaça à mão.

## 6. Muitas carteiras de uma vez

```powershell
py tools/integracao/rodar_casos.py trabalho/casos trabalho/saida
```

Cada subpasta com `rodada.csv` é um caso. O resumo sai em `trabalho/saida/resumo.csv`, e a tela completa de cada caso em `saida.txt`. Um caso ruim não para os outros. Opções do comparador vão depois de `--`, por exemplo `-- --mtm-bp 1`.

## 7. Quando a suspeita é o motor

Monte um caso mínimo **com números inventados** que mostre a diferença: um trade, curva constante, conta à mão ao lado. Se ele não reproduz o problema, o problema está nos dados. Se reproduz, é esse caso que se leva para corrigir o motor, e nunca os dados reais.
