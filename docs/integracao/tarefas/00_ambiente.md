# 00 Ambiente

**Objetivo:** provar que o projeto funciona nesta máquina antes de olhar qualquer dado.

## Passos

1. Confira as ferramentas: `cmake --version`, `py --version` (3.10 ou mais novo) e um Visual Studio com C++20.
2. Compile e teste:

```powershell
cmake -S . -B build
```
```powershell
cmake --build build --config Release
```
```powershell
ctest --test-dir build -C Release -j 8 --output-on-failure
```

3. Rode o exemplo e a comparação:

```powershell
.\build\Release\calcular_carteira.exe data/carteira_exemplo --saida out/exemplo
```
```powershell
.\build\Release\comparar_referencia.exe out/exemplo data/carteira_exemplo
```

4. Crie `trabalho/origem`, `trabalho/adapters`, `trabalho/casos` e `trabalho/saida`. Confirme com `git status` que `trabalho/` não aparece.

## Pronto quando

- O teste `carteira` passa, e a comparação termina com `0 fora` e `0 faltam aqui`.
- O CMake pode desligar testes que dependem de dados baixados. Isso é esperado: anote quais.

## Pare e pergunte se

- Falta uma ferramenta e a instalação pede permissão.
- Um teste falha. Mostre a saída. Não altere o teste nem o motor.
