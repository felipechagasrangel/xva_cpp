# 2. AAD + Monte Carlo: o controle de RAM

Código: [`include/qf/engine.hpp`](../../include/qf/engine.hpp) (função `mc_aad`), demo: `demo_memory`

## Por que é um problema

A fita guarda **toda** operação feita. Um Monte Carlo ingênuo, com `T = Number` no código todo, grava:

```
memória = n_caminhos × nós_por_caminho × 40 bytes
```

No swap 10y semestral (606 nós por caminho), isso dá:

| caminhos | fita ingênua |
|---|---|
| 64 mil | 1,6 GB (medido no `demo_memory`) |
| 200 mil | ~4,6 GB |
| 1 milhão, 1.000 trades (XVA) | ~24 TB |

Não cabe.

## A observação que resolve

O preço é uma **média**:

```
V(θ) = (1/N) Σᵢ payoffᵢ(θ)      →      ∂V/∂θ = (1/N) Σᵢ ∂payoffᵢ/∂θ
```

A derivada da média é a média das derivadas. Os caminhos são **independentes**, então não é preciso tê-los todos na fita ao mesmo tempo. Dá para diferenciar um caminho, guardar a contribuição dele e descartá-lo.

## A marca

```
   ┌───────────────────────────────┬──────────────────────┐
   │ parâmetros │ init do modelo   │  caminho atual        │
   └───────────────────────────────┴──────────────────────┘
   0                             MARCA                    fim
   \_______ fica para sempre _____/\_ apagado a cada caminho _/
```

O algoritmo de `mc_aad`:

```cpp
for (Number* p : model.parameters()) p->put_on_tape();   // (1) entradas
model.init(timeline, defline);                           // (2) pré-cálculos -> antes da marca
tape.set_mark();                                         // (3)

for (i = 0; i < N; ++i) {
    tape.rewind_to_mark();                               // (4) descarta o caminho anterior
    model.generate_path(gauss_i, path);                  // (5) grava 1 caminho
    Number pay = product.payoff(path);
    pay.adjoint() = 1.0;                                 // (6) semente
    tape.propagate_to_mark();                            // (7) volta SÓ até a marca
}
tape.propagate_mark_to_start();                          // (8) uma vez: marca -> parâmetros
sens = adj(parâmetros) / N;
```

Por que funciona: em (7) a propagação para na marca, mas **escreve** nos adjuntos dos nós antes dela (o `+=` da regra da cadeia). Esses adjuntos nunca são zerados, e por isso **acumulam a soma de todos os caminhos**. Os nós depois da marca nascem com adjunto zero a cada `push_back`, então cada caminho começa limpo.

O passo (8) usa a **linearidade** da propagação reversa. Propagar a soma das sementes dá o mesmo que somar as propagações.

**Resultado medido** (`demo_memory`, 1 thread):

```
  caminhos |   ingenua (MB)     tempo |     marca (MB)     tempo |    max |dif|
      1000 |          28.48    0.022s |          2.500    0.007s |     6.23e-09
     64000 |        1642.10    1.544s |          2.500    0.376s |     3.94e-08
```

A memória fica constante (é só a reserva inicial da fita), as sensibilidades são as mesmas a menos de arredondamento, e o cálculo fica **4× mais rápido**. Há dois motivos para o ganho de velocidade:

1. A parte do init é propagada **uma vez**, não N vezes.
2. Uma fita pequena cabe no cache do processador. Uma de 1,6 GB vive na RAM, que é ~10× mais lenta.

## Regra de design que sai disso: empurre tudo para o init

Tudo o que **não depende dos números aleatórios** deve ser calculado em `init()`, antes da marca. No Hull-White ([`hull_white.hpp`](../../include/qf/models/hull_white.hpp)) isso inclui:

- os decaimentos `e^{-aΔt}` e as Choleskys 2×2 de cada passo;
- os coeficientes `C(t,T)` e `B(t,T)` de **cada** bond `P(t,T) = C·exp(-B·x)` que o produto pedir;
- a parte determinística do numerário.

No `demo_cap`, o init grava 7.247 nós uma vez, e cada caminho grava ~1.100. Se os `C(t,T)` fossem recalculados dentro do caminho (curva, interpolação, `V(t,T)`...), o caminho ficaria várias vezes maior. É o mesmo princípio do "setup uma vez por trade" no seu problema original de performance.

## Paralelismo

Cada thread tem:

- a sua **fita** (`Number::tape` é `thread_local`);
- o seu **modelo** (`Model<Number>` com os parâmetros na fita dela);
- a sua faixa de caminhos `[b, e)`.

No fim, somam-se os adjuntos dos parâmetros de todas as threads. Isso é correto porque a derivada da soma é a soma das derivadas.

```
memória total = n_threads × (init + 1 caminho)
```

**Reprodutibilidade.** O gerador sorteia uma semente **por caminho** (`PathRng::gaussians(i, ...)`). O caminho i é sempre o mesmo, com 1 ou 16 threads, e o teste confere isso. É também o que permite o bump com **common random numbers**.

## Quando a fita de UM caminho já é grande demais

A marca resolve a dimensão "caminhos". Em XVA aparece outra dimensão: um caminho de 30 anos com passos semanais e 1.000 trades pode gerar milhões de nós. As técnicas para isso:

1. **Checkpointing no tempo.** Na ida, grava-se só o estado do modelo em alguns tempos (checkpoints). Na volta, cada trecho é re-simulado e diferenciado separadamente. Troca-se memória por ~2× de CPU.
2. **Nós "atômicos" para funções inteiras.** O pricer de um trade numa data vira um nó só, com o Jacobiano calculado à parte (por AAD local ou analiticamente). É a generalização do `normal_cdf` de um nó.
3. **Reduzir a saída antes de diferenciar.** Em CVA você quer `∂CVA/∂θ`, e não `∂exposição(t, caminho)/∂θ`. Agregue primeiro (`max(V,0)`, PD, LGD, desconto) e derive só o escalar final: uma propagação, não uma por data.
4. **Adjunto "manual" do modelo.** Para modelos lineares-gaussianos (como HW), o adjunto da evolução de estado pode ser escrito à mão, sem fita nenhuma.

## Cuidado: payoffs descontínuos

O AAD calcula a derivada **pathwise**: deriva o payoff caminho a caminho e tira a média. Isso só está certo se o payoff for **contínuo** em θ.

- `max(S-K, 0)` (call, caplet): contínuo, com quina. **OK**. A derivada pathwise converge para o delta certo.
- Digital `1{S>K}`, barreira knock-out: **descontínuos**. A derivada pathwise é 0 em quase todo caminho, e o AAD dá **delta zero**, o que está errado.

A solução usual é **suavizar** o payoff, trocando o degrau por uma rampa estreita (call spread) ou por uma sigmoide:

```cpp
// digital suavizada: (S - (K - eps))^+ - (S - (K + eps))^+ , dividido por 2 eps
```

**Efeito colateral visto nos testes.** Em payoffs com quina, o **bump** também sofre. Os caminhos que cruzam o strike dentro de ±h geram um ruído que diminui só como √h. Por isso, no cap, AAD e bump diferem um pouco nas taxas zero e quase nada em `a` e `sigma` (`tests/test_main.cpp` explica o porquê). O AAD não tem esse problema: ele é a derivada pathwise exata.
