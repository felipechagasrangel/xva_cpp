# 1. AAD do zero

Código: [`include/aad/tape.hpp`](../../include/aad/tape.hpp), [`include/aad/number.hpp`](../../include/aad/number.hpp)

## O problema

Você tem um preço `V(θ)` que depende de muitos parâmetros: 8 vértices de curva + `a` + `sigma` no Hull-White, ou centenas num livro real. Para ter todas as sensibilidades com **bump & revalue**, você precisa de:

```
custo = (1 + n_parâmetros) × custo(V)      (ou 2n+1 com diferença central)
```

O **AAD (modo reverso)** entrega o gradiente inteiro por

```
custo ≈ 2 a 5 × custo(V),   independentemente de n_parâmetros
```

No `demo_cap` isso aparece assim: AAD custa 3,0× o preço, e o bump das 10 sensibilidades custa 17,6×. Com 100 vértices o bump subiria para ~200×, e o AAD continuaria em ~3×.

## Como funciona: um exemplo à mão

`y = x1 * exp(x2)` com `x1 = 2`, `x2 = 0.5`.

**Ida (gravação).** Cada operação vira um nó com as derivadas **locais**:

| nó | operação | valor | argumentos | derivadas locais |
|---|---|---|---|---|
| 0 | x1 (entrada) | 2 | — | — |
| 1 | x2 (entrada) | 0.5 | — | — |
| 2 | exp(x2) | 1.6487 | nó 1 | d/dx2 = e^0.5 = 1.6487 |
| 3 | x1 * nó2 | 3.2974 | nós 0, 2 | d/dx1 = 1.6487, d/dnó2 = 2 |

**Volta (propagação).** Semente: `adj[3] = 1`. Os nós são percorridos **de trás para frente**, fazendo `adj[arg] += derivada_local × adj[nó]`:

```
nó 3:  adj[0] += 1.6487 × 1 = 1.6487        ← dy/dx1
       adj[2] += 2      × 1 = 2
nó 2:  adj[1] += 1.6487 × 2 = 3.2974        ← dy/dx2
```

Uma única volta deu **todas** as derivadas.

## As peças do código

**`Node`** (40 bytes): até 2 argumentos, 2 derivadas locais e o adjunto. Toda operação elementar tem no máximo 2 argumentos, então o nó tem tamanho fixo e a fita é um array contíguo, sem alocação por nó.

**`Tape`**: um `std::vector<Node>`. Gravar é `push_back`, e propagar é um loop reverso simples. Ela tem também a **marca** (`set_mark` / `rewind_to_mark` / `propagate_to_mark`), que é o assunto do [capítulo 2](memoria_aad_mc.md).

**`Number`**: guarda um `double` e o índice do nó na fita. Os operadores sobrecarregados calculam o valor **e** gravam o nó:

```cpp
inline Number operator*(const Number& a, const Number& b) {
    return binary_op(a.value() * b.value(),   // valor
                     a, b.value(),            // d(ab)/da = b
                     b, a.value());           // d(ab)/db = a
}
```

**Constantes inativas.** Um `Number` construído de um `double` não grava nó. `2.0 * x` grava um nó unário, e `2.0 * 3.0` não grava nada. Isso reduz bastante a fita.

**Fita por thread.** `Number::tape` é `thread_local`. Cada thread grava na sua fita, sem lock.

## O truque do template

Todo o código financeiro é escrito uma vez só, como `template <class T>`:

```cpp
template <class T>
T black_scholes(const T& spot, const T& r, const T& q, const T& vol, double K, double T, bool call);
```

- `T = double`: roda na velocidade máxima, só o preço.
- `T = aad::Number`: grava a fita e entrega as gregas.

É isso que `aad::gradient(f, x, g)` faz com qualquer lambda genérico. É também como os testes conferem tudo: a mesma fórmula fechada diferenciada por AAD dá as sensibilidades exatas.

## Funções com derivada "manual"

`normal_cdf(Number)` grava **um** nó com derivada `φ(x)`, em vez de decompor `erfc` em dezenas de operações. Em produção, toda função cara e de derivada conhecida (interpolação, solver, Black) merece esse tratamento. É o mesmo princípio do *checkpointing* de funções.

## Limitações conscientes desta implementação

| Aqui | Em produção (XAD, CoDiPack, Savine) |
|---|---|
| `std::vector<Node>` (realocação dobra a memória por um instante) | lista de blocos fixos |
| máximo de 2 argumentos por nó | nós de n argumentos (somas, produtos escalares) |
| um único adjunto escalar | adjuntos vetoriais (várias saídas de uma vez) |
| sem expression templates | expression templates: `a*b+c` vira 1 nó com 3 argumentos |
