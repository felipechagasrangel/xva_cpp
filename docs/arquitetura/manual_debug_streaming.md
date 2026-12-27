# Manual de Debug: Simulações em Streaming (sem cubo na RAM)

Quando o motor não materializa o cubo completo (`N × T × M`) em memória, não é possível "abrir a matriz inteira" ao encontrar um erro. Em vez disso, a investigação se apoia em **reprodutibilidade determinística por cenário**: cada caminho é completamente determinado por `(seed, scenario_id)`.

Este manual descreve o fluxo prático para **detectar**, **isolar**, **inspecionar** e **parar no debugger** exatamente na simulação com problema.

---

## 1. Fluxo rápido (3 passos)

```text
[1] Detectar o (seed, scenario_id) anômalo durante o run()
        │
        ▼
[2] Reproduzir bit a bit apenas aquele cenário (--dump-path ID / dump_path(ID))
        │
        ▼
[3] Parar no breakpoint (Debug, 1 thread) e inspecionar passo a passo
```

---

## 2. Passo 1 — Encontrar o cenário problemático

Com 16 threads e 5.000 cenários, não tente depurar no escuro. Adicione (ou ative) uma verificação barata no fim de cada caminho dentro do laço de `run()`:

```cpp
const bool bad = !std::isfinite(v.cva) || !std::isfinite(v.dva) ||
                 !std::isfinite(v.fva) || !std::isfinite(v.colva) ||
                 std::fabs(v.cva) > anomaly_threshold;
if (bad) {
    // Logue sempre o par (seed, scenario_id) e a métrica culpada
    std::fprintf(stderr, "[ANOMALIA] seed=%llu scenario=%zu cva=%.6g dva=%.6g fva=%.6g colva=%.6g\n",
                 static_cast<unsigned long long>(cfg_.seed), s, v.cva, v.dva, v.fva, v.colva);
}
```

O que registrar no log de erro (especialmente em produção):
- **`seed`** e **`scenario_id`** (`s`);
- **valores finitos/não finitos** (`NaN`, `Inf`, `-Inf`) de cada VA;
- se o problema ocorreu no preço (`forward_t`), na varredura do colateral (`sweep_collateral`) ou na propagação de derivadas (`scatter_path` / `boundary`).

> **Por que isso funciona com paralelismo?** No `generic_mc.hpp`, cada cenário usa `PathRng(seed)` derivado de `scenario_id` (ou `scenario_id / 2` com *antithetic*), e os lotes são somados em ordem. Mudar `--threads 1` ou `--threads 16` **não altera** os números aleatórios de um cenário específico.

---

## 3. Passo 2 — Isolar e inspecionar o cenário exato

Uma vez identificado o `scenario_id` (ex.: `3417`):

### Via terminal (`demo_generic_mc.exe`)
```powershell
.\build\Release\demo_generic_mc.exe --dump-path 3417
```

Se o erro ocorreu em uma configuração específica (grade diária, CSA com MTA, determinada seed, etc.), passe **exatamente as mesmas flags**:

```powershell
.\build\Release\demo_generic_mc.exe --daily --csa mta --seed 20261225 --paths 5000 --dump-path 3417
```

### Via gráfico (relatório HTML)
```powershell
.\build\Release\demo_generic_mc.exe --daily --csa mta --years 2 --export-path 3417 out/path.json
```

```powershell
py tools/plot_xva.py out/path.json --open
```

Mostra `V`, `V − C` e o colateral `C` no tempo, os ativos e `ln B`, e uma tabela com **o motivo de cada data de margem**: chamada feita, travada pelo MTA, ou devolução no vencimento, com o `V` defasado, o exigido e o saldo antes e depois. No código, é o campo `PathDump::margin`, na ordem de `collateral_groups()`.

### Via código (`GenericEngine::dump_path`)
```cpp
const PathDump d = engine.dump_path(3417);
// d.z        -> normais independentes já com o sinal do par antithetic
// d.log_b    -> log do numerário ln B(t_i) por data da grade
// d.spots    -> spots por [ativo ativo][data]
// d.mtm      -> MtM líquido V(t_e) por [data de exposição][netting set], sem CSA
// d.exposure -> exposição V(t_e) - C(t_e) por [data de exposição][netting set]
// d.cva, d.dva, d.fva, d.colva -> contribuições do cenário
```

