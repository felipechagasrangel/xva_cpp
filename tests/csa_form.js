// Usa a tela do Sales fora do navegador: um DOM minimo, o formulario de verdade. Chamado por test_csa.py.
//   node tests/csa_form.js pagina.html universo.json   -> JSON: {checks: [[ok, texto]], sent: {nome: pedido}}
"use strict";
const {ctx, vm, checks, sent, check, open} = require("./dom.js");
async function fresh(posts, extra = {}) {
  const f = open();
  await f.click("Cliente novo");
  await f.set("Seu nome", "Vendas 1"), await f.set("Rating", "A");
  if (posts) await f.set("CSA", "1"), await f.set("Quem entrega", posts);
  for (const [k, v] of Object.entries(extra)) await f.set(k, v);
  await f.click("Taxa contra CDI");
  return f;
}
const FIELDS = {both: ["Threshold do cliente", "Threshold nosso", "MTA do cliente", "MTA nosso", "MPOR", "Frequência da margem", "Colateral recebido"], client: ["Threshold do cliente", "MTA do cliente", "MPOR", "Frequência da margem", "Colateral recebido"], own: ["Threshold nosso", "MTA nosso", "MPOR", "Frequência da margem"]};
const shown = f => f.labels().filter(l => /^(Threshold|MTA|MPOR|Frequência|Colateral)/.test(l)), fits = (f, w) => shown(f).length === FIELDS[w].length && FIELDS[w].every((x, i) => shown(f)[i].startsWith(x));
const sentence = f => f.root.all(n => n.tag === "p" && n.visible).map(n => n.textContent).join(" ");
(async () => {
  let f = open();
  check(f.labels().includes("Rating") && /Escolha o rating/.test((await (await f.click("NDF de câmbio"), f.send())).error), "tela: abre em cliente novo, e sem rating nada e enviado");
  f = open();
  await f.click("Netting set que já existe");
  check(!f.labels().some(l => /^(CSA|Quem entrega|Threshold)/.test(l)), "tela: netting set que ja existe nao pergunta CSA");
  await f.click("Cliente novo");
  check(f.labels().includes("CSA") && !shown(f).length && !f.labels().includes("Quem entrega colateral"), "tela: sem CSA, os termos ficam escondidos");
  await f.set("CSA", "1");
  check(f.get("Quem entrega").value === "both" && fits(f, "both") && !/Protege/.test(sentence(f)), "tela: com CSA, comeca bilateral, com os sete termos");
  const said = Object.fromEntries(f.get("Quem entrega").options.map(o => [o.value, o.textContent]));
  check(Object.keys(said).join() === "both,client,own" && /^bilateral/.test(said.both) && said.client === "unilateral: só o cliente" && said.own === "unilateral: só nós", "tela: cada rotulo de quem entrega leva ao valor certo");
  let ok = true;
  for (const w of ["client", "own", "client", "both", "own", "both"]) await f.set("Quem entrega", w), ok = ok && fits(f, w) && /Protege só a nós/.test(sentence(f)) === (w === "client") && /Protege só o cliente/.test(sentence(f)) === (w === "own");
  check(ok, "tela: a cada troca, so os campos e o aviso de quem entrega");
  await f.set("CSA", "");
  check(!shown(f).length && !/Protege/.test(sentence(f)), "tela: voltar para sem CSA esconde tudo");

  const S = async (name, w, extra) => { const r = await (await fresh(w, extra)).send(); if (r.error) check(false, `tela: ${name}: ${r.error}`); else sent[name] = r.body; return r.body?.csa; };
  const same = (a, b) => JSON.stringify(Object.entries(a || {}).sort()) === JSON.stringify(Object.entries(b).sort());
  check(await S("none", null) === "none", "tela envia: sem CSA");
  check(!("client_fx_jump" in sent.none) && !(await fresh(null)).labels().some(l => /^Dólar/.test(l)), "tela: o salto do dolar no default do cliente nao e pergunta do Sales");
  check(same(await S("both", "both"), {posts: "both", threshold_cpty: 0, mta_cpty: 5e5, mpor_days: 10, reuse: true, margin: "monthly"}), "tela envia: bilateral; o nosso lado em branco nao vai, e o servidor copia");
  check(same(await S("both_own_terms", "both", {"Threshold nosso": "2.000.000", "MTA nosso": "100.000", "Colateral recebido": ""}), {posts: "both", threshold_cpty: 0, threshold_own: 2e6, mta_cpty: 5e5, mta_own: 1e5, mpor_days: 10, reuse: false, margin: "monthly"}), "tela envia: bilateral com termos diferentes de cada lado, e colateral segregado");
  check(same(await S("client", "client", {"Threshold do cliente": "1.000.000", "MPOR": "5", "Frequência da margem": "weekly"}), {posts: "client", threshold_cpty: 1e6, mta_cpty: 5e5, mpor_days: 5, reuse: true, margin: "weekly"}), "tela envia: so o cliente, sem threshold nosso");
  check(same(await S("own", "own", {"Threshold nosso": "0", "MTA nosso": "300.000"}), {posts: "own", threshold_own: 0, mta_own: 3e5, mta_cpty: 3e5, mpor_days: 10, reuse: true, margin: "monthly"}), "tela envia: so nos, com o nosso MTA tambem na devolucao");
  f = await fresh("both", {"Threshold nosso": "7.000", "MTA nosso": "9.000"});
  await f.set("Quem entrega", "client");
  let c = (await f.send()).body?.csa;
  check(c && !("threshold_own" in c) && !("mta_own" in c), "tela: o que foi digitado num campo que sumiu nao e enviado");
  const err = async (w, extra, part) => { const r = await (await fresh(w, extra)).send(); return !r.body && r.error.includes(part); };
  check(await err("own", {}, "Preencha Threshold nosso") && await err("own", {"Threshold nosso": "0"}, "Preencha MTA nosso") && await err("client", {"MTA do cliente": ""}, "Preencha MTA do cliente") && await err("both", {"MPOR": ""}, "Preencha MPOR"), "tela: campo de quem entrega em branco: avisa qual, e nada e enviado");
  check(await err("client", {"Threshold do cliente": "1.5"}, "não é válido") && await err("own", {"Threshold nosso": "abc"}, "não é válido"), "tela: numero mal escrito: avisa, e nada e enviado");

  const text = c => vm.runInContext(`csaText(${JSON.stringify(c)})`, ctx), T = {threshold_cpty: 1e6, threshold_own: 2e6, mta_cpty: 5e5, mta_own: 3e5, mpor_days: 10, reuse: true};
  const {threshold_own, ...cl} = T, {threshold_cpty, ...ow} = T;
  const one = {...cl, posts: "client", mta_own: 5e5, mpor_days: 1, reuse: false};
  check(text("none") === "Sem CSA" && text(undefined) === "Sem CSA" && text("mta") === "Com CSA bilateral: threshold 0, MTA 500 mil, MPOR de 10 dias úteis", "texto do CSA: sem CSA, e os pedidos antigos");
  check(["daily", "weekly", "biweekly", "monthly"].map(m => text({...T, margin: m}).match(/margem (\S+)$/)?.[1]).join() === "diária,semanal,quinzenal,mensal", "texto do CSA: a frequencia da margem");
  check(text(T) === text({...T, posts: "both"}) && text(T).startsWith("Com CSA bilateral: threshold 1 mi do cliente e 2 mi nosso, MTA 500 mil do cliente e 300 mil nosso"), "texto do CSA: bilateral com termos diferentes; pedido antigo sem o campo novo = bilateral");
  check(text(one) === "Com CSA unilateral, só o cliente entrega: threshold 1 mi, MTA 500 mil, MPOR de 1 dia útil, colateral recebido segregado", "texto do CSA: so o cliente");
  check(text({...ow, posts: "own", reuse: false}).startsWith("Com CSA unilateral, só nós entregamos: threshold 2 mi,") && !/segregado|undefined|NaN|–/.test(text({...ow, posts: "own", reuse: false})), "texto do CSA: so nos, sem falar de colateral recebido");

  ctx.universe.sets = [{id: "X-1", book: "B", rating: "A", trades: 1, csa: true, csa_terms: one}, {id: "X-2", book: "B", rating: "A", trades: 1, csa: true, csa_terms: T}, {id: "X-3", book: "B", rating: "A", trades: 1, csa: false}];
  const seek = async t => { const g = open(), q = g.root.all(n => n.tag === "input" && n.attrs.type === "search")[0]; q.value = t; await q.fire("input"); return g.root.all(n => n.tag === "button" && n.className === "hit").map(n => n.textContent.slice(0, 3)).join(); };
  check(await seek("unilateral") === "X-1" && await seek("bilateral") === "X-2" && await seek("sem csa") === "X-3" && await seek("com csa") === "X-1,X-2", "busca: unilateral, bilateral, com CSA e sem CSA");
  check(await seek("") === "" && await seek("  ") === "" && await seek("x-") === "X-1,X-2,X-3" && await seek("x-2") === "X-2", "busca: nada aparece antes de digitar, e a lista estreita conforme se digita");
  ctx.universe.config = {mpor_days: 0, paths: 5000, pfe_quantile: 95, pfe_fx_drift: "carry"};
  const g = await fresh("both"), r = await g.send();
  check(!shown(g).some(l => l.startsWith("MPOR")) && shown(g).length === 6 && /MPOR de 0 dias úteis, definido na Configuração/.test(sentence(g)) && r.body && !("mpor_days" in r.body.csa), "tela: com o MPOR na Configuracao, o Sales nao o preenche nem envia, e ve o que vale");
  check(text({...T, mpor_days: 0}).includes("MPOR de 0 dias úteis"), "texto do CSA: MPOR 0");
  process.stdout.write(JSON.stringify({checks, sent}));
})().catch(e => { process.stderr.write(String(e.stack)); process.exit(1); });
