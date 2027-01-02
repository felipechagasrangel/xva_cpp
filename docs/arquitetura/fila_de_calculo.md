# A fila de cálculo: site de um lado, calculadora do outro

O site não calcula. Ele publica um pedido numa fila, uma calculadora livre pega, calcula e devolve o resultado. Para atender mais cotações, ligam-se mais calculadoras.

```text
 tela ──> site ──pedido──> [ fila de pedidos ] ──> calculadora 1
           ^                                  └──> calculadora 2 ...
           └──resultado── [ fila de resultados ] <──────┘
                 arquivos grandes: [ depósito ], só apontados pela mensagem
```

## Rodar

O portal liga uma calculadora sozinho. Nada muda no comando do dia a dia.

| Quero | Como |
|---|---|
| o de sempre | `py tools/xva_portal.py --open` |
| o site sem calcular nada | `--calculadoras 0`: os pedidos esperam na fila, e a tela avisa |
| ligar uma calculadora à parte | a mesma `XVA_CALC_KEY` nos dois lados, e `py tools/calculadora.py --url http://127.0.0.1:8760` |
| deixar núcleos para o resto do PC | `--nucleos-livres N`, no portal ou na calculadora. O padrão é 2; numa máquina só de cálculo, use 0 |

O número são processadores lógicos, os que o Gerenciador de Tarefas mostra. Os programas em C++ rodados direto usam todos, a não ser que exista a variável de ambiente `XVA_NUCLEOS_LIVRES`. O resultado não depende disso.

**Mais de uma calculadora por máquina não acelera.** Cada cálculo já usa todos os núcleos: oito cotações ao mesmo tempo levam quase o mesmo que uma depois da outra. Para ganhar vazão, mais máquinas.

## Dois pedidos por cotação

Os cenários de estresse levam mais tempo que todo o resto. Por isso cada cotação publica dois pedidos, marcados por `part`:

| `part` | Traz | Prioridade |
|---|---|---|
| `main` | VAs, PFE e gregas | sai primeiro |
| `stress` | os cenários de estresse e a escada do [salto do dólar no default](../conceitos/salto_cambio_default.md#8-quanto-se-perde-e-quanto-disso-é-o-salto) | só sai quando não há `main` esperando |

- O trader pode aprovar antes de o estresse chegar. Se ele falhar, o preço continua valendo.
- Um estresse que já começou vai até o fim. Com uma calculadora só, uma cotação nova pode esperar por ele.
- O pedido de estresse refaz a simulação base, sem gregas nem PFE. É o preço de não depender do outro resultado.
- Os números são os mesmos do cálculo inteiro de uma vez, dígito a dígito. O teste compara os dois.

## As mensagens

São JSON. O pedido leva tudo o que o cálculo usa; o que é grande vai para o depósito e entra só como nome.

```json
{"date": "2026-01-20", "quote": "Q0004", "version": 1, "part": "main", "engine": "3f9a1c0be2d4",
 "options": {"part": "main", "day": 11, "paths": 5000, "pfe-fx-drift": "carry", "new-rating": "AAA", "csa": "none"},
 "files": {"smile": {"name": "smile.csv", "blob": "614912c0e635..."}},
 "request": "product,side,notional,...", "swaps": null}
```

```json
{"date": "2026-01-20", "quote": "Q0004", "version": 1, "part": "main", "engine": "3f9a1c0be2d4",
 "by": "calculadora-1", "took": 0.354, "result": {"...": "..."}}
```

- `date`, `quote`, `version` e `part` identificam o cálculo. Recotar cria outra versão.
- `engine` é o hash do programa. Calculadora com outra versão não recebe o pedido.
- `blob` é o hash do conteúdo. O arquivo nunca muda, a calculadora guarda o que já baixou e confere o que chegou.
- Se a conta falha, vem `error` no lugar de `result`. Esse erro se repetiria, então não volta para a fila.

Os arquivos vão como estão (CSV ou o texto do mercado), porque é o que o motor lê. Parquet compensa em tabela grande, como carteiras inteiras ou resultado por cenário, e pede um passo de conversão na calculadora.

## O que acontece quando algo cai

| Situação | Resultado |
|---|---|
| a calculadora morre no meio | sem sinal por 15 s, o pedido volta para a fila |
| morre três vezes no mesmo pedido | a cotação (ou só o estresse dela) mostra erro, e a fila segue |
| o resultado chega duas vezes | o site ignora o segundo |
| o site reinicia | publica de novo o que estava sem resposta; se o mercado ou o motor mudou, o estresse que faltava pede para recotar |
| a fila está fora do ar | a cotação mostra erro, e o Sales pode recotar |

A regra que sustenta isso: **o pedido só sai da fila depois de o resultado estar guardado**. O preço é que um cálculo pode se repetir. Por isso quem recebe precisa ignorar o repetido.

## RabbitMQ

A classe `RabbitQueue` troca a fila do site pelo RabbitMQ. As mensagens são as mesmas.

```powershell
$env:XVA_RABBIT_URL = "amqps://USUARIO:SENHA@SERVIDOR/VHOST"
py tools/xva_portal.py --fila rabbit --deposito PASTA_COMPARTILHADA
```

E em cada máquina de cálculo, com a mesma variável:

```powershell
py tools/calculadora.py --fila rabbit --deposito PASTA_COMPARTILHADA
```

| Fila | Para quê |
|---|---|
| `cotacao.pedidos.VERSAO` | os pedidos `main`, uma fila por versão do motor |
| `cotacao.estresse.VERSAO` | os pedidos `stress`; a calculadora só busca aqui quando a de cima está vazia |
| `cotacao.resultados` | a volta |
| `cotacao.erros` | pedidos que falharam três vezes |

- Cada calculadora recebe um pedido por vez (`prefetch_count=1`).
- As filas são do tipo quorum (RabbitMQ 3.8 ou mais novo). Sem permissão para criá-las, peça-as prontas com os argumentos de `declare`, em `tools/xva_queue.py`.
- Pede o pacote `pika`. O endereço, que tem a senha, vem do ambiente e nunca da linha de comando nem da mensagem.
- Cada ambiente (teste, produção) precisa do seu `vhost`: dois sites na mesma fila disputariam os resultados.

> **Não testado contra um RabbitMQ de verdade.** O teste usa um `pika` simulado: confere a ordem das chamadas, a devolução e a fila de erros, mas não a rede, as permissões nem a versão do servidor. Antes de usar, repita com um servidor real as situações da tabela acima.

**Blob.** `Depot` guarda numa pasta e tem duas operações, `put(caminho)`, que devolve o nome, e `get(nome)`, que devolve o conteúdo. Para um serviço de blob, escreva uma classe com essas duas e passe-a no lugar.

## O que falta

- O site ainda precisa do programa `demo_quote` para montar a lista de carteiras ao abrir.
- As carteiras são sintéticas e saem do próprio motor. Com carteira real, ela vira mais um arquivo do depósito.
- O site escuta só em `127.0.0.1`. Com a fila do site, uma calculadora de outra máquina precisa de um túnel; entre máquinas, prefira o RabbitMQ.

**Carteira inteira.** O lote noturno usa as mesmas peças em filas próprias, `carteira.pedidos`, `carteira.resultados` e `carteira.erros`, para não atrasar as cotações: [distribuir.md](../integracao/distribuir.md#9-pela-fila). Ligue as calculadoras dele em outras máquinas: na mesma, as duas disputariam os núcleos.

Código: `tools/xva_queue.py` (filas e depósito), `tools/calculadora.py`, `tools/xva_quotes.py` (`enqueue` e `receive`). Teste: `tests/test_fila.py`.
