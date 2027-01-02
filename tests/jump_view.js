// jumpView de tools/web/base.js: direção, CVA por ponto e CVA de wrong-way risk. Roda no ctest, se houver node.   node tests/jump_view.js
"use strict";
const fs = require("fs"), path = require("path");
const lib = fs.readFileSync(path.join(__dirname, "../tools/web/base.js"), "utf8"), a = lib.indexOf("function jumpView"), b = lib.indexOf("const jumpName");
const jumpView = new Function(lib.slice(a, b) + "return jumpView;")();
const near = (x, y) => Math.abs(x - y) < 1e-9, bad = [], check = (ok, t) => { if (!ok) bad.push(t); };
const J = [[-.2, 50, 0, 0], [-.1, 70, 0, 0], [0, 100, 5, 1], [.1, 140, 9, 0], [.2, 200, 14, 0], [.3, 290, 20, 0]], use = x => J.map(r => [r[0], r[1], r[2], r[0] === x ? 1 : 0]);
let v = jumpView(J);
check(v.charge === 0 && near(v.point, 4) && v.dir === "wrong-way" && v.at(.2)[1] === 200, "sem salto oficial: cobra zero, e a sensibilidade e a diferenca entre 0 e +10%");
v = jumpView(use(.2)); check(v.charge === 100 && near(v.point, 9), "salto oficial de 20%: cobra 100, e a sensibilidade vai de 20% a 30%");
v = jumpView(use(.3)); check(v.charge === 190 && near(v.point, 9), "no ultimo salto, vale o intervalo anterior");
v = jumpView([...J.slice(0, 4).map(r => [...r.slice(0, 3), 0]), [.15, 165, 11, 1], ...J.slice(4)]); check(v.charge === 65 && near(v.point, 7), "salto oficial no meio: de 15% a 20%");
v = jumpView(J.map(r => [r[0], 300 - r[1], 0, r[3]])); check(v.dir === "right-way" && near(v.point, -4), "right-way");
v = jumpView(J.map(r => [r[0], 77, 3, r[3]])); check(v.dir === "neutro" && v.charge === 0 && v.point === 0, "sem dolar: neutro");
check(jumpView([]) === null && jumpView(undefined) === null, "rodada antiga: sem escada");
console.log(bad.join("; ") || "ok");
process.exit(bad.length ? 1 : 0);
