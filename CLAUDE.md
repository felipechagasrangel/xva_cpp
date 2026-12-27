# Instruções para o Claude neste repositório

Biblioteca C++20 só de headers para XVA. Documentos, comentários e respostas em **português**. O que os programas escrevem na tela sai sem acento.

## Comandos

```powershell
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release -j 8 --output-on-failure
.\build\Release\calcular_carteira.exe PASTA --validar
.\build\Release\calcular_carteira.exe PASTA --so-mtm --saida SAIDA
.\build\Release\comparar_referencia.exe SAIDA PASTA
```

## Mapa

| Onde | O quê |
|---|---|
| `docs/integracao/` | formato da carteira, guia de adapters, tarefas. **Comece aqui para ligar dados reais** |
| `data/carteira_exemplo` | carteira inventada com todos os produtos |
| `tools/integracao/` | peças em Python para adapters e lotes |
| `include/qf/xasset/book_io/` | leitura e conferência da pasta |
| `include/qf/xasset/gmc/` | o motor |
| `trabalho/` | dados e adapters locais, fora do git |

## Regras da integração

1. **Não altere o motor** (`include/`) nem os testes para fazer um dado caber. Quem se adapta é o adapter, em `trabalho/adapters/`.
2. **Não afrouxe tolerâncias** para um teste ou uma comparação passar.
3. **Convenção ambígua: pare e pergunte.** Nome de coluna não é prova. A prova é um número da origem refeito à mão, registrado em `trabalho/convencoes.md`.
4. **Nada de valor padrão em silêncio.** Campo que falta, código desconhecido ou produto novo param com erro, com arquivo e linha.
5. **MtM antes de VA**, perna antes de trade, trade antes de netting set.
6. **Uma tarefa por sessão**, na ordem de `docs/integracao/tarefas/`. Leia antes `trabalho/diario.md`, se existir, e escreva nele ao terminar.
7. **Mostre os números.** Não diga que bate sem colar a linha final do `comparar_referencia`. Diga também o que não foi testado.
8. Suspeita de erro no motor: monte um caso mínimo com **números inventados** e mostre à pessoa.

## Confidencialidade

- Dados, nomes de carteiras e clientes, e adapters preenchidos ficam só em `trabalho/`. Nunca em código, teste, documento ou mensagem de commit.
- Exemplos do repositório são inventados e dizem isso.
- Commit e push só quando a pessoa pedir. Antes, leia o diff inteiro procurando dado real.
