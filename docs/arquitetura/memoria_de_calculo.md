# Memória de cálculo em Excel, para a auditoria

Pergunta: como provar o CVA e o FVA de um netting set numa data do passado?

Resposta curta: refaça **só aquele netting set**, com o mercado, os trades e a semente daquela noite, e entregue uma planilha **com fórmulas**. O auditor muda uma entrada e vê o resultado mudar.

```powershell
py tools/memoria.py out/xva.db --date 2026-01-12 --set C1-NS1 --set C1-NS2
```

Sai um arquivo por netting set em `out/auditoria`. Sem `--date`, usa a última data.

---

## 1. As abas

| Aba | O que tem | Tipo |
|---|---|---|
| Precos | valor V do netting set, cenário × data | número |
| Descontos | fator D, cenário × data | número |
| Sobrevivencia | sobrevivência e default por período, do cliente e nossa | fórmula |
| Conta | EPE, ENE, a captar, sobra e a parcela de CVA, DVA, FVA, ColVA e MVA de cada período | fórmula |
| Resultado | a soma, o oficial gravado na noite, a diferença e o erro padrão | fórmula |
| Colateral | saldo C do CSA, cenário × data (uma aba por CSA; não existe sem CSA) | número |
| Margem | a [margem inicial](../conceitos/mva.md) média de cada período, em reais de hoje (só se houver). O perfil original está em Dados | número |
| Fluxos | cada pagamento futuro, por trade, em valor esperado e presente. A soma tem de dar o preço de hoje | fórmula nas somas |
| Dados | origem da vol e da taxa de moedas sem curva própria, curvas de default e de FTP, LGD, termos do CSA, trades, commodities, fixings já conhecidos e smile | número, e fórmula em commodities, fixings e smile |

**A mesma coluna é a mesma data em todas as abas com datas.** O EPE da coluna H usa a coluna H de Precos, Descontos e Colateral.

As contas da aba Conta, por período de `t0` a `t1`:

    EPE     = média[ D × max(V − C, 0) ]            ENE   = média[ D × max(C − V, 0) ]
    captar  = média[ D × max(F, 0) ]                sobra = média[ D × max(−F, 0) ]
    CVA     = LGD × EPE × default do cliente no período × nossa sobrevivência em t0
    FVA     = (captar × captação − sobra × aplicação) × sobrevivência dos dois em t0 × (t1 − t0)

`F` é V − C. Se o CSA não permite reusar o que recebemos, só o colateral que **entregamos** entra em F.

**A aba Fluxos** liga a planilha ao que o auditor conhece: o contrato. Cada linha é um pagamento, com a data, do que ele depende (PRE, CDI, USDBRL, BRENTBRL...) e quanto se espera. A soma dos valores presentes é o MtM, e tem de ser igual à primeira coluna da aba Precos.

**Commodities.** Na aba Dados, a planilha refaz por fórmula o que o motor recebe: preço em R$ = preço em US$ × dólar, e vol em R$ a partir das duas vols e da correlação ([fórmula](../conceitos/commodities.md#2-vol-e-correlação)).

**Fixings já conhecidos.** Uma linha por data: trade, uso (média, PTAX do dia, câmbio final), peso, preço em US$, PTAX, valor usado e **origem** (`arquivo oficial` ou `spot do fechamento`). O auditor confere a PTAX no site do Banco Central. "Spot do fechamento" num contrato que liquida pela PTAX é um achado de auditoria.

**Smile.** Se a noite usou `--smile`, a aba Dados traz uma linha por opção: strike, vol no dinheiro, razão e vol usada (o produto das duas). Ver [smile.md](../conceitos/smile.md).

**Os arquivos da noite.** Se ela rodou com `--currencies`, `--commodities`, `--fixings` ou `--smile`, passe os mesmos arquivos a `memoria.py`. Sem eles, a conta não fecha com o oficial e a planilha não é gerada:

```powershell
py tools/memoria.py out/xva.db --set C2-NS2 --commodities data/commodities_ilustrativo.csv --fixings data/fixings_ilustrativo.csv
```

---

## 2. Por que refazer, em vez de guardar tudo

Guardar preços e descontos de todos os netting sets, todas as noites, é muito dado para poucos pedidos: 400 netting sets × 240 datas × 5.000 cenários dão 1,9 GB por matriz e por noite. Refazer um netting set leva cerca de um segundo.

Para isso funcionar, a noite precisa guardar o que **entra** no cálculo:

- mercado do dia: curvas, vols **dos VAs** (as implícitas, não as do PFE), correlações, spots, hazards e FTP;
- trades e CSAs do netting set, com os fixings já ocorridos e o saldo de colateral;
- semente, número de cenários e grade;
- **versão do código**. Modelo mudou, número mudou.

A prova de que nada disso se perdeu é o resultado: a ferramenta compara com o oficial gravado e **não gera o arquivo** se a diferença passar de R$ 0,01.

No demo, o mercado e os trades são sorteados de novo a partir de uma semente. No trabalho, essa é a parte a trocar: ler o arquivo da noite (em [demo_memoria.cpp](../../apps/demo_memoria.cpp), o trecho que monta o `Snapshot`).

Os sorteios precisam ser os mesmos com o netting set sozinho ou no meio da carteira. Aqui são, porque cada netting set já roda à parte na noite. Se a noite roda a carteira inteira de uma vez, os números aleatórios de cada fator não podem depender de quais outros fatores estão na rodada (`stable_draws`).

---

## 3. Até onde a planilha prova

- **Prova** a conta de V, D, C, crédito e FTP até o XVA.
- **Não prova** V em cada cenário: a matriz de preços é entrada. A aba Fluxos prova só a primeira coluna (t = 0), que é o MtM de hoje. As outras pedem validação do modelo à parte.
- **Não prova** o saldo de colateral: a aba traz o resultado do threshold, do MTA e do MPOR.
- O erro padrão ao lado do resultado diz quanto do número é ruído de simulação.

Mudar o FTP ou o default na aba Dados refaz tudo. A coluna Conferência passa a dizer DIFERENTE, como deve.

**Não atende** extinguisher com terceiro nem salto do dólar no default: ali o resultado mistura simulações com e sem o evento, e um cenário só não basta. A ferramenta avisa e para.

**Tamanho:** 1.000 cenários × 59 datas dão 1,4 MB. Com 5.000 cenários × 240 datas, espere perto de 20 vezes isso.

---

## 4. Conferência

- `test_views.cpp` refaz CVA e FVA a partir das matrizes, inclusive com dois CSAs por trade, um deles sem reuso.
- `test_memoria.py` gera os 16 netting sets de um dia e testa as recusas.
- `test_memoria.py` também gera os netting sets com commodity e confere fluxos, vol em reais e cada fixing.
- As fórmulas foram recalculadas no Excel, célula a célula, contra os valores gravados no arquivo (as abas Resultado, Fluxos e Dados de novo quando entraram as commodities: 77 fórmulas, nenhuma diferente). Esse passo é manual: o `ctest` não abre o Excel.
