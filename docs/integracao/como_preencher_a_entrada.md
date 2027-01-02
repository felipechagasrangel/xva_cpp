# Como preencher a entrada

Diretrizes para quem vai escrever o código que monta a [pasta da carteira](formato_da_carteira.md), em qualquer linguagem. O formato diz **o que é cada coluna**. Este texto diz **como preencher sem errar**, e dá mais espaço ao que a conferência automática não consegue pegar.

Os números são inventados.

## 1. Três etapas separadas

```
ler a origem  ->  traduzir  ->  gravar a pasta  ->  calcular_carteira --validar
```

| Etapa | Faz | Não faz |
|---|---|---|
| **Ler** | abre a fonte (banco, arquivo, mensagem) e entrega objetos simples | converter unidade |
| **Traduzir** | aplica convenções: unidade, sinal, nome, data | acessar a fonte, calcular preço |
| **Gravar** | escreve os CSVs, com os nomes de coluna exatos | decidir valor que falta |

Assim, quando a fonte mudar, só a primeira etapa muda. Se um dia um tradutor direto do sistema de origem substituir o código, as outras duas ficam.

**Uma pasta por carteira e por data.** Não sobrescreva a de ontem: ela é a prova do que entrou no cálculo, e a comparação entre dois dias precisa das duas.

**Grave numa pasta temporária e renomeie no fim.** Uma pasta pela metade pode parecer completa.

## 2. As cinco regras

1. **Falta de dado é erro, e nunca zero.** Ver a seção 3.
2. **Uma unidade só, convertida num lugar só.** Fração para taxa, vol, PD, LGD e correlação. Unidades, e não milhares, para dinheiro. Só o `funding.csv` usa bp.
3. **Tudo visto pelo banco.** O tamanho é positivo, e o sinal vai em `lado`.
4. **Produto ou código desconhecido para tudo,** com o id do trade na mensagem.
5. **Conte o que entrou:** trades na origem = gravados + recusados, com o motivo de cada recusa. Nenhuma conferência percebe um trade que não chegou à pasta.

## 3. Zero, vazio e "nunca" são três coisas

| Na pasta | Significa | Exemplo em `threshold_cliente` |
|---|---|---|
| `0` | o valor é zero | o cliente entrega colateral desde o primeiro real |
| `nunca` | não há limite | o cliente nunca entrega (CSA unilateral) |
| vazio | não se aplica | não há CSA |

**Cuidado com a origem.** Muitos formatos devolvem zero para um campo que ninguém preencheu: é o caso de um número simples em protobuf (proto3), de um `double` não inicializado, e de uma coluna vazia lida como número. O threshold esquecido vira "margem total", e o CVA sai baixo sem nenhum aviso.

Para cada campo que pode ser zero de verdade, descubra como a origem diz "não preenchido": um campo `optional`, uma marca de presença, um nulo. Se ela não diz, trate o zero como suspeito e liste os casos para alguém confirmar.

**Campos para sempre preencher, mesmo sendo opcionais.** Estes têm valor padrão, e o cálculo roda **sem avisar** que usou o padrão:

| Arquivo | Campo | Se faltar |
|---|---|---|
| `rodada.csv` | `caminhos` | 5000 |
| `rodada.csv` | `quantil_pfe` | 0.95 |
| `rodada.csv` | `lgd_propria` | 0.6 |
| `rodada.csv` | `fva_abate_colateral`, `ponderar_sobrevivencia` | `sim` |
| `netting_sets.csv` | `saldo_colateral` | o que o CSA exigiria para o valor de hoje |
| os três arquivos `_pfe` | todos | o PFE usa as vols e correlações dos VAs |
| `margem_inicial.csv` | o arquivo, ou um netting set nele | MVA zero |

## 4. Ordem de preenchimento

Cada passo só usa nomes que o anterior já criou:

| | Arquivo | Atenção |
|---|---|---|
| 1 | `rodada.csv` | a data da carteira, e não a de geração do arquivo |
| 2 | `curvas.csv` | fator de desconto, até o último pagamento de quem usa a curva |
| 3 | `ativos.csv` | `USDBRL` com a curva `USD`; `IPCA` sempre 1, com a curva `DAP` |
| 4 | `vols_curvas.csv`, `vols_ativos.csv`, `correlacoes.csv` | as **implícitas** |
| 5 | os mesmos três com `_pfe` | as **históricas** |
| 6 | `credito.csv`, `funding.csv` | inclua o rating `PROPRIO` |
| 7 | `netting_sets.csv` | rating que exista no passo 6 |
| 8 | `trades.csv`, `pernas.csv`, `fluxos.csv` | um produto por vez, começando pelo swap |
| 9 | `margem_inicial.csv` | só a que **nós** postamos. A remuneração é o spread sobre a curva livre de risco, em bp |
| 10 | `fixings.csv` e os demais | só se a carteira tiver |

