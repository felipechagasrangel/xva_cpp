# PTAX e fixings: o que é sorteado e o que já é número publicado

Um NDF de dólar não liquida pelo câmbio da nossa tela. Liquida pela **PTAX**, um número que o Banco Central publica. Uma média de petróleo liquida pelo **ajuste da bolsa**. Este capítulo diz o que o motor usa em cada data e por que isso aparece no explain.

Código: [fixings.hpp](../../include/qf/xasset/fixings.hpp) e `age()` em [explain.hpp](../../include/qf/xasset/explain.hpp). Testes: `tests/test_explain_commodity.cpp` e `tests/test_memoria.py`.

## 1. A regra

| Data do fixing | O que entra na conta |
|---|---|
| **Futura** | o câmbio **simulado** naquela data, em cada cenário |
| **Hoje ou passada** | o número **publicado**. É igual em todos os cenários |

Quando os outros textos dizem "PTAX" dentro do Monte Carlo, é o `USDBRL` simulado na data do fixing. Não há um fator de risco separado para a PTAX.

A troca é boa porque a PTAX do dia e o spot do fechamento são quase o mesmo número. Não são iguais por dois motivos:

- **Hora.** A PTAX é a média de quatro consultas do Banco Central, entre 10h e 13h. O fechamento é do fim da tarde.
- **Lado.** O contrato costuma usar a PTAX **venda**. O spot de fechamento costuma ser o meio entre compra e venda.

## 2. Exemplo

NDF asiático de 21 dias, 1 milhão de dólares. Hoje é dia de fixing: o spot fechou a 5,3052 e a PTAX foi 5,2893.

- Com o spot: o dia entra na média com 5,3052.
- Com a PTAX: entra com 5,2893.
- Diferença: `1.000.000 × (5,3052 − 5,2893) / 21` = **R$ 757** no MtM.

É pouco num dia, mas é **permanente**: o fixing não muda mais. Num NDF comum, que fixa num dia só, o mesmo desvio vale 21 vezes isso, R$ 15,9 mil. E é o tipo de diferença que a liquidação do contrato aponta.

## 3. PTAX de cada dia ou PTAX final

Numa média de commodity há uma escolha a mais: **quando** a média em dólar vira reais. O contrato diz qual das duas vale.

| | Conta | Fixings que o motor guarda |
|---|---|---|
| PTAX de cada dia | média de `preço × PTAX do dia` | strike em R$ e NDF: o produto, dia a dia. Opção com strike em US$: os dois números, separados |
| PTAX final | `média do preço × PTAX do último dia` | o preço em US$, dia a dia; a PTAX, só no último |

A tabela de produtos, com o que existe em cada forma, está em [commodities.md](commodities.md#3-os-produtos-três-formas-de-câmbio).

**PTAX do dia útil anterior.** Muitos contratos usam a PTAX de D-1. Isso não pede nada especial: a data que vale é a da publicação. Preencha `t_fix` ou `average` com o dia da PTAX, e não com o dia do pagamento.

## 4. O arquivo

```csv
data,ativo,valor
2026-01-08,USDBRL,5.3911
2026-01-08,BRENT,80.12
```

- `USDBRL`: PTAX venda. Commodity: preço oficial **em US$**, pelo código, sem o `BRL`. Outro ativo do mercado: o preço em reais.
- Só dias úteis.
- **Ativo que o arquivo não cita** usa o spot do fechamento.
- **Ativo citado com data faltando é erro**, e a rodada para. É de propósito: trocar a PTAX pelo spot em silêncio é pior do que parar.

```powershell
.\build\Release\demo_carteiras.exe --commodities data/commodities_ilustrativo.csv --fixings data/fixings_ilustrativo.csv
```

`data/fixings_ilustrativo.csv` tem números **inventados**, perto dos spots do mercado sintético, por 80 dias úteis. Com mais dias que isso, a rodada para e diz qual data falta.

## 5. O que muda na rodada

- **Carteira:** `age()` grava em cada trade o fixing publicado. Se passou mais de um dia, cada data recebe o seu número, e não o de hoje.
- **Explain:** aparece o degrau `fixing`, a PTAX no lugar do spot. Sem ele, a diferença cairia em `other`, que é o alarme, e pareceria erro de dado. Ver [explain_diario.md](../arquitetura/explain_diario.md#1c-fixing-oficial-e-commodity-em-dólar).
- **Memória de cálculo:** cada fixing já conhecido sai na planilha, com a data, a PTAX, o preço em US$ e a origem.
- **Banco:** o oficial do dia fica na tabela `market`, com `kind = 'fixing'`.

## 6. Para levar ao trabalho

1. **Descubra o que cada contrato usa:** PTAX venda ou outra taxa, de D ou de D-1, e qual vencimento da bolsa.
2. **Guarde o fixing junto do trade**, com a data. É entrada do cálculo como o strike. Sem ele, ninguém refaz o número de uma noite passada.
3. **Confira a hora da rodada.** O ajuste da bolsa pode sair depois do seu fechamento. Aí a noite usa o spot, e a correção aparece no explain do dia seguinte.
4. **Hedge.** Quem está hedgeado compra ou vende o dólar pela PTAX no dia do fixing, e não no fechamento. O degrau `fixing` mede o risco de não fazer isso.

## O que não cobre

- **A incerteza entre o spot e a PTAX no futuro.** O motor supõe que ela seja zero nos fixings que ainda vão acontecer.
- **Feriados.** O demo só pula fim de semana. No trabalho, a função que converte data em dia útil precisa do calendário real, e feriado em Nova York não é o mesmo que no Brasil.
- **SOFR e CDI publicados.** Eles acumulam a curva de ontem. Um valor diferente continua caindo em `other`.
