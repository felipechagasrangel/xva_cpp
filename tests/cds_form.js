// CDS na tela do Sales. Chamado por test_cds.py:  node tests/cds_form.js pagina.html universo.json
"use strict";
const {ctx, vm, checks, sent, check, open} = require("./dom.js");
const words = f => f.root.all(n => n.tag === "p" && n.visible).map(n => n.textContent).join(" ");
async function start() {
  const f = open();
  await f.click("Cliente novo"), await f.set("Seu nome", "Vendas 1"), await f.set("Rating", "A"), await f.click("CDS");
  return f;
}
(async () => {
  let f = await start();
  check(f.get("Referência").options.map(o => o.textContent).join() === "EMISSOR_A (USD),EMISSOR_B (R$)" && f.get("Nós").options.map(o => o.textContent).join() === "compra proteção,vende proteção", "tela: referências do arquivo, e compra ou venda de proteção");
  check(f.labels().includes("Spread (bp)") && f.labels().includes("Quebra junto %") && !f.labels().some(l => /Moeda|Extingue|Barreira|Tenor|Dias da média/.test(l)), "tela: só os campos do CDS");
  check(/1,0 ano 120,0 bp.*5,0 anos 220,0 bp.*40%/.test(words(f)), "tela: mostra os spreads de hoje e a recuperação");
  await f.set("Prazo", "1500");
  check(/cotado até 5,0 anos.*extrapolada/.test(words(f)), "tela: avisa quando o prazo passa do último spread");
  await f.set("Prazo", "1260");
  let r = await f.send(), t = r.body?.trades[0] || {};
  sent.par = r.body;
  check(t.product === "cds" && t.pair === "EMISSOR_A" && t.level === null && t.joint === 0 && t.side === 1 && t.extinguisher === null && t.maturity_days === 1260, "tela envia: spread vazio vira a mercado");
  await f.set("Referência", "EMISSOR_B"), await f.set("Nós", "-1"), await f.set("Spread", "230,5"), await f.set("Quebra junto", "15");
  r = await f.send(), t = r.body?.trades[0] || {}, sent.sell = r.body;
  check(t.pair === "EMISSOR_B" && Math.abs(t.level - 0.02305) < 1e-12 && t.joint === 0.15 && t.side === -1, "tela envia: spread em bp e a quebra conjunta em %");
  await f.click("+ Incluir outra operação"), await f.click("NDF de câmbio");
  r = await f.send(), sent.mix = r.body;
  check(r.body?.trades.length === 2 && !("joint" in r.body.trades[1]), "tela envia: CDS junto com NDF");
  vm.runInContext("U.credits=[]", ctx);
  f = open();
  check(!f.root.all(n => n.tag === "button" && n.visible).some(n => n.textContent.startsWith("CDS")), "tela: servidor sem --cds não oferece o produto");
  process.stdout.write(JSON.stringify({checks, sent}));
})().catch(e => { process.stderr.write(String(e.stack)); process.exit(1); });
