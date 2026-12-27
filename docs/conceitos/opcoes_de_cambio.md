# Opções de câmbio: europeia, collar, spread e digital

Código: `european_on`, `collar_on`, `spread_on`, `digital_on` em [builders.hpp](../../include/qf/xasset/gmc/builders.hpp), e `forward_variance` em [engine_vol.hpp](../../include/qf/xasset/gmc/engine_vol.hpp). Testes: `tests/test_fx_options.cpp` e `tests/test_fx_options.py`.

> **Em uma frase:** os quatro produtos são somas de calls e puts, com fórmula fechada em cada cenário. Nenhum precisa de AMC.
> **O que mais importa aqui:** a vol da opção longa não é só a do câmbio. Os juros entram, e em 5 anos pesam 21% do prêmio (§3).

## 1. Os produtos

O câmbio fixa 2 dias úteis antes do pagamento, como no NDF.

| Produto | Montagem | Para quem |
|---|---|---|
| Call, put | uma opção | importador (call) ou exportador (put) que aceita pagar prêmio |
| **Collar** | compra call de strike alto, vende put de strike baixo | quem quer teto e aceita um piso para pagar menos prêmio |
| **Call spread** | compra call do strike menor, vende a do maior | proteção até um limite |
| **Put spread** | compra put do strike maior, vende a do menor | o espelho |
| **Digital** | paga um valor fixo em reais se o câmbio passar do strike | aposta em direção, ou parte de um estruturado |

**Contas que têm de fechar:**

    call − put = NDF                       collar de strikes iguais = NDF
    call spread = call(K1) − call(K2)      digital de alta + digital de baixa = valor fixo descontado

**Collar de custo zero:** informe um strike e deixe o outro vazio. O motor acha o que zera o MtM. Se a put já vale mais que qualquer call possível (strike acima do termo), não há solução, e o erro diz isso.

**No XVA:** opção comprada só tem CVA. O collar pode valer para os dois lados, então tem CVA e DVA, como o NDF.

## 2. A digital é um call spread estreito

A digital é montada com duas calls, a 0,5% de cada lado do strike:

    digital ≈ P / (K2 − K1) · [ call(K1) − call(K2) ]        K2 − K1 = 1% de K

Por que não usar direto a fórmula `P · N(d2)`?

**1. Com smile, ela está errada.** A digital é a inclinação do preço da call em relação ao strike. Se a vol muda com o strike, essa inclinação tem mais um termo:

    digital = P · N(d2) − vega · dvol/dK

Com o smile inventado do projeto, em 2 anos, valor pago de R$ 1 milhão:

| Strike / termo | Só N(d2) | Com a inclinação | Motor |
|---|---|---|---|
| 0,95 | 418.236 | 385.958 | 385.988 |
| 1,00 | 347.651 | 308.679 | 308.717 |
| 1,10 | 233.157 | 181.801 | 181.840 |

No último, `N(d2)` erra 28%. O spread usa a vol de cada ponta e pega o termo sozinho.

**2. A derivada existe.** O degrau tem derivada zero em quase todo cenário, e o AAD devolveria delta zero depois do fixing. O spread é uma rampa.

**Quanto custa a aproximação:** até 0,02% do preço sem smile, para strikes de 0,8 a 1,3 vez o termo. Com largura de 5% seria 0,5%. Mesas costumam usar uma largura maior, só para um lado, como margem de hedge: é o parâmetro `width`.

## 3. A vol dos juros também entra

A opção é sobre `S(T)`, que é igual ao **câmbio a termo** no vencimento. O termo é

    F(t,T) = S(t) · P_estrangeira(t,T) / P_doméstica(t,T)

e balança por três motivos: o câmbio, os juros daqui e os de fora. A variância certa soma os três e as correlações, passo a passo:

    var(t) = Σ_m dt · a' ρ a        a = ( σ do câmbio,  + carga dos juros daqui,  − carga dos de fora )

A **carga** é quanto o choque mexe em `∫ f` até T, a mesma conta do [cap](cap_floor.md#2-a-fórmula). Ela cresce com o prazo. Por isso o efeito some em 3 meses e domina em 10 anos.

**O motor ignorava os juros até 27/12/2026.** Foi achado ao comparar a fórmula com o contrato simulado. Call no termo sobre US$ 1 milhão, no arquivo de mercado de 23/12/2026 (vols históricas, câmbio a 11,7%):

| Prazo | Vol certa da opção | Prêmio, só câmbio | Prêmio certo | Diferença | No CVA |
|---|---|---|---|---|---|
| 3 meses | 11,6% | 129.370 | 129.251 | −0,1% | −0,0% |
| 1 ano | 11,8% | 247.156 | 249.122 | +0,8% | +0,2% |
| 2 anos | 12,2% | 328.573 | 344.069 | +4,7% | +1,1% |
| 3 anos | 12,8% | 378.292 | 416.025 | +10,0% | +2,5% |
| 5 anos | 14,1% | 430.265 | 520.419 | +21,0% | +5,3% |
| 10 anos | 17,8% | 439.717 | 666.737 | +51,6% | +10,7% |

O CVA muda menos porque os **cenários** já tinham juros aleatórios: perto do vencimento, a exposição saía certa. Só o valor da opção no começo da vida saía baixo.

**Com vol calibrada, o erro era o mesmo.** A [calibração](calibracao_hjm.md) tira a parte dos juros da vol cotada antes de entregá-la ao motor. Se a opção não a soma de volta, a cotação não é reproduzida. Agora é: diferença de 2e-15.

**Para conferir no trabalho:** se o câmbio é calibrado "descontando os juros", o preço da opção tem de somá-los de volta. Se a vol cotada entra direto na fórmula, o preço de hoje sai certo, mas os cenários balançam demais. O teste é um só: reprecificar a opção cotada, por fórmula **e** por simulação.

`GenericConfig::option_rate_vol = false` volta à conta antiga, para comparar.

**Riscos:** a vega dessas opções agora também aparece nas vols de juros, por fator e tenor. O custo em tempo não foi mensurável (2.000 opções, 2.000 cenários com vegas: 3,4 s com e sem).

## 4. Limites

- **Médias:** as asiáticas, o strike em US$ e o quanto usam a mesma vol dos juros ([asiaticas §4](asiaticas.md#a-vol-dos-juros)).
- **Smile nos cenários:** eles são sorteados com a vol no dinheiro ([smile §4](smile.md#4-o-que-fica-de-fora-os-cenários)). Na digital, isso pesa mais que nas outras.
- **Digital perto do strike e do fixing:** o delta fica enorme. É do produto, não do método.
- **Barreira:** [barreiras.md](barreiras.md). **Lookback:** [lookback.md](lookback.md). **Americana:** [americana.md](americana.md). **Bermudana e TARF:** tasks 12 e 13.

## 5. Usar

Na tela do Sales, tipo **Opção de câmbio**. Nós compramos ou vendemos o produto inteiro. No collar, o lado diz o que fazemos com cada ponta. O trader vê a vol de cada strike.

No pedido, a coluna `level2` leva o segundo strike:

```
product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx,level2
collar_usd,1,2e7,504,5.50,,,,,,,,,
call_spread_usd,1,2e7,504,5.90,,,,,,,,,6.40
digital_put_usd,1,1e6,252,5.60,,,,,,,,,
```

O primeiro é um collar de custo zero com put a 5,50. Na digital, `notional` é o valor pago em reais. Strike vazio, na opção simples e na digital: o câmbio à vista. Outras moedas entram pelo `pair`.
