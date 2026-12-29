# Tabela de convenções (modelo)

Copie para `trabalho/convencoes.md` e preencha lá. **Não preencha este arquivo:** ele está no repositório.

`Situação`: `provada` (um número da origem foi refeito à mão), `perguntar` (ambígua, esperando a pessoa responsável) ou `não se aplica`. Um adapter só usa linhas `provada`.

| Assunto | Pergunta | Resposta | Prova (arquivo, linha, conta) | Situação |
|---|---|---|---|---|
| Ponto de vista | MtM positivo é ganho do banco ou do cliente? | | | |
| Ponto de vista | "comprado" e "recebe" são do banco? | | | |
| MtM | inclui o pagamento de hoje? | | | |
| Números | decimal, milhar, unidades ou milhares? | | | |
| Datas | formato? datas já ajustadas para dia útil? | | | |
| Calendário | feriados nacionais, ou outro? | | | |
| Curva pré/DI | taxa ou desconto? exponencial/252? | | | |
| Cupom cambial | limpo ou sujo? linear/360? | | | |
| SOFR | taxa zero, par ou desconto? contagem? | | | |
| Juro real | qual curva? qual IPCA (projeção entre divulgações)? | | | |
| Câmbio | spot ou PTAX? de que horário? | | | |
| Swap | notional original ou saldo atual? | | | |
| Swap | acumulado traz o percentual do CDI? e o spread? | | | |
| Swap | amortização em valor ou em % do original? | | | |
| NDF | dia do fixing em relação ao vencimento? | | | |
| Opção | quantidade em dólares ou em reais? prêmio incluído no MtM? | | | |
| Vol de juros | normal ou lognormal? ao ano? de que taxa? | | | |
| Vol de câmbio | à vista ou a termo? no dinheiro? com smile? | | | |
| Correlação | entre quais fatores? de retornos ou de níveis? | | | |
| Componentes principais | os fatores já estão multiplicados pela vol? ao ano ou ao dia? | | | |
| Crédito | PD acumulada, por período, hazard ou spread? | | | |
| LGD | por cliente? qual é a do banco? | | | |
| CVA e DVA | contam só enquanto os dois lados estão vivos? | | | |
| Sinal dos VAs | custo é positivo ou negativo? | | | |
| Funding | spread sobre CDI? captação e aplicação separadas? | | | |
| Funding | o colateral reduz o FVA? | | | |
| CSA | threshold e MTA em que moeda? de quem? | | | |
| CSA | MPOR em dias úteis ou corridos? | | | |
| CSA | frequência da margem? que grade o sistema de origem usa em cada uma, inclusive na mensal? | | | |
| EPE e ENE | descontadas? em que medida (preço ou histórica)? | | | |
| PFE | quantil? vols históricas? líquido de colateral? | | | |
