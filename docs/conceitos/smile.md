# Smile: cada opção com a vol do strike dela

Código: [smile.hpp](../../include/qf/xasset/smile.hpp). Testes: `tests/test_smile.cpp`, e as partes de smile de `tests/test_commodity.py` e `tests/test_memoria.py`.

> **O que isto corrige:** o preço das opções, hoje e dentro dos cenários.
> **O que não corrige:** os cenários continuam sorteados com uma vol por ativo (§4).
> `data/smile_ilustrativo.csv` é **inventado**. Serve para ver o cálculo funcionar, não para tirar conclusão de preço.

## 1. A ideia

Black usa uma vol. O mercado cota outra para cada strike, porque a distribuição do ativo não é lognormal. O mais simples que respeita isso é continuar com Black e trocar a vol:

    vol da opção = vol do modelo × razão(K, T)        razão(K, T) = vol(K, T) / vol no dinheiro(T)

- O **nível** vem da calibração, como antes.
- A **forma** vem do arquivo. No dinheiro a razão é 1, e nada muda.

Por isso a vol no dinheiro do arquivo deve ser a mesma que calibrou o modelo. Se forem diferentes, o motor usa a do modelo e só aproveita a razão. Compare as duas antes de confiar no número.

**Exemplo**, call de dólar de 1 ano sobre US$ 1 milhão, com o smile inventado:

| Strike / forward | Sem smile | Com smile |
|---|---|---|
| 0,90 | 643.319 | 630.659 |
| 1,00 | 334.597 | 334.597 |
| 1,15 | 95.968 | 137.496 |
| 1,30 | 20.863 | 61.227 |

Longe do dinheiro o preço triplica. O tamanho é do smile inventado; a direção, não: quem vende essa call com uma vol só vende barato.

## 2. O arquivo

```
ativo,anos,tipo,chave,vol
USDBRL,1,delta,25,0.1840
BRENT,1,strike,95,0.36
```

| Coluna | O que é |
|---|---|
| `ativo` | `USDBRL`, `EQ1`... Na commodity, o código dela (`BRENT`), em US$ |
| `tipo` | `delta` ou `strike` |
| `chave` | delta de **call**, em %, ou o strike |
| `vol` | decimal: 0,16, e não 16 |

**Delta aqui é o do forward, sem prêmio:** `N(d1)`. Resolvendo para o strike:

    ln(K/F) = vol² T / 2 − vol √T · N⁻¹(delta)

Put de 25 é call de 75. Mercados de câmbio usam outras convenções (delta do spot, prêmio incluído). **Confira a da sua fonte antes de carregar:** com a convenção errada, o arquivo entra sem erro e os strikes saem deslocados.

O leitor recusa: menos de 3 pontos num prazo, pontos de um lado só do forward, repetidos, vol em % e arbitragem entre strikes (o preço da call tem de cair com o strike, e cada vez mais devagar). Arbitragem entre **prazos** não é conferida.

Entre os pontos, cúbica monótona. Fora deles, a vol fica constante. Entre dois prazos, a razão é interpolada na mesma distância do forward, em desvios.

**Usar o arquivo real:** guarde-o fora do projeto e passe o caminho em `--smile`. Cotações de bolsa têm termos de uso; os da B3, por exemplo, não permitem coleta automática.

```powershell
py tools/xva_portal.py --open --commodities data/commodities_ilustrativo.csv --smile data/smile_ilustrativo.csv
```

## 3. Que vol cada produto usa

| Produto | Smile | Strike que vale |
|---|---|---|
| Opção de dólar, de ação | do ativo | o do contrato |
| Opção asiática | do ativo | o do contrato; se a média começou, o que falta |
| Commodity, strike em US$ e quanto | da commodity em US$ | o do contrato, em US$ |
| Commodity, strike em R$ (composite) | dos dois, combinados | o do contrato, em R$ |
| Termo e NDF | nenhum | |
| Strike flutuante | nenhum | o strike é a própria média |