### Cuidado com *antithetic variates*
Quando `cfg.antithetic == true`:
- `scenario_id` **par** (`0, 2, 4, ...`) usa `+Z`;
- `scenario_id` **ímpar** (`1, 3, 5, ...`) usa o mesmo sorteio de `scenario_id - 1`, com **`-Z`**.

Sempre informe o `scenario_id` exato (par ou ímpar). O `dump_path()` já aplica a inversão de sinal automaticamente.

---

## 4. Passo 3 — Parar no debugger exatamente nessa simulação

### Opção A — Mais rápida (1 thread, sem ruído): chamar `dump_path(ID)` em Debug
Crie um teste temporário (ou um `main` mínimo) que instancia o mesmo `GenericEngine` e chama apenas:

```cpp
auto d = engine.dump_path(3417);
```

Compile em **Debug** e coloque um breakpoint normal dentro de `forward_t()` ou `price()`. Você entra direto no cenário `3417` em milissegundos, sem esperar os outros milhares de caminhos e sem disputas entre threads.

### Opção B — Breakpoint condicional na execução completa
No **Visual Studio** ou **VS Code** (extensão C/C++):
1. Clique com o botão direito no marcador de breakpoint dentro de `forward_t()`, `price()`, `margin_call()` ou `scatter_path()`.
2. Escolha **Edit Breakpoint / Condition** (`Condição`).
3. Exemplos úteis de condição:
   - Cenário inteiro: `scenario == 3417`
   - Cenário + data específica: `scenario == 3417 && i == 120`
   - Trade específico: `scenario == 3417 && k == 14`
   - Primeiro `NaN`: `!std::isfinite(ev)` (ou `!std::isfinite(v)`)
4. Para bugs só nos deltas (ex.: `NaN` em `dcva`, mas `cva` finito): coloque breakpoint condicional em `scatter_path()` ou `scatter()` verificando `!std::isfinite(wc)`.

*(No Visual Studio/MSVC, também é útil compilar com `/fp:except` ou checar divisão por zero/raiz negativa localmente durante a depuração.)*

---

## 5. Checklist dos erros mais comuns em XVA/AAD

| Sintoma | Onde olhar primeiro | Causa provável |
|---|---|---|
| `NaN` em opções Black | `price()` / `scatter()` (`FlowKind::Option`) | `sd = vol * sqrt(T_fix - t_i)` muito pequeno/zero, ou `F <= 0` / `strike <= 0`. |
| `Inf` ou explosão em `exp(...)` | `advance()` / `discount_factors()` | Forward gaussiana muito negativa/positiva em horizonte longo com vol alta, ou passo `dt` errado. |
| Pico brusco na `exposure` em data de vencimento | `margin_call()` | Trade que venceu dentro da janela de `MPOR` ainda entrando em `V(t - MPOR)`. |
| `V(0)` não bate com o preço oficial | `dump_path(0)` na data `i = 0` | Convenção de prazo (`du/252` vs `dc/360`), taxa contínua vs exponencial, ou *fixing* passado faltando/invertido. |
| Martingal `E[D·V]` deriva com o tempo | `observe_scenario()` | Drift do HJM incompatível com `h`, falta de ajuste *quanto* em curva estrangeira, ou `CurveDrift::Provided` mal calibrado. |
| Delta de CVA/DVA diverge do bump só com CSA | `margin_call()` / `MtaMethod` | Degrau de `MTA` (ativar `MtaMethod::Boundary`) ou `rounding > 0` — sempre validar com bump de 1–10 bp (não `1e-6`). |
| Resultado muda com `--threads` | `run()` / redução | Acumulação fora de ordem, estado compartilhado mutável entre threads ou RNG sem semente por cenário. |
| Divergência `Hybrid` vs `FullTape` | `scatter()` vs `price()` | Derivada analítica faltando um termo (ex.: `quanto`, curva derivada `base + spread`, `ln B` no numerário ou `rehypothecation`). |

---

## 6. Boas práticas para o *runbook* de produção

- **Logue sempre o hash/versão da entrada + `seed` + `scenario_id`** quando um job falhar ou disparar alerta de variação.
- Mantenha um comando único de reprodução (ex.: `--export-path ID debug_path.json`) para abrir o cenário no script de visualização ou planilha.
- Em testes de regressão, guarde **1 cenário pequeno** (ou um `dump_path` congelado) para detectar mudanças silenciosas em convenções ou geração de números aleatórios.
