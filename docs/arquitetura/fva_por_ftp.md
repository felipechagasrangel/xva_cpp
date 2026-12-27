# FVA para várias curvas de FTP, sem nova simulação

Pergunta: qual é o FVA se a tesouraria mudar a curva de FTP? E para dez curvas diferentes?

Resposta curta: guarde **dois números por netting set e por data**. Cada curva vira uma soma. A matriz de preços só é necessária em alguns casos (seção 3).

---

## 1. A conta

Em cada data da grade, `F` é o que o netting set precisa financiar (o valor menos a garantia que podemos usar). A parte positiva é captada; a negativa sobra.

    FVA = Σ_t  borrow(t) × need(t)  −  lend(t) × excess(t)

    need(t)   = E[ D(t) max( F(t), 0) ] × sobrevivência(t) × dt
    excess(t) = E[ D(t) max(−F(t), 0) ] × sobrevivência(t) × dt

O spread de FTP multiplica por fora da média. Ele não entra no `max` nem no desconto `D`, então a média sobre os cenários pode ser feita **antes** de escolher a curva.

Exemplo com um período de 1 ano, três cenários com o mesmo peso e sem desconto nem default:

| Cenário | F | max(F, 0) | max(−F, 0) |
|---|---|---|---|
| 1 | 300 | 300 | 0 |
| 2 | 60 | 60 | 0 |
| 3 | −120 | 0 | 120 |
| média | | **need = 120** | **excess = 40** |

- Captação 1,0%, aplicação 0,4%: 120 × 1,0% − 40 × 0,4% = 1,20 − 0,16 = **1,04**.
- Captação 1,5%, aplicação 0,4%: 1,80 − 0,16 = **1,64**. Nenhum cenário foi refeito.

---

## 2. Por que gravar por netting set

O `max` é por netting set, porque o FVA da carteira é a soma dos FVAs dos netting sets. Se os preços são somados na carteira inteira antes de gravar, um cliente compensa o outro, e não há como desfazer.

Dois netting sets, no mesmo cenário: `F = +100` e `F = −80`. Captação 1,0%, aplicação 0,4%.

- Por netting set: 100 × 1,0% − 80 × 0,4% = **0,68**.
- Pela soma (+20): 20 × 1,0% = **0,20**.

A diferença é `(borrow − lend)` vezes o que foi compensado. Ela some só quando as duas curvas são iguais e a sobrevivência de cada cliente não entra na conta. O teste em `test_views.cpp` mostra os dois casos numa carteira do demo: 254.652 por netting set contra 231.586 pela carteira inteira (9% menor), e o mesmo número nos dois com captação igual à aplicação.

---

## 3. Quando os dois números bastam

| O que muda | O que é preciso |
|---|---|
| Curva de FTP, qualquer formato, captação e aplicação separadas | só `need` e `excess` |
| FTP01 por faixa, spread que zera o FVA | só `need` e `excess` |
| Distribuição do FVA (percentis) | `D × F` por cenário, netting set e data |
| Regra de netting do funding (por cliente, por mesa, carteira) | `D × F` por cenário, no menor grupo que se quer combinar |
| CSA (threshold, MTA) | valor do netting set por cenário, também nas datas de margem |
| FTP aleatório, correlacionado com o mercado | caminhos do FTP e `D × F` por cenário |
| Mercado, trades, vol ou modelo | nova simulação |

Na conta deste projeto, a sobrevivência já está dentro de `need` e `excess`. Mudou a hazard, regrave.

Tamanho, para 400 netting sets e 240 datas mensais: os dois números ocupam 400 × 240 × 2 × 8 bytes = **1,5 MB**. A matriz com 5.000 cenários em `float` ocupa 400 × 240 × 5.000 × 4 bytes = **1,9 GB**. O projeto grava só os dois números; a matriz não foi implementada.

---

## 4. Como usar

A rodada diária grava a tabela `funding_profile` (`netting_set,t0,t1,need,excess`) a partir de `runs.schema = 3`. A carga no SQLite confere que `need` e `excess` com as curvas do dia refazem o FVA oficial de cada netting set.

As curvas ficam num CSV, em bp e anos ([ftp_ilustrativo.csv](../../data/ftp_ilustrativo.csv), números inventados):

```
curve,until,borrow_bp,lend_bp
FTP_B,1,120,40
FTP_B,3,150,50
FTP_B,5,180,60
```

```powershell
py tools/ftp.py out/xva.db data/ftp_ilustrativo.csv -o out/fva_por_ftp.csv
```

- **Por faixa** (padrão): 150 bp vale do ano 1 ao ano 3. A última faixa segue até o fim.
- **`--kind zero`**: o número é o spread médio de hoje até o prazo. 100 bp em 1 ano e 200 bp em 3 anos viram 100 bp no primeiro ano e 250 bp nos dois seguintes. Usar uma curva média como se fosse por faixa erra o FVA: confirme com a tesouraria qual das duas ela publica.
- A curva `hoje` aparece sempre, como referência.

Na tela, a aba **FTP** da carteira faz a mesma conta no navegador, com as curvas digitadas ali.

---

## 5. Para levar ao trabalho

1. No Monte Carlo da noite, some `D × max(F, 0)` e `D × max(−F, 0)` por netting set e data, enquanto os cenários passam. Não precisa guardar cenário.
2. Use o mesmo `F` do FVA oficial: com CSA, já depois da garantia.
3. Grave também a sobrevivência separada se quiser variar o crédito sem simular. Aqui ela já vem multiplicada.
4. Confira antes de usar: com a curva do dia, a soma tem de dar o FVA oficial.
5. Se ainda precisar da matriz (percentis), grave por netting set e já descontada.