## 5. Mercado

**Curvas.** A pasta quer desconto, e não taxa:

| A origem traz | Conta |
|---|---|
| taxa exponencial, dias úteis/252 | `(1 + taxa) ^ (-du/252)` |
| taxa linear, dias corridos/360 | `1 / (1 + taxa × dc/360)` |
| taxa contínua | `e ^ (-taxa × anos)`, com os anos na contagem da origem |

`USD` é o **cupom cambial**, e não a SOFR. Trocar as duas passa na conferência e erra todo fluxo em dólar. Teste: `spot × desconto USD / desconto DI` tem de dar o dólar a termo do mercado.

**Vol de curva.** É a vol **normal**, **ao ano**, da taxa **a termo contínua** que está a `mes` meses de hoje. Se a origem calibra outra coisa, converta:

| A origem traz | Conta |
|---|---|
| vol diária | × √252 |
| vol mensal | × √12 |
| vol lognormal da taxa | × a própria taxa a termo |
| vol da taxa exponencial `r` | ÷ (1 + r) |
| vol da taxa zero contínua, `v(T)` | `v(T) + T × (variação de v por ano de prazo)` |

**Componentes principais.** Um `fator` por componente, com o peso **já multiplicado** pelo desvio-padrão dele. Se a origem guarda autovetor e autovalor, é `autovetor × √autovalor`, e depois a conversão para ao ano. Não mexa no sinal de um componente sozinho: ele combina com o sinal das correlações daquele fator. Entre componentes da mesma curva, o par que não for escrito vale zero.

Teste: some os quadrados dos fatores num mês e tire a raiz. Tem de dar a vol total da taxa a termo naquele prazo.

**Vol de ativo.** É a média **de hoje até o prazo**, como o mercado cota, e não a vol de cada trecho.

**Correlações.** Todos os pares. Zero só se a correlação for zero: o par que falta é erro. Use vols e correlações da **mesma** calibração.

**Implícita e histórica.** A implícita vai nos arquivos normais, e só ela entra nos VAs. A histórica vai nos `_pfe`. Se faltar a implícita de algum fator, é comum usar a histórica no lugar: registre quais, porque a pasta não guarda essa informação.

## 6. Crédito, funding e CSA

| Campo | Certo | Erro comum |
|---|---|---|
| `pd` | acumulada desde hoje | a de cada ano |
| `lgd` | 1 − recuperação | a própria recuperação |
| `spread_bp` | 80 para 0,80% | 0.008 |
| `threshold_cliente` | até quanto o **cliente** pode nos dever sem entregar colateral | trocar com o `threshold_nosso` |
| `mpor_dias` | dias úteis, e 0 é um valor válido | usar 0 porque veio vazio |
| `frequencia_margem` | a do contrato | a da configuração geral |

**A grade de tempo não é um campo.** Cada netting set roda na `frequencia_margem` do seu CSA, e na mensal se não tiver CSA. O número de passos sai do vencimento mais longo. Se a origem traz uma discretização única para tudo, compare com a de cada CSA e pare se for diferente.

**O CSA é do netting set.** Se a origem repete o CSA em cada trade, confira que são todos iguais. Se um trade está fora do CSA, ele não cabe no mesmo netting set deste formato. Separá-lo em outro netting set só é correto se o contrato também não compensa os dois: caso contrário, a exposição sai errada. Pare e pergunte.

## 7. Trades

- **`notional` da perna é o original,** do dia do `inicio`. O atual sai das amortizações.
- **`fluxos.csv` leva todas as datas,** inclusive as passadas. As amortizações somam o notional.
- **`acumulado` é fator** (`1.0123`), até hoje, e sem o spread da perna.
- **`fixing` é o dia em que o preço é observado,** e `vencimento` é o do pagamento. No dólar costumam ser dias diferentes.
- **`quantidade` é na unidade do ativo:** dólares, barris, ações. Na digital, é em reais.
- **Pagamento de hoje não conta.**
- **Ids iguais aos da origem.** É o que permite comparar trade a trade.