**Média iniciada.** Strike 5,60, metade dos dias já fixou a 5,20. O que falta precisa dar média 6,00 para a opção valer algo: a vol é a de 6,00.

**Composite.** Não há cotação de Brent em reais. Um strike em reais longe do forward pode ser alcançado pelo petróleo, pelo dólar ou pelos dois. O caminho mais provável divide a distância `k` (em log) pela participação de cada um na variância:

    k_petróleo = b k      k_dólar = (1 − b) k      b = cov(petróleo, preço em R$) / var(preço em R$)
    vol(K)² = vol_petróleo(k_petróleo)² + vol_dólar(k_dólar)² + 2 ρ vol_petróleo vol_dólar

É uma **aproximação**. Contra uma conta independente (as duas distribuições com smile, ligadas por correlação gaussiana), 1 ano:

| Strike / forward | Motor | Conta independente |
|---|---|---|
| 60% | 37,9% | 37,9% |
| 75% | 35,4% | 35,7% |
| 100% | 33,0% | 33,8% |
| 115% | 33,0% | 34,0% |
| 160% | 35,4% | 36,2% |

O maior erro é de 1,0 ponto de vol. Sem smile, seria de 4,9. Ele não some no dinheiro: as caudas gordas das duas pernas sobem um pouco a vol da combinação inteira, e a fórmula não vê isso.

## 4. O que fica de fora: os cenários

Os cenários são sorteados com a vol no dinheiro. Então o fim deles não conhece o smile. Call de strike 1,30 do §1:

| | Sem smile | Com smile |
|---|---|---|
| Preço hoje | 20.863 | 61.227 |
| Exposição média no vencimento, a valor presente | | 22.785 |
| CVA | 363,7 | 733,8 |

Se o modelo fosse consistente, a segunda linha seria 61.227. A opção é bem marcada durante a vida e "perde" o smile perto do vencimento. O CVA dobra, enquanto o preço triplica: **para opção comprada longe do dinheiro, o CVA continua subestimado.** Corrigir isso pede vol local ou estocástica na simulação.

Outros limites:

- **O strike fica parado** (*sticky strike*): se o dólar anda, a vol de cada strike é a mesma. O delta é o derivado dessa hipótese. Mesas que seguem *sticky delta* veem outro.
- **A vega é a da vol no dinheiro**, com a razão parada. Não há sensibilidade à inclinação nem à curvatura do smile.
- **Quanto:** o ajuste do forward (`ρ σ_c σ_X`) continua com as vols no dinheiro.
- **Choque de correlação** na cotação muda a vol no dinheiro do composite, mas não a razão.
- **Swaption e CDI** não têm smile.

## 5. Onde aparece

- **Tela do trader:** o quadro "Vol do strike" mostra, por opção, a vol no dinheiro e a usada. O nome do arquivo fica no topo. O Sales não recebe as vols.
- **Rodada:** `demo_carteiras --smile ARQ.csv`. As cotações do arquivo ficam paradas, e os strikes são refeitos com o forward de cada dia.
- **Explain:** a mudança do smile entra no degrau `vol`. Ela não entra no previsto, porque o hedge de vega é o da vol no dinheiro: aparece no slippage.
- **Memória de cálculo:** a aba Dados lista strike, vol no dinheiro, razão e vol usada, com fórmula. Passe o mesmo `--smile` da noite, ou a planilha é recusada.
- **PFE:** os cenários usam a vol histórica, e o valor futuro das opções usa o smile.

## 6. Como replicar num motor sem AAD

1. Monte a superfície uma vez por dia e converta delta em strike com o forward do dia.
2. Para cada opção, grave **um número**: a razão. O motor de cenários não precisa conhecer a superfície.
3. No Black de dentro do cenário, multiplique a vol pela razão.
4. Nos bumps de spot e de juros, **não** refaça a razão. Se um bump a refizer e outro não, os deltas deixam de ser comparáveis.
