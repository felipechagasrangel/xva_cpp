# 06 Vols, crédito e funding

**Objetivo:** trocar os últimos arquivos inventados pelos da origem e comparar, **nesta ordem**: EPE e ENE, PFE, CVA e DVA, FVA, ColVA.

**Antes:** tarefa 05 pronta.

## Passos

1. `vols_curvas.csv`, `vols_ativos.csv`, `correlacoes.csv`. Confira: a vol da taxa de um prazo é a raiz da soma dos quadrados dos fatores naquele mês. Refaça para dois prazos e compare com a origem.
2. Se o PFE da origem usa vols históricas, grave também os arquivos `_pfe`.
3. Compare **EPE e ENE** de um netting set com um só swap, sem CSA, em `referencia_perfis.csv`. Lembre: as nossas são descontadas.
4. Só quando a EPE fechar: o mesmo com CSA, depois o PFE.
5. `credito.csv`. Compare o CVA e o DVA.
6. `funding.csv`. Compare o FVA e o ColVA.
7. Aumente os cenários (`--caminhos 20000`) antes de discutir uma diferença pequena.
8. Procure restos: nenhum arquivo do caso pode vir ainda dos exemplos inventados.

## Pronto quando

- Perfis dentro de 5% do pico e VAs dentro da tolerância, nos 4 netting sets da 05.
- Diferenças que são de **modelo** (grade, número de fatores, forma do MPOR) estão medidas, uma de cada vez.

## Pare e pergunte se

- Para fechar o CVA seria preciso mexer na EPE que já batia.
- A origem só tem vols históricas, e os preços pedem implícitas.