Comece com **um swap e um NDF**, feche os dois, e só então passe ao produto seguinte.

## 8. Um construtor mínimo

Um NDF e um swap, sem CSA. O código usa `Folder`, de [formato.py](../../tools/integracao/formato.py), que recusa coluna com nome errado e só grava no fim. Em outra linguagem, a estrutura é a mesma.

```python
import sys
from datetime import date

from formato import LEG_COLUMNS, SET_COLUMNS, TRADE_COLUMNS, Folder, add_bd, amortization, df_exp252, df_lin360, schedule

TODAY = date(2026, 12, 23)
END = date(2028, 12, 26)


def required(obj, field):
    """O campo tem de existir e estar preenchido. Zero vale; vazio, nao."""
    if obj.get(field) is None:
        raise ValueError(f"{obj.get('id', '?')}: falta {field}")
    return obj[field]


def market(out):
    out.table("rodada.csv", ["item", "valor"])
    for item, value in dict(data=TODAY, caminhos=2000, quantil_pfe=0.95, lgd_propria=0.6, fva_abate_colateral=True, ponderar_sobrevivencia=True).items():
        out.add("rodada.csv", item=item, valor=value)
    out.table("curvas.csv", ["curva", "data", "desconto"])
    for year in (2027, 2028, 2029):
        day = date(year, 12, 27)
        out.add("curvas.csv", curva="DI", data=day, desconto=df_exp252(0.13, TODAY, day))
        out.add("curvas.csv", curva="USD", data=day, desconto=df_lin360(0.05, TODAY, day))
    out.table("ativos.csv", ["ativo", "spot", "curva"]).add("ativos.csv", ativo="USDBRL", spot=5.40, curva="USD")
    for tag, rate_vol, fx_vol in (("", 0.012, 0.15), ("_pfe", 0.010, 0.13)):  # implicita nos VAs, historica no PFE
        out.table(f"vols_curvas{tag}.csv", ["curva", "fator", "mes", "vol"]).table(f"vols_ativos{tag}.csv", ["ativo", "meses", "vol"])
        out.table(f"correlacoes{tag}.csv", ["a", "b", "correlacao"])
        for curve in ("DI", "USD"):
            out.add(f"vols_curvas{tag}.csv", curva=curve, fator=0, mes=0, vol=rate_vol)
        out.add(f"vols_ativos{tag}.csv", ativo="USDBRL", vol=fx_vol)
        for a, b, rho in (("DI#0", "USD#0", 0.1), ("DI#0", "USDBRL", 0.4), ("USD#0", "USDBRL", 0.0)):
            out.add(f"correlacoes{tag}.csv", a=a, b=b, correlacao=rho)


def credit(out):
    out.table("credito.csv", ["rating", "anos", "pd"]).table("funding.csv", ["curva", "ate_anos", "spread_bp"])
    for rating, pd in (("PROPRIO", 0.010), ("BBB", 0.020)):
        out.add("credito.csv", rating=rating, anos=1, pd=pd)
    for curve, bp in (("captacao", 80), ("aplicacao", 30), ("colateral_recebido", 0), ("colateral_entregue", 0)):
        out.add("funding.csv", curva=curve, spread_bp=bp)
    out.table("netting_sets.csv", SET_COLUMNS).add("netting_sets.csv", netting_set="NS1", carteira="CARTEIRA_1", rating="BBB", lgd=0.6, csa=False)


def ndf(out, t):
    amount, end = required(t, "amount"), required(t, "end")
    out.add("trades.csv", trade=t["id"], netting_set="NS1", produto="ndf", lado="compra" if amount > 0 else "venda", ativo="USDBRL",
            quantidade=abs(amount), strike=required(t, "strike"), fixing=add_bd(end, -2), vencimento=end)


def swap(out, t):
    size = required(t, "amount")
    dates = schedule(TODAY, required(t, "end"), 6)
    out.add("trades.csv", trade=t["id"], netting_set="NS1", produto="swap")
    out.add("pernas.csv", trade=t["id"], perna="pre", lado="recebe", tipo="pre", notional=size, taxa=required(t, "rate"), inicio=TODAY)
    out.add("pernas.csv", trade=t["id"], perna="cdi", lado="paga", tipo="cdi", notional=size, inicio=TODAY)
    for leg in ("pre", "cdi"):
        for day, paid in zip(dates, amortization("bullet", size, TODAY, dates)):
            out.add("fluxos.csv", trade=t["id"], perna=leg, data=day, amortizacao=paid)


PRODUCTS = {"NDF": ndf, "SWAP_PRE_CDI": swap}  # produto fora daqui para com erro


def build(trades, dest):
    out = Folder(dest)
    market(out), credit(out)
    out.table("trades.csv", TRADE_COLUMNS).table("pernas.csv", LEG_COLUMNS).table("fluxos.csv", ["trade", "perna", "data", "amortizacao"])
    for t in trades:
        if t["product"] not in PRODUCTS:
            raise ValueError(f"{t['id']}: produto {t['product']} sem tradutor")
        PRODUCTS[t["product"]](out, t)
    written = len(out.tables["trades.csv"][1])
    if written != len(trades):
        raise ValueError(f"{len(trades)} trades na origem e {written} na pasta")
    out.save()


if __name__ == "__main__":
    build([dict(id="N1", product="NDF", amount=1e6, strike=5.60, end=END),
           dict(id="S1", product="SWAP_PRE_CDI", amount=10e6, rate=0.135, end=END)], sys.argv[1])
```

