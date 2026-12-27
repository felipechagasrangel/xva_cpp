# 3. Modelos e produtos

## Arquitetura: produto e modelo não se conhecem

Inspirada em Savine, *Modern Computational Finance: AAD and Parallel Simulations* (2018).

```
   Produto                         Modelo
   ───────                         ──────
   timeline():  datas de evento  ──►  init(): monta a grade, pré-calcula (antes da marca)
   defline():   o que observar   ──►
                em cada data           generate_path(gaussianas) ──► Scenario<T>
   payoff(Scenario<T>)  ◄────────────────────────────────────────────┘
```

O que um produto pode pedir em cada data (`SampleDef` em [`scenario.hpp`](../../include/qf/scenario.hpp)):

| campo | significado | HW | GBM |
|---|---|---|---|
| `numeraire` | conta corrente N(t) | ✅ | ✅ |
| `discount_mats` | P(t, T) | ✅ | ✅ (determinístico) |
| `libors` | L(t; T1, T2) simples | ✅ | ❌ |
| `spot` | S(t) | ❌ | ✅ |
| `forward_mats` | F(t, T) do ativo | ❌ | ✅ |

**Convenção:** `payoff()` devolve os fluxos **já divididos pelo numerário**, e o preço é a média. Um fluxo pago em `T_pay` e conhecido em `t` entra como `CF · P(t, T_pay) / N(t)`. Assim o produto precisa de eventos só nas datas de fixing.

**Polimorfismo estático.** Produtos e modelos não têm `virtual`. O motor é um template (`mc_aad(produto, params, cfg)`), e o `payoff` é um template membro. Uma chamada virtual por operação de `Number` custaria caro.

## Hull-White 1F ([`hull_white.hpp`](../../include/qf/models/hull_white.hpp))

```
r(t) = x(t) + α(t),     dx = -a·x dt + σ dW,    x(0) = 0
```

O `α(t)` reproduz a curva inicial e nunca é calculado explicitamente. Tudo é expresso com `P^M(0,t)` e com a variância da integral de `x`:

```
V(Δ) = σ²/a² · [Δ - 2B(Δ) + (1 - e^{-2aΔ})/(2a)],    B(Δ) = (1 - e^{-aΔ})/a
```

**Estado simulado:** `(x(t), I(t) = ∫₀ᵗ x)`, um par normal bivariado com transição **exata**:

```
x(t+Δ) = e^{-aΔ}·x(t)       + ε₁        Var ε₁ = σ²(1-e^{-2aΔ})/(2a)
I(t+Δ) = I(t) + B(Δ)·x(t)   + ε₂        Var ε₂ = V(Δ),   Cov = σ²B(Δ)²/2
```

**Observáveis:**

```
numerário  β(t)   = exp(I(t) + V(t)/2) / P^M(0,t)
bond       P(t,T) = P^M(0,T)/P^M(0,t) · exp(-B(T-t)·x(t) + [V(T-t) - V(T) + V(t)]/2)
Libor      L(t;T1,T2) = (P(t,T1)/P(t,T2) - 1) / (T2 - T1)
```

Por ser exato, o Monte Carlo não tem viés de discretização. A diferença para a fórmula fechada é só erro estatístico.

**Entradas do AAD:** taxas zero dos vértices (delta por bucket), `a` e `σ` (vega).

## GBM ([`gbm.hpp`](../../include/qf/models/gbm.hpp))

```
ln S(t+Δ) = ln S(t) + (r - q - σ²/2)Δ + σ√Δ·Z
```

- **Ação:** `q` é o dividend yield.
- **Câmbio:** `S` = BRL por USD, `r` = juro BRL e `q` = juro USD (Garman-Kohlhagen).

## Produtos

### Swap ([`rates.hpp`](../../include/qf/products/rates.hpp))

Payer = paga fixo `K`, recebe Libor. Em cada fixing `T_i`, o produto observa `L_i`, `P(T_i, T_{i+1})` e `β(T_i)`:

```
payoff = N · Σ τ_i (L_i - K) · P(T_i,T_{i+1}) / β(T_i)
```

**Fórmula fechada:** `N · Σ τ_i (F_i - K) P(0, T_{i+1})`. Ela **não depende do modelo**, então `∂/∂a` e `∂/∂σ` são zero no limite. No MC eles aparecem como ruído pequeno (0,08 e −1,3 por bp no `demo_swap`, contra 678 no vértice de 10y).

### Cap

Soma de caplets `N τ (L - K)^+`. No HW cada caplet é uma put sobre zero-coupon bond (Brigo & Mercurio, eq. 3.41), com fórmula fechada em [`analytic.hpp`](../../include/qf/analytic.hpp). É o produto que tem vega de verdade.

### Opções europeias e asiáticas ([`equity_fx.hpp`](../../include/qf/products/equity_fx.hpp))

- **Europeia:** confere com Black-Scholes (preço e as 4 gregas, por AAD na fórmula).
- **Asiática aritmética:** não tem fórmula fechada. A conferência é o bump com os mesmos números aleatórios.

### NDF

Notional `N` em USD, strike `K` em BRL/USD, fixing `T_f`, pagamento `T_p`. O comprador de USD recebe `N(1 − K/S)` USD.

```
valor em BRL no fixing = N(1 - K/S) · F(T_f,T_p) · P_d(T_f,T_p) = N(S - K) · P_f(T_f,T_p)
```

**Lição de numerário:** em USD o payoff tem `1/S` e parece convexo. Medido em BRL ele é **linear** em `S`. Por isso não há ajuste de convexidade, existe fórmula fechada e a vega é zero.

## Simplificações conscientes

- Sem calendários, day count ou datas de liquidação: `τ = T_i − T_{i−1}` em anos.
- Swap com as duas pernas na mesma frequência.
- GBM com `r`, `q` e `σ` constantes.
- Curva única (sem separar desconto e projeção).

Cada um desses pontos é uma extensão natural (veja os exercícios no README).
