# O que é núcleo e o que é laboratório

Este repositório tem duas partes misturadas: um **motor de XVA** que lê uma carteira e calcula, e muito **material de estudo e demonstração** em volta. Este documento separa as duas, para quem vai avaliar, revisar ou adotar o código.

## Em uma tabela

| Parte | O que faz | Precisa para calcular uma carteira? |
|---|---|---|
| **Núcleo** | lê a pasta da carteira, calcula MtM, VAs, EPE, PFE e sensibilidades, e compara com outro sistema | sim |
| **Validação** | prova que o núcleo calcula certo | para confiar nele |
| **Laboratório** | telas, cotação, explain, banco, capítulos de estudo | não |

## 1. Núcleo

**66 arquivos C++, cerca de 14,5 mil linhas**, só com a biblioteca padrão. Não há Python, rede, banco nem biblioteca de terceiros.

| Onde | O quê |
|---|---|
| `include/aad/`, `include/qf/rng.hpp`, `curve.hpp`, `threads.hpp` | derivadas automáticas, números aleatórios, curva, paralelismo |
| `include/qf/xasset/generic_mc.hpp` e `gmc/` | o motor: simulação, preço, CSA, VAs, sensibilidades |
| `include/qf/xasset/`: `netting`, `market`, `scenarios`, `brl_swaps`, `linalg` e as fórmulas de opção | apoio do motor. Sem eles, ele não compila |
| `include/qf/xasset/book_io/` e os construtores de mercado e trades que ele usa | leitura e conferência da carteira |
| `apps/calcular_carteira.cpp`, `apps/comparar_referencia.cpp`, `apps/agrupar_carteira.cpp` | os três programas. O último só é preciso para [distribuir a carteira](../integracao/distribuir.md) |

Conferido em 02/01/2027: só com esses arquivos, copiados para uma pasta vazia, os três programas compilam. O resultado da carteira de exemplo é o mesmo do repositório completo (diferença de 4e-9 real em R$ 13,6 milhões).

**Por onde a lista se confere:** siga os `#include` a partir dos três programas.

### O que ainda não se separa

- **Barreira, lookback, americana e CDS são compilados junto.** O motor trata os produtos no mesmo laço, e tirar um deles pede mexer no código. O que dá para fazer sem isso é **não aceitá-los na entrada** até que sejam validados.
- **`explain.hpp` e `quote.hpp` vêm junto** com a leitura da carteira, que usa partes deles. As telas de explain e de cotação, não.

## 2. Validação

| Teste | O que prova |
|---|---|
| `test_generic_mc.cpp` | o motor contra fórmulas fechadas, contra bump e contra a implementação didática, escrita à parte |
| `test_csa.cpp`, `test_kva.cpp`, `test_mva.cpp` | CSA, capital e margem inicial |
| `test_carteira.py` | leitura da pasta, mensagens de erro, e MtM e MVA refeitos sem o motor |
| [exemplo_a_mao.md](../conceitos/exemplo_a_mao.md) | um XVA inteiro refeito no papel |
| [reconciliacao_t0.md](reconciliacao_t0.md) | o MtM de swaps reais contra uma planilha, com as diferenças explicadas |
| [tarefas de integração](../integracao/tarefas/README.md) | o roteiro para conferir com os dados de quem adota |

`test_xva.cpp` e `test_hjm_mf.cpp` testam a **implementação didática**, e não o motor. Importam porque ela é a referência independente do `test_generic_mc.cpp`.

## 3. Laboratório

| Parte | Situação |
|---|---|
| `tools/web/`, `xva_portal.py`, `xva_quotes.py`, `xva_dashboards.py` | telas de demonstração. **Sem login de verdade** |
| `xva_db.py`, `xva_queue.py`, `calculadora.py`, `carteira_fila.py` | banco SQLite e fila da demonstração, com a da carteira |
| `bolsa.py`, `memoria.py`, `ftp.py`, `vertices.py` | análises em cima do resultado gravado |
| `mercado_b3.py`, `anbima_curvas.py` e a calibração | dados públicos para a demonstração |
| `qf/models/`, `qf/products/`, `xva.hpp`, `hjm.hpp`, `wwr.hpp` e as demos | capítulos de estudo |
| TARF, bermudana, swap cancelável, CDX | **não existem** aqui |

## 4. O que resolver antes de produção

**No cálculo**

| Limite | Tamanho medido | Onde |
|---|---|---|
| A curva é guardada em baldes de 21 dias úteis | até 0,2 bp, em dois swaps de IPCA | [reconciliacao_t0.md](reconciliacao_t0.md) |
| ACT/360 é aproximado a partir de dias úteis | cerca de 1,7 bp perto de fim de semana, num swap contra dólar | [taxas_flutuantes.md](../conceitos/taxas_flutuantes.md) |
| IPCA que reinicia a cada período tem uma convexidade que **depende da vol** | 6,5 bp no caso testado | [swaps_e_curvas_reais.md](swaps_e_curvas_reais.md) |
| A margem inicial vem pronta e não reduz o CVA | não medido | [mva.md](../conceitos/mva.md) |
| Os pesos do KVA são os de Basileia, e o modelo é simplificado | não medido | [kva.md](../conceitos/kva.md) |
| Não há sensibilidade à correlação | não medido | |

O terceiro não é um erro: o preço inclui a convexidade. Mas ele só bate com outro sistema se as vols forem as mesmas.

**Na validação**

- CVA, DVA, FVA e PFE **ainda não foram comparados com um sistema em uso**. Só o MtM foi, em poucos swaps.
- Mercado e carteiras dos testes de VA são inventados.

**Na operação**

- **Acesso.** As telas usam uma chave no endereço, e servem só na própria máquina. Precisam do login corporativo.
- **Licença.** O repositório não tem arquivo de licença. Defina as condições de uso antes de copiá-lo para outro lugar.
- **Integração contínua.** Os testes rodam à mão, com `ctest`.

**Uma decisão a tomar: derivadas próprias ou de biblioteca?** A fita de `include/aad/` é pequena e fácil de auditar, mas depende de quem a escreveu. CoDiPack, XAD e AADC são mantidas por outros, e trazem custo, licença e uma dependência. As sensibilidades do motor quase não usam a fita: saem de fórmulas escritas à mão, e a fita completa serve para conferi-las. Por isso a troca é menor do que parece. A comparação está em [arquitetura_xva_aad_producao.md](arquitetura_xva_aad_producao.md#62-fita-própria-vs-biblioteca-de-ad-madura).

## 5. Números de desempenho

```powershell
py tools/benchmark_resumo.py --saida out/benchmark.md
```

Roda três cenários inventados em cerca de dois minutos e grava a tabela pronta para anexar: tempo, memória, todos os VAs, deltas, vegas e a conferência contra bump. A última medição está em [arquitetura_xva_aad_producao.md](arquitetura_xva_aad_producao.md#85-resumo-reproduzível).

## 6. Ordem sugerida para avaliar

1. Compilar e rodar os testes: [tarefa 00](../integracao/tarefas/00_ambiente.md).
2. Calcular a carteira de exemplo e refazer um swap à mão.
3. Ligar cinco swaps próprios e comparar **só o MtM**.
4. Só depois, EPE, PFE e os VAs de um netting set.
5. Decidir o que do laboratório vale refazer no ambiente corporativo. O desenho se aproveita mais do que o código.