Salve em `trabalho/construtor.py` e rode:

```powershell
$env:PYTHONPATH = "tools/integracao"; py trabalho/construtor.py trabalho/casos/minimo
```

```powershell
.\build\Release\calcular_carteira.exe trabalho/casos/minimo --validar
```

```powershell
.\build\Release\calcular_carteira.exe trabalho/casos/minimo --so-mtm --saida trabalho/saida/minimo
```

**Confira à mão.** O resultado fica em `trabalho/saida/minimo/resultado.csv`, e cabe numa calculadora.

O swap recebe 13,5% e paga CDI, com a curva a 13%:

```
cdi: vale o notional                                                 =  10.000.000,00
pre: 4 cupons semestrais e o principal, cada um × 1,13^(-du/252)     =  10.080.404,47
MtM = 10.080.404,47 - 10.000.000,00                                  =      80.404,47   programa: 80.404,47
```

O NDF observa o dólar em 21/12/2028 e paga em 26/12/2028:

```
desconto USD em 21/12 = 0,907887     desconto DI em 21/12 = 0,785048     desconto DI em 26/12 = 0,784287
dólar a termo         = 5,40 × 0,907887 / 0,785048                   =  6,244953
MtM                   = 1.000.000 × (6,244953 - 5,60) × 0,784287     =  505.828          programa: 505.827
```

O real de diferença é o arredondamento da curva para uma taxa por mês. Se o dólar a termo fosse o do dia do pagamento, daria R$ 508.730: é o tamanho do erro de trocar `fixing` por `vencimento`.

## 9. O que a conferência pega e o que não pega

`--validar` confere formato, nomes, datas, pares que faltam, ordens de grandeza e somas. Leia também os `AVISO`.

Ela **não tem como saber** destes erros, porque o valor errado também é possível:

| Erro que passa | Como descobrir |
|---|---|
| lado trocado | sinal do MtM de um trade contra a origem |
| cupom cambial e SOFR trocados | dólar a termo da seção 5 |
| recuperação no lugar da LGD | se a LGD é 60% e entra 40%, o CVA sai a 2/3 do certo |
| PD de cada ano que cresce com o prazo | o CVA dos prazos longos sai baixo |
| zero que era vazio | lista de zeros da seção 3 |
| threshold do cliente e o nosso trocados | EPE e ENE com CSA contra a origem |
| vol histórica nos VAs, ou implícita no PFE | compare as duas: se forem iguais, desconfie |
| vol de outra medida (zero, lognormal, mensal) | teste da soma dos quadrados, e EPE de um swap só |
| trade que não chegou à pasta | contagem da seção 2 |
| curva de outro dia | data da fonte gravada no log |

## 10. Antes de entregar uma pasta

- [ ] `--validar` sem `ERRO`, e cada `AVISO` explicado.
- [ ] Trades na origem = gravados + recusados.
- [ ] Lista dos campos em que se usou um valor padrão, ou nenhuma.
- [ ] Lista dos zeros suspeitos, conferida por alguém.
- [ ] Os três arquivos `_pfe` presentes.
- [ ] Data de cada fonte igual à da carteira.
- [ ] MtM por trade comparado com a origem, antes de olhar qualquer VA.
- [ ] Convenções novas registradas em `trabalho/convencoes.md`, com a [prova](convencoes_modelo.md).

Quando a pasta estiver válida, siga a [ordem de conferência](guia_de_adapters.md#4-como-conferir-na-ordem).
