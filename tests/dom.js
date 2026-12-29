// DOM minimo para usar as telas de cotacao fora do navegador. Usado por csa_form.js e commodity_form.js.
"use strict";
const fs = require("fs"), vm = require("vm");
class Node {
  constructor(tag) { this.tag = tag; this.kids = []; this.on = {}; this.style = {}; this.attrs = {}; this.dataset = {}; this.className = ""; this.own = ""; this.up = null; this.disabled = false;
    this.classList = {add() {}, remove() {}, toggle() {}}; }
  setAttribute(k, v) { this.attrs[k] = v; if (k === "style") for (const s of v.split(";")) { const [a, b] = s.split(":"); if (b != null) this.style[a.trim()] = b.trim(); } if (k === "placeholder") this.placeholder = v; if (k === "value") this.val = String(v); }
  getAttribute(k) { return this.attrs[k]; }
  append(...a) { for (const k of a) { const n = k instanceof Node ? k : Object.assign(new Node("#text"), {own: String(k)}); if (n.up) n.remove(); n.up = this; this.kids.push(n); } }
  replaceChildren(...a) { for (const k of this.kids) k.up = null; this.kids = []; this.own = ""; this.append(...a); }
  remove() { if (this.up) this.up.kids.splice(this.up.kids.indexOf(this), 1); this.up = null; }
  addEventListener(k, f) { (this.on[k] ??= []).push(f); }
  async fire(k, e = {}) { for (const f of this.on[k] || []) await f({target: this, preventDefault() {}, ...e}); }
  get textContent() { return this.own + this.kids.map(k => k.textContent).join(""); }
  set textContent(t) { this.replaceChildren(); this.own = String(t); }
  get firstChild() { return this.kids[0]; }
  get options() { return this.all(n => n.tag === "option"); }
  get value() { if (this.tag !== "select") return this.val ?? ""; const o = this.options, s = o.find(x => x.selected) || o[0]; return s ? s.val : ""; }
  set value(v) { if (this.tag !== "select") { this.val = String(v); return; } const o = this.options; if (!o.some(x => x.val === String(v))) throw new Error("opcao inexistente: " + v); for (const x of o) x.selected = x.val === String(v); }
  all(f) { return this.kids.flatMap(k => [...(f(k) ? [k] : []), ...k.all(f)]); }
  querySelectorAll(s) { const t = s.split(","); return this.all(n => t.includes(n.tag)); }
  querySelector(s) { return this.querySelectorAll(s)[0] || null; }
  focus() {}
  scrollIntoView() {}
  get visible() { for (let n = this; n; n = n.up) if (n.style.display === "none") return false; return true; }
}
const [page, universe] = process.argv.slice(2), html = fs.readFileSync(page, "utf8");
const ids = {}, body = new Node("body");
body.dataset.role = "sales";
const asked = [];
const ctx = vm.createContext({console, URLSearchParams, Intl, setTimeout, setInterval() {}, innerWidth: 1200, innerHeight: 800, sessionStorage: {}, location: {hash: "#k=x", search: ""}, addEventListener() {},
  document: {body, documentElement: {clientWidth: 1200}, querySelector: () => null, querySelectorAll: () => [], createElement: t => new Node(t), createElementNS: (_, t) => new Node(t), getElementById: i => ids[i] ??= new Node("div"), addEventListener() {}},
  fetch: (url, o) => { if (o.body) asked.push(JSON.parse(o.body)); return new Promise(() => {}); }});  // a rede nunca responde: o teste le o que seria enviado
vm.runInContext(html.match(/<script>([\s\S]*)<\/script>/)[1], ctx);
ctx.universe = JSON.parse(fs.readFileSync(universe, "utf8"));
vm.runInContext("U=universe", ctx);

const checks = [], sent = {}, check = (ok, t) => checks.push([!!ok, t]);
const label = l => l.kids[0].textContent;
function open() {
  const root = vm.runInContext("newForm()", ctx);
  const f = {root, labels: () => root.all(n => n.tag === "label" && n.visible).map(label),
    get: n => { const l = root.all(x => x.tag === "label" && x.visible && label(x).startsWith(n))[0]; if (!l) throw new Error("campo fora da tela: " + n); return l.all(x => ["input", "select"].includes(x.tag))[0]; },
    set: async (n, v) => { const i = f.get(n); i.value = v; await i.fire("input"); await i.fire("change"); },
    click: async t => { const b = root.all(x => x.tag === "button" && x.visible && x.textContent.startsWith(t))[0]; if (!b) throw new Error("botao fora da tela: " + t); await b.fire("click"); },
    send: async () => { asked.length = 0; const b = root.all(x => x.tag === "button" && x.textContent.startsWith("Cotar"))[0]; (ids.problem ??= new Node("div")).replaceChildren(); b.fire("click"); await new Promise(r => setTimeout(r, 5)); return asked[0] ? {body: asked[0]} : {error: ids.problem.textContent}; }};
  return f;
}
module.exports = {Node, ctx, vm, checks, sent, check, label, open, asked};
