# 4. Gerador multifator BRL: DI x Pré, DI x IPCA, DI x USD

Código: [`include/qf/xasset/`](../../include/qf/xasset/). Demo: `demo_brl`. Testes: `tests/test_xasset.cpp`.

## Arquitetura: fatores de risco → gerador → cubo → produto

```
 Market                         ScenarioGenerator<T>                ScenarioCube<T>              Produto
 ──────                         ────────────────────                ───────────────              ───────
 curvas (vértices, a, σ)  ──►   init(grade):                  ──►   discount(sim, step)    ──►   payoff(cubo, sim)
 spots (S0, vol, curva fgn)      curvas, V(t), drifts quanto,       accrual(sim, s1, s2)          (já descontado)
 correlações (R+M)²              covariância e Cholesky              spot(sim, step, m)
                                 de cada passo                       x(sim, step, k)
                                generate(z, cubo, sim)               bond(sim, step, k, T)
```

- **`Market`** ([`market.hpp`](../../include/qf/xasset/market.hpp)) é o vetor de fatores de risco. Cada curva é dada em taxa de mercado (DI e IPCA em 252 exponencial, cupom cambial em linear 360), e a conversão para taxa contínua entra na fita. Por isso o delta sai **por bp de taxa de mercado**. `flatten()` dá as 39 entradas do AAD do exemplo: vértices, `a`, `σ`, spots, vols e as 10 correlações.
- **`simulate(market, grade, primeira_sim, n_sims, seed)`** ([`engine.hpp`](../../include/qf/xasset/engine.hpp)) devolve o `ScenarioCube<double>`, que é a saída crua do Monte Carlo indexada por `(sim, step)`.
- **Os produtos não conhecem o modelo.** Eles só leem o cubo. O mesmo `payoff` roda em `double` (preço) e em `Number` (AAD).

## Dinâmica

Na medida neutra ao risco **doméstica** (numerário = conta DI), temos:

```
curva k:   r_k = x_k + φ_k(t),     dx_k = (−a_k x_k − q_k) dt + σ_k dW_k
spot m:    d ln S = (r_dom − r_for − vol²/2) dt + vol dW_S      (modo RateDifferential; os outros modos, Carry e Constant, estão no capítulo 5)
```

- **USDBRL:** `r_for` = cupom cambial.
- **IPCA (número-índice):** `r_for` = juro real (cupom de IPCA). É o modelo de Jarrow-Yildirim, ou seja, inflação tratada como "câmbio" entre a economia nominal e a real.
- **Ajuste quanto:** `q_k = ρ(k, S)·σ_k·vol_S` vale para a curva que é estrangeira do spot `S` e é zero para a doméstica. O `φ_k` é calibrado na medida da própria curva, e na medida doméstica o drift do `x` estrangeiro muda. Sem esse termo, `E[D(T)·S(T)] ≠ S0·P_for(0,T)`. O teste roda com `quanto_drift = false` e vê o forward de câmbio sair **10 erros-padrão** fora.

## Cholesky: da correlação para a covariância do passo

Com Euler, o passo seria `z_corr = chol(ρ)·z`. Aqui a transição é **exata**. Num passo `Δ`, o estado `(x_k, I_k = ∫x_k, ln S_m)` muda por uma normal multivariada cujos ruídos são `∫₀^Δ f(u) dW`, com `f ∈ {σe^{−au}, σB(u), vol}`. A covariância entre dois deles é:

```
Cov = ρ(drivers) · ∫₀^Δ f_i(u) f_j(u) du        (integral de produtos de exponenciais)
```

A integral tem fórmula fechada, mas ela **não é usada**. A variância de `∫x` num passo é `~σ²Δ³/3` e sai da diferença de termos de ordem `(σ/a)²Δ`. Num passo curto, com `a` pequeno, o cancelamento destrói todos os dígitos e a Cholesky quebra. Um caso real: `a = 0,005` (o DI calibrado na série histórica) e `Δ = 10⁻³` (um vencimento a poucas horas de uma troca de faixa de vol). Por isso o código integra por Gauss-Legendre: 8 pontos por subintervalo, com `aΔ ≤ 0,5` em cada um. O erro é desprezível nos passos usuais, e o teste `Regressoes` do `test_xva` cobre os passos curtos.

Com R curvas e M spots, a matriz tem dimensão `2R + M`, e a sua Cholesky substitui `chol(ρ)`. Quando `Δ → 0`, ela se reduz a `chol(ρ)` (Euler). Como a transição é exata, a grade só precisa das datas de fluxo, sem viés. O `max_dt` serve para ter pontos intermediários no cubo, por exemplo para exposição.

Tudo isso (curvas, `V(t)`, drifts quanto, covariâncias, Choleskys) é calculado em `init()`. No AAD, essa parte fica **antes da marca**: 17 mil nós gravados e propagados **uma vez**, contra ~1.950 nós por caminho.

## Os swaps ([`brl_swaps.hpp`](../../include/qf/xasset/brl_swaps.hpp))

Os três swaps têm troca única no vencimento `T`, com início em `t0`:

| swap | perna ativa | fórmula fechada |
|---|---|---|
| DI x Pré | `N (1+K)^τ` | `N[(1+K)^τ P_DI(0,T) − P_DI(0,t0)]` para qualquer `t0` |
| DI x IPCA | `N · I(T)/I(t0) · (1+c)^τ` | `N[(1+c)^τ P_real(0,T) − 1]` só com `t0 = 0` |
| DI x USD | `N · S(T)/S(t0) · (1 + c·dc/360)` | `N[(1+c·dc/360) P_cupom(0,T) − 1]` só com `t0 = 0` |

