# 05 Netting sets e CSA

**Objetivo:** `netting_sets.csv` completo e o MtM de cada netting set batendo.

**Antes:** todos os produtos dos netting sets escolhidos passaram na 04.

## Passos

1. Escolha 4 netting sets pequenos: um sem CSA, um com CSA bilateral, um unilateral (se houver) e um com vários produtos.
2. Escreva `trabalho/adapters/netting_sets.py`: carteira, rating, LGD e os termos do CSA.
3. Refaça à mão o colateral de hoje de um netting set com CSA: valor, threshold, MTA. Compare com o saldo da origem.
4. Confira que cada trade está num só netting set, e que nenhum ficou de fora.
5. Ponha o MtM por netting set em `referencia.csv`, rode sem `--so-mtm` e compare.

## Pronto quando

- O MtM dos 4 netting sets bate, com a mesma lista de trades nos dois sistemas.
- A conta do colateral de hoje fecha, ou a diferença tem explicação.

## Pare e pergunte se

- Threshold ou MTA estão em outra moeda. O formato pede reais.
- Não está claro qual lado entrega.
- Um netting set tem mais de um CSA. O formato aceita um só.
