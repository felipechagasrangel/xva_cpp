# 02 Curvas e câmbio

**Objetivo:** `rodada.csv`, `curvas.csv`, `ativos.csv` e, se houver, `moedas.csv` e `fixings.csv`, para **uma** data.

**Antes:** convenções de curva e câmbio `provada` em `trabalho/convencoes.md`.

## Passos

1. Copie `tools/integracao/adapter_exemplo.py` para `trabalho/adapters/mercado.py` e deixe só a parte de mercado.
2. Uma curva por vez: `DI`, `USD` (cupom cambial), `SOFR`, `DAP`.
3. Para cada curva, refaça à mão o desconto do primeiro, de um do meio e do último ponto. Mostre a conta.
4. Confira o dólar a termo de um ano: `spot × desconto USD / desconto DI`, contra o termo da origem.
5. Para rodar o validador ainda sem os dados reais de vol, crédito e trades, gere a pasta do `adapter_exemplo.py` e copie dela os arquivos que faltam. Marque no diário que são **inventados** e serão trocados na 06.

## Pronto quando

- Três pontos por curva batem com a origem até a última casa informada.
- O dólar a termo bate.
- `--validar` não mostra erro em `rodada.csv`, `curvas.csv` nem `ativos.csv`, e cada aviso foi explicado.

## Pare e pergunte se

- Há mais de uma curva candidata para o mesmo papel (dois cupons, duas SOFR).
- A curva termina antes do trade mais longo. Não estenda por conta própria.
