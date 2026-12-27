# 07 Lote grande

**Objetivo:** rodar muitas carteiras e datas, e entregar uma lista curta de diferenças, cada uma com causa.

**Antes:** tarefas 02 a 06 prontas para uma data.

## Passos

1. Um script gera `trabalho/casos/<data>_<grupo>/` para cada data e grupo de netting sets, sempre com os mesmos adapters.
2. Comece por 5 casos, depois 50, depois todos.
3. Primeiro só o MtM, depois tudo:

```powershell
py tools/integracao/rodar_casos.py trabalho/casos trabalho/saida --so-mtm
```
```powershell
py tools/integracao/rodar_casos.py trabalho/casos trabalho/saida
```

4. Junte os `diferencas.csv`, filtre `fora` e `falta_aqui`, e agrupe por produto, medida e pista.
5. Classifique cada grupo: `dado da origem`, `adapter`, `convenção`, `modelo` ou `suspeita no motor`.
6. Corrija primeiro o grupo que explica mais diferenças, e rode **tudo** de novo.

Com muitos cenários comparados, algumas diferenças passam de 3 erros padrão por acaso, cerca de 3 em cada 1.000. Rode esses casos com outra `semente`: se a diferença some, era ruído.

## Pronto quando

- `trabalho/relatorio.md` traz: casos rodados, % ok por produto e medida, tabela de grupos com causa, tamanho em reais e próximo passo.
- Nenhuma tolerância foi afrouxada sem aprovação.

## Pare e pergunte se

- A causa é `suspeita no motor`. Monte o caso mínimo com números inventados (seção 7 do [guia](../guia_de_adapters.md)) e entregue à pessoa.
