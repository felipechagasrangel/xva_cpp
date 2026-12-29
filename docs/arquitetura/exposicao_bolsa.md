# Exposição do XVA a IBOV e S&P

A carteira pode não ter nenhuma operação sobre índice e mesmo assim perder quando a bolsa cai: o spread dos clientes abre, o dólar sobe, as vols sobem. A aba **Bolsa** da tela Carteira mede isso. O código está em [bolsa.py](../../tools/bolsa.py), e o teste, em `tests/test_bolsa.py`.

## A conta

```
efeito de uma queda de 1%  =  − soma dos fatores de  beta × sensibilidade
```

- **Sensibilidade:** quanto o XVA muda por unidade do fator. É a da rodada oficial, já gravada por netting set. Nada é simulado de novo.
- **Beta:** quanto o fator costuma mudar quando o índice **sobe** 1%.

Exemplo com números inventados, para o IBOV:

| Fator | Beta | Sensibilidade | Efeito de −1% |
|---|---|---|---|
| Spread de crédito | −6 bp | 2.000 por bp | +12.000 |
| Dólar | −0,3% | 8.000 por 1% | +2.400 |
| Juros | −3 bp | −1.000 por bp | −3.000 |
| **Total** | | | **+11.400** |

O XVA a deduzir sobe 11.400. O hedge aproximado é **vender** 11.400 ÷ 1% = 1,14 milhão em futuro de IBOV.

## Um índice ou os dois

IBOV e S&P andam juntos. Por isso há dois tipos de beta, e a tela mostra ambos:

| Beta | De onde vem | Pergunta que responde | Soma? |
|---|---|---|---|
| sozinho | uma regressão para cada índice | "caiu o IBOV: o que espero?" (inclui o que o S&P costuma fazer junto) | não |
| conjunto | os dois índices na mesma regressão | "caíram os dois" e o hedge com os dois futuros | sim |

Somar os dois números isolados contaria em dobro o movimento comum.

O S&P é medido **em dólar**. O efeito do câmbio aparece só na linha do dólar.

## Arquivo de betas

Um fator por linha. O exemplo, todo inventado, é `data/betas_ilustrativo.csv`.

```
tipo,fator,ibov,spx,ibov_junto,spx_junto,r2_ibov,r2_spx,r2_junto,observacoes,inicio,fim,origem
```

| `tipo` | `fator` | O beta é em |
|---|---|---|
| `credit` | rating do cliente | bp |
| `own_credit` | `own` | bp |
| `funding` | `funding` (captação e aplicação juntas) | bp |
| `col_spread` | `collateral` | bp |
| `curve` | nome da curva | bp |
| `future` | commodity (inclinação da curva futura) | bp ao ano |
| `spot` | nome do ativo | % |
| `spot_vol` | nome do ativo | pontos de vol |
| `curve_vol` | fator PCA, como `DI#0` | % da vol |

- As colunas de `r2_ibov` a `fim` podem ficar vazias. `origem` é obrigatória e aparece na tela.
- **Fator sem beta é erro.** A aba diz qual falta e não mostra número. Se a decisão for não mover o fator, escreva `0`.
- O arquivo é relido a cada consulta: ao corrigir um beta, basta recarregar a página.

## Estimar os betas

Se não houver betas oficiais, estime a partir de um histórico diário de níveis:

```powershell
py tools/estimar_betas.py trabalho/historico.csv trabalho/betas.csv --passo 5 --zero "col_spread|collateral"
```

O formato do histórico está no topo do script. Ele mostra cada beta com o erro padrão, e o R² vai para o arquivo.

- **`--passo 5`** usa variações de cinco datas. A B3 e Nova York fecham em horas diferentes, e a variação de um dia desencontrada reduz o beta.
- **R² baixo** significa que o fator anda por conta própria: o hedge com índice deixa quase todo o risco dele.
- **Beta menor que duas vezes o erro padrão** não se distingue de zero.

## Usar

```powershell
py tools/xva_portal.py --betas trabalho/betas.csv --open
```

`xva_dashboards.py` aceita a mesma opção. A demonstração (`demo.py`) já usa o arquivo inventado.

## Limites

1. **É linear.** Serve para 1% ou 2%. Numa queda de 20%, a exposição muda no caminho e os betas de crise são outros. Isso pede recálculo completo com os fatores deslocados, que **ainda não existe aqui**.
2. **Choque paralelo.** Um beta por curva, sem separar prazos curtos e longos.
3. **Beta do rating, não do nome.** Um cliente muito ligado à bolsa pode reagir mais que a média do seu rating.
4. **Histórico com os betas de hoje.** O gráfico no tempo mostra a mudança da carteira e do mercado, não a dos betas.
5. **Operação sobre índice** entraria à parte, como sensibilidade direta. Um ativo da carteira (`spot`) entra pelo beta dele, como qualquer fator.

## Confirmar no trabalho

- A unidade usada: R$ por 1%, por ponto ou por uma queda fixa.
- Se já existem betas oficiais, a janela e quem aprova.
- Se o número pedido é do XVA ou do MtM. Aqui é do **XVA**.
