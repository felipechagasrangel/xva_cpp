# 03 Swap simples

**Objetivo:** o adapter de `trades.csv`, `pernas.csv` e `fluxos.csv` para o swap mais comum da carteira, batendo o MtM **perna a perna**.

**Antes:** tarefa 02 pronta.

## Passos

1. Escolha 5 swaps do mesmo tipo: um novo, um antigo, um com amortização, um que recebe pré e um que paga pré.
2. Escreva `trabalho/adapters/swaps.py`. Todo outro produto para com erro.
3. Grave `referencia.csv` na pasta do caso, com o MtM de cada trade e, se houver, de cada perna (`id` = `trade/perna`).
4. Rode e compare:

```powershell
.\build\Release\calcular_carteira.exe trabalho/casos/swaps --so-mtm --saida trabalho/saida/swaps
```
```powershell
.\build\Release\comparar_referencia.exe trabalho/saida/swaps trabalho/casos/swaps
```

5. Comece pelo swap **novo**: não tem acumulado nem amortização. Só depois os outros.
6. Para cada diferença, use a tabela da seção 5 do [guia](../guia_de_adapters.md). Reduza a uma perna e a um pagamento.

## Pronto quando

- Os 5 swaps estão dentro de 0,5 bp do notional, perna a perna.
- O adapter roda em todos os swaps desse tipo, e `lidos = gravados + recusados`.

## Pare e pergunte se

- Uma diferença só some mudando uma convenção `provada`.
- A referência só traz o total do trade. Peça as pernas: sem elas, dois erros podem se cancelar.
