# 04 Um produto por vez

**Objetivo:** repetir a tarefa 03 para **um** produto novo. Abra uma sessão para cada um.

**Ordem sugerida:** outros swaps, NDF, opção de câmbio simples, collar e spread, NDF e opção de média, cap e floor, commodity, barreira, lookback, americana, CDS. Pule o que a carteira não tem.

## Passos

1. Leia a linha do produto na seção 6 do [formato](../formato_da_carteira.md) e o documento dele em `docs/conceitos/`.
2. Veja o mesmo produto em `data/carteira_exemplo`.
3. Escolha 3 a 5 trades: um novo, um em andamento, um de cada lado.
4. Estenda o adapter, grave `referencia.csv`, rode e compare com `--so-mtm`.
5. Rode de novo os produtos anteriores. Nenhum pode ter mudado.

## O que olhar em cada um

| Produto | Atenção |
|---|---|
| NDF | dia do fixing. Se já fixou, o valor em `fixings.csv` |
| Opção | prêmio fora do MtM. Vol da mesma data e strike |
| Média | lista exata das datas, pesos, e o que já fixou |
| Commodity | strike em R$ ou US$, PTAX diária ou final |
| Barreira e lookback | observação contínua ou diária, se já tocou, extremo até hoje |
| Cap e floor | convenção do strike, período em curso |
| CDS | spread contratado, recuperação da referência |

Em opções, use a **mesma vol** da origem. Se ainda não há adapter de vol, ponha a vol daquele strike em `vols_ativos.csv` só para o teste.

**Opção exótica:** os dois sistemas podem usar modelos diferentes. Confira antes a europeia de mesmo strike e prazo. Se ela bate, a diferença da exótica é de modelo: registre o tamanho e pergunte.

## Pronto quando

- MtM dentro da tolerância, ou diferença de modelo medida e aceita pela pessoa.

## Pare e pergunte se

- O contrato tem uma cláusula que o formato não representa. Não aproxime por outro produto.
