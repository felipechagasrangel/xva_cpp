"""Gera o relatorio HTML interativo a partir do JSON do demo_generic_mc. So biblioteca padrao.

    build/Release/demo_generic_mc.exe --csa mta --vega --export out/xva_report.json
    py tools/plot_xva.py out/xva_report.json -o out/xva_report.html --open

Com um cenario isolado, aparece tambem a aba Cenario:

    build/Release/demo_generic_mc.exe --csa mta --export-path 123 out/path_123.json
    py tools/plot_xva.py out/xva_report.json out/path_123.json -o out/xva_report.html

O HTML e um arquivo so: abre sem servidor e sem internet. Antes de gerar, o script confere se
as partes somam o total e se os vetores tem o tamanho das datas; se nao, para com erro.
"""
import argparse
import json
import math
import sys
import webbrowser
from pathlib import Path

HERE = Path(__file__).parent
TEMPLATE = HERE / "xva_report_template.html"
MEASURES = ("dcva", "ddva", "dfva", "dcolva", "dmva")


def compose(template, data):
    """Um HTML so: CSS e funcoes comuns (tools/web), a pagina e os dados."""
    # "<" escapado: um nome com </script> nao fecha o bloco
    blob = json.dumps(data, ensure_ascii=False, separators=(",", ":")).replace("<", "\\u003c")
    html = Path(template).read_text(encoding="utf-8")
    web = {f: (HERE / "web" / f).read_text(encoding="utf-8") for f in ("theme.css", "theme.js", "base.css", "base.js")}
    if "/*QUOTE*/" in html:  # telas de cotacao: chamadas ao servidor e estado comuns
        html = html.replace("/*QUOTE*/", (HERE / "web/quote.js").read_text(encoding="utf-8"), 1)
    for mark, text in (("/*CSS*/", web["theme.css"] + web["base.css"]),
                       ("/*LIB*/", web["base.js"]), ("/*DATA*/null", blob)):
        if html.count(mark) != 1:
            fail(f"{template}: esperava uma marca {mark}")
        html = html.replace(mark, text, 1)
    return html.replace("</head>", f'<script id="theme">{web["theme.js"]}</script>\n</head>', 1)


def render(template, data, out):
    html = compose(template, data)
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(html, encoding="utf-8")
    print(f"gravado: {out} ({out.stat().st_size / 1024:.0f} KB)")
    return out


def fail(msg):
    raise SystemExit(f"{Path(sys.argv[0]).stem}: {msg}")


def close(a, b, what):
    if not math.isclose(a, b, rel_tol=1e-7, abs_tol=1e-4):
        fail(f"{what}: {a} x {b}")


def same_len(v, n, what):
    if len(v) != n:
        fail(f"{what}: {len(v)} valores para {n} datas")


def check_report(d):
    s, t, tp = d["summary"], d["timeline"]["t"], d["timeline"]["t_pfe"]
    close(s["cva"] - s["dva"] + s["fca"] - s["fba"] + s["colva"] + s["mva"], s["total"], "cascata nao fecha no total")
    if "capital" in d:
        q = d["capital"]["netting_sets"]
        close(sum(n["ccr"] for n in q), s["kva_ccr"], "KVA de CCR por netting set")
        close(sum(n["cva"] for n in q), s["kva_cva"], "KVA de CVA por netting set")
        close(s["total"] + s["kva_ccr"] + s["kva_cva"], s["total_with_kva"], "total com KVA")
        for n in q:
            same_len(n["k_ccr"], len(t), f"{n['id']}.k_ccr")
            same_len(n["k_cva"], len(t), f"{n['id']}.k_cva")
    for k in ("cva", "dva", "colva", "mva"):
        close(sum(n[k] for n in d["netting_sets"]), s[k], f"soma dos netting sets, {k}")
    close(sum(f["fva"] for f in d["funding"]), s["fva"], "soma dos conjuntos de funding")
    for block in (d["netting_sets"], d.get("without_csa", {}).get("netting_sets", [])):
        for n in block:
            for k in ("epe", "ene"):
                same_len(n[k], len(t), f"{n['id']}.{k}")
            same_len(n["pfe"], len(tp), f"{n['id']}.pfe")
    for f in d["funding"]:
        same_len(f["epe"], len(t), f"funding {f['id']}")
    for c in d["sensitivities"]["curves"]:
        for m in MEASURES:
            same_len(c[m], len(c["tenors"]), f"{c['curve_name']}.{m}")
    for x in d["sensitivities"]["spreads"]:
        for m in MEASURES:
            same_len(x[m], len(x["edges"]) + 1, f"{x['kind']}.{m}")


def check_path(d):
    t, tn = d["t"], d["t_node"]
    if len(d["margin"]) != len(d["collateral_groups"]):
        fail("margin e collateral_groups com tamanhos diferentes")
    for n in d["netting_sets"]:
        same_len(n["mtm"], len(t), n["id"])
        same_len(n["exposure"], len(t), n["id"])
        # V - E tem de ser a soma dos saldos dos grupos do netting set
        held = [m["after"] for m, g in zip(d["margin"], d["collateral_groups"]) if g["netting_set"] == n["id"]]
        for i in range(len(t)):
            c = sum(h[i] for h in held)
            if abs(n["mtm"][i] - n["exposure"][i] - c) > 1e-6 * max(1.0, abs(n["mtm"][i])):
                fail(f"{n['id']}, t = {t[i]:.4f}: V - E = {n['mtm'][i] - n['exposure'][i]}, saldo = {c}")
    for x in d["spots"]:
        same_len(x["values"], len(tn), x["name"])
    same_len(d["log_b"], len(tn), "log_b")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("json", nargs="+", help="saida de --export e, opcionalmente, de --export-path")
    p.add_argument("-o", "--output", help="HTML de saida (padrao: o nome do 1o JSON)")
    p.add_argument("--open", action="store_true", help="abre no navegador")
    a = p.parse_args()

    data = {}
    for name in a.json:
        try:
            d = json.loads(Path(name).read_text(encoding="utf-8"))
        except (OSError, ValueError) as e:
            fail(f"{name}: {e}")
        kind = d.get("kind") if isinstance(d, dict) else None
        if kind not in ("report", "path"):
            fail(f"{name}: nao e um JSON do demo_generic_mc")
        if kind in data:
            fail(f"dois arquivos do tipo '{kind}': informe no maximo um relatorio e um cenario")
        (check_report if kind == "report" else check_path)(d)
        data[kind] = d

    out = render(TEMPLATE, data, a.output or Path(a.json[0]).with_suffix(".html"))
    if a.open:
        webbrowser.open(out.resolve().as_uri())


if __name__ == "__main__":
    sys.exit(main())