A perna DI é `N·β(T)/β(t0)`. Descontada, ela vira `N·D(t0)`: **a perna DI é o próprio numerário**. Por isso ela não precisa de grade diária.

## Sua pergunta: o drift `r_dom − r_for` gera convexidade (Jensen). Isso quebra o "média das derivadas = derivada da média"?

**Não.** São duas trocas diferentes:

- **Jensen** troca `E` com uma função não linear: `E[f(X)] ≠ f(E[X])`.
- **O AAD no MC** troca `E` com `∂/∂θ`: `∂/∂θ E[g(θ,Z)] = E[∂g/∂θ(θ,Z)]`.

A segunda troca é **linear** (a derivada é um operador linear, assim como a média). Ela vale sempre que, para quase todo `Z`, o payoff do caminho `g(θ, Z)` for contínuo e diferenciável por partes em `θ`, com derivada limitada por algo integrável (convergência dominada). **Convexidade não entra nessa condição.** Só a descontinuidade a quebra: digitais e barreiras (capítulo 2).

A convexidade **existe**, mas ela está **dentro** de `g`. Cada caminho calcula `exp(∫(r_dom − r_for))` exatamente, e a derivada pathwise desse `exp` já carrega o termo de convexidade. O exemplo mínimo:

```
g(σ, Z) = exp(σZ − σ²/2)                E[g] = 1              →  dE/dσ = 0
∂g/∂σ  = (Z − σ)·exp(σZ − σ²/2)         E[∂g/∂σ] = σe^{σ²/2}·e^{−σ²/2} − σ = 0   ✔
```

O `−σ²/2` é a "correção de Jensen". Ele é uma função determinística de `θ` dentro do payoff, e o AAD o diferencia como qualquer outra operação. O mesmo vale para o ajuste quanto `−ρσ_fσ_S`: `∂/∂ρ` do drift aparece em cada caminho.

**Onde a convexidade aparece de verdade no `demo_brl`:**

| sensibilidade por 0,01 de ρ | 50k caminhos | 400k caminhos | leitura |
|---|---|---|---|
| DI x IPCA 5y (t0 = 0): ρ(IPCA, IPCAidx) | −11,8 | +4,1 | ruído, encolhe como 1/√N, o valor certo é 0 |
| DI x IPCA fwd 1y–5y: ρ(IPCA, IPCAidx) | +65,2 | +66,4 | **convexidade**, estável |
| DI x USD fwd 1y–2y: ρ(USD, USDBRL) | +63 | +110 | convexidade (a conta à mão dá ~125), com ruído do câmbio |

O forward-start precisa de `E[D(t0)·P_for(t0,T)]`, e `P_for(t0,T)` é aleatório e correlacionado com o DI e com o spot. Isso é Jensen, e depende de ρ e σ. Em todas as linhas, **AAD = bump** até a 6ª casa: a troca derivada↔média continua valendo.

**Quando ela pode atrapalhar** (e não é culpa do AAD):

1. **Modelo errado.** Se a média é posta "dentro do exp", por exemplo simulando o câmbio com o drift do forward determinístico em vez de `r_dom − r_for` estocástico, ou esquecendo o ajuste quanto, o preço sai viesado. O AAD entrega fielmente a derivada desse preço errado. O teste de martingal (`E[D·S] = S0·P_for`) é a defesa.
2. **Derivada de estimador ≠ derivada verdadeira.** A sensibilidade do MC tem erro estatístico próprio. Em produtos lineares (t0 = 0), vega e ρ são **zero no valor esperado**, mas o estimador mostra ruído (−692 → −268 na vol do IPCA entre 50k e 400k). Para esses, use a fórmula fechada ou uma variável de controle.
3. **Payoff descontínuo no parâmetro.** É a única falha real da derivada pathwise. Ver o capítulo 2.

## RAM com o cubo: o lote é o botão

O produto lê `cubo(sim, step)` em qualquer caso. Com `Number`, o motor **nunca** monta o cubo inteiro na fita. Ele gera lotes de `aad_batch` simulações, volta a fita para a marca entre os lotes e acumula os adjuntos:

```
  lote |  pico de nós   fita (MB)   tempo |  dIPCA 5y/bp      (20k simulações, 1 thread)
     1 |       19049        2,50   0,42 s |   −4145,9649
   256 |      515534       28,48   0,50 s |   −4145,9649
 20000 |    38957102     1642,10   1,62 s |   −4145,9649      ← cubo inteiro na fita (estratégia ingênua)
```

O resultado é idêntico em todos os lotes, a memória é linear no lote e o lote 1 é o mais rápido. Em `double`, o cubo completo é barato (`n_sims × n_steps × (1+R+M) × 8 B`), e é ele que o numpy faria. Em AAD, cada elemento vira um nó de 40 B **mais** todos os nós que o produziram.

## Simplificações

- Não há calendário: `τ = du/252 ≈ anos` e `dc = 365·τ`.
- IPCA sem defasagem de divulgação nem pró-rata.
- Swaps com troca única no vencimento. Trades já iniciados (`start < 0`) recebem os fixings (`cdi_accrued`, `index_fixing`), ver o [capítulo 6](credito_csa_xva.md).
- O cupom cambial usa linear 360 em todos os prazos.
- Os HW têm `a` e `σ` constantes. A calibração histórica e a implícita (caplets, vol do câmbio por faixa) estão no [capítulo 5](calibracao_e_medidas.md).
