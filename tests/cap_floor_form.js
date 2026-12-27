// Cap e floor na tela do Sales. Chamado por test_cap_floor.py:  node tests/cap_floor_form.js pagina.html universo.json
"use strict";
const {ctx, vm, checks, sent, check, open} = require("./dom.js");
async function start() {
  const f = open();
  await f.click("Cliente novo"), await f.set("Seu nome", "Vendas 1"), await f.set("Rating", "A"), await f.click("Cap e floor de juros");
  return f;
}
(async () => {
  let f = await start();
  check(f.labels().includes("Pagamento") && f.labels().includes("Strike % a.a.") && !f.labels().some(l => /Tenor|Moeda|Dias da média|Quantidade/.test(l)), "tela: cap de CDI pergunta o pagamento e o strike em % ao ano");
  await f.set("Strike", "13,75"), await f.set("Pagamento", "end");
  let r = await f.send(), t = r.body?.trades[0] || {};
  sent.cdi = r.body;
  check(t.product === "cap_cdi" && t.level === 0.1375 && t.tenor === "end" && t.side === 1 && t.pair === null, "tela envia: cap de CDI com o strike em fração e um pagamento no fim");
  await f.set("Produto", "floor_sofr");
  check(f.labels().includes("Tenor") && !f.labels().includes("Pagamento") && f.get("Tenor").value === "3M" && f.get("Strike").value === "", "tela: em SOFR pergunta o tenor, e o strike do outro produto é apagado");
  await f.set("Nós", "-1");
  r = await f.send(), t = r.body?.trades[0] || {};
  sent.sofr = r.body;
  check(t.product === "floor_sofr" && t.tenor === "3M" && t.level === null && t.side === -1, "tela envia: floor vendido de Term SOFR no dinheiro");
  const js = x => vm.runInContext(x, ctx);
  check(js(`level("cap_sofr",0.045)`) === "4,5000% a.a." && js(`sideName("floor_cdi",-1)`) === "venda" && js(`pname1({product:"cap_sofr",tenor:"1D"})`) === "Cap de SOFR 1D", "texto: strike em % ao ano, compra ou venda, e o tenor no nome");
  f = open(), await f.click("Taxa contra CDI");
  check(!f.labels().includes("Pagamento") && f.labels().includes("Taxa % a.a."), "tela: os produtos de antes não mudaram");
  process.stdout.write(JSON.stringify({checks, sent}));
})().catch(e => { process.stderr.write(String(e.stack)); process.exit(1); });
