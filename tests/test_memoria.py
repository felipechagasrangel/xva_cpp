"""Memoria de calculo em Excel.

    py tests/test_memoria.py build/Release/demo_carteiras.exe build/Release/demo_memoria.exe pasta_temporaria
"""
import contextlib
import io
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import memoria  # noqa: E402
import xva_dashboards  # noqa: E402
import xva_db  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    failures += not ok
    print("[ OK  ]" if ok else "[FALHOU]", what)


demo, exe = (str(Path(p).resolve()) for p in sys.argv[1:3])
Path(sys.argv[3]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[3]))
store = tmp / "store"
subprocess.run([demo, "--store", str(store), "--days", "3", "--paths", "64"], check=True, stdout=subprocess.DEVNULL)
st = xva_db.Store(store)
D = st.dates
M = "{http://schemas.openxmlformats.org/spreadsheetml/2006/main}"


def run(*args):
    """mensagem de erro ou None"""
    sys.argv[1:] = [str(store), "--exe", exe, "-o", str(tmp), *args]
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            memoria.main()
    except SystemExit as e:
        return str(e)


def read(path):
    """{aba: {celula: (valor, formula)}}"""
    with zipfile.ZipFile(path) as z:
        names = [s.get("name") for s in ET.fromstring(z.read("xl/workbook.xml")).iter(M + "sheet")]
        out = {}
        for i, name in enumerate(names, 1):
            cells = out[name] = {}
            for c in ET.fromstring(z.read(f"xl/worksheets/sheet{i}.xml")).iter(M + "c"):
                v, f = c.find(M + "v"), c.find(M + "f")
                cells[c.get("r")] = (v.text if v is not None else "".join(c.itertext()), f.text if f is not None else None)
        return out


sets = [r["netting_set"] for b in st.parts[D[1]] for r in st.read("netting_sets", D[1], b)]
err = run("--date", D[1], *(x for s in sets for x in ("--set", s)))
check(err is None and all((tmp / f"memoria_{s}_{D[1]}.xlsx").exists() for s in sets), f"os {len(sets)} netting sets de um dia do passado refazem o XVA oficial")
csa = {r["netting_set"]: r["csa"] for b in st.parts[D[1]] for r in st.read("netting_sets", D[1], b)}
for has in (0, 1):
    s = next(k for k in sets if csa[k] == has)
    x = read(tmp / f"memoria_{s}_{D[1]}.xlsx")
    want = ["Precos", "Descontos", "Sobrevivencia", "Conta", "Resultado"] + ["Colateral", "Margem"] * has + ["Fluxos", "Dados"]
    check(list(x) == want, f"abas {'com' if has else 'sem'} CSA: {', '.join(want)}")
    bad = [f for sh in x.values() for _, f in sh.values() if f for n in re.findall(r"'?([A-Za-z]+)'?!", f) if n not in x]
    empty = [f for name, sh in x.items() for _, f in sh.values() if f for r in re.findall(r"(?<![A-Za-z!$':])([A-Z]{1,3}\d+)\b", f) if r not in sh]
    check(not bad and not empty, "formulas so apontam para abas e celulas que existem")
    fixed = [k for k, (v, f) in {**x["Conta"], **x["Sobrevivencia"]}.items() if not f and not k.startswith("A") and k not in ("A1",)]
    check(len(fixed) == 1, "Conta e Sobrevivencia so tem formulas (fora o fim do ultimo periodo)")

paid = {r["netting_set"]: r["value"] for b in st.parts[D[1]] for r in st.read("measures", D[1], b) if r["measure"] == "mva"}
check(all((paid[s] > 0) == bool(csa[s]) for s in sets), "na demo, MVA so nos netting sets com CSA")
f = store / "measures" / f"date={D[1]}" / "CARTEIRA_1.csv"
old = f.read_bytes()
f.write_bytes(re.sub(rb"(C1-NS1,fva,)([^,]*)", lambda m: m[1] + repr(float(m[2]) + 1).encode(), old))
(tmp / f"memoria_C1-NS1_{D[1]}.xlsx").unlink()
err = run("--date", D[1], "--set", "C1-NS1")
check(err and "FVA" in err and "nao gerado" in err and not (tmp / f"memoria_C1-NS1_{D[1]}.xlsx").exists(), "oficial diferente do refeito: recusa e nao gera o arquivo")
f.write_bytes(old)
err = run("--date", D[1], "--set", "C1-NS1", "--market-seed", "8")
check(err and "nao gerado" in err, "outro mercado: recusa")
err = run("--date", D[1], "--set", "XX")
check(err and "XX" in err, "netting set inexistente: recusa")

# moedas sem curva propria: dois trades de cada, sem mexer no resto; a memoria diz de onde veio a taxa
CSV = str(Path(__file__).resolve().parent.parent / "data" / "moedas_ilustrativo.csv")
rich = tmp / "moedas"
subprocess.run([demo, "--store", str(rich), "--days", "3", "--paths", "64", "--currencies", CSV], check=True, stdout=subprocess.DEVNULL)
sm, book = xva_db.Store(rich), {}
for x in (st, sm):
    for b in x.parts[D[2]]:
        for r in x.read("positions", D[2], b):
            book.setdefault(r["netting_set"], {}).setdefault(x is sm, set()).add((r["trade_id"], r["product"]))
new = {s: {p for _, p in v[True] - v[False]} for s, v in book.items() if v[True] != v[False]}
same = lambda x: {s: v for b in x.parts[D[2]] for s, v in xva_db.levels(x, D[2], b).items() if s not in new}
check(set().union(*new.values()) == {f(c) for c in ("EUR", "MXN", "CLP") for f in ("NDF {}".format, "{} x CDI".format)} and same(st) == same(sm) and len(same(st)) > 5,
      "rodada com moedas: um NDF e um swap de cada, e os outros netting sets iguais digito a digito")
with contextlib.redirect_stdout(io.StringIO()):
    xva_db.load(rich, tmp / "m.db")  # a carga confere o explain; se nao fechar, sai com erro
clp = next(s for s, v in new.items() if "NDF CLP" in v)
store = rich
err = run("--date", D[1], "--set", clp)
check(err and "--currencies" in err, "memoria sem o arquivo de moedas da noite: recusa e diz o que falta")
err = run("--date", D[1], "--set", clp, "--currencies", CSV)
words = [v for v, _ in read(tmp / f"memoria_{clp}_{D[1]}.xlsx")["Dados"].values()]
check(err is None and "CLPBRL" in words and any("PREMISSA" in str(w) for w in words), "a memoria traz a origem da taxa: premissa, no CLP")

# commodities e fixings oficiais: a rodada carrega no banco, e a memoria mostra fluxos, vol em reais e cada fixing
DATA = Path(__file__).resolve().parent.parent / "data"
GOODS = ["--commodities", str(DATA / "commodities_ilustrativo.csv")]
OFFICIAL = [*GOODS, "--fixings", str(DATA / "fixings_ilustrativo.csv")]
store = tmp / "commodities"
subprocess.run([demo, "--store", str(store), "--days", "7", "--paths", "64", *OFFICIAL], check=True, stdout=subprocess.DEVNULL)
with contextlib.redirect_stdout(io.StringIO()):
    xva_db.load(store, tmp / "c.db")  # confere explain, hedges e fluxos
sc = xva_db.Store(store)
D = sc.dates
rows = [r for b in sc.parts[D[6]] for r in sc.read("positions", D[6], b)]
goods = {r["netting_set"] for r in rows if r["trade_id"].startswith("K")}
ex = [r for b in sc.parts[D[6]] for r in sc.read("explain", D[6], b)]
names = {r["factor"] for r in ex if r["effect"] == "delta"}
check({"USDBRL", "BRENT", "BRENT curva", "SOJA", "SOJA curva"} <= names and "BRENTBRL" not in names and any(r["effect"] == "fixing" and r["actual"] for r in ex),
      "explain da carteira: dolar, preco em US$ e curva futura em linhas separadas, e o fixing oficial na dele")
m = {(r["kind"], r["factor"]): r["value"] for r in sc.read("market", D[6], xva_db.MARKET) if r["bucket"] == 0}
check(70 < m["spot", "BRENT"] < 90 and ("future", "BRENT curva") in m and 0 < abs(m["fixing", "USDBRL"] / m["spot", "USDBRL"] - 1) < 0.02, "mercado gravado como e cotado: preco em US$, curva futura e a PTAX do dia")
view = xva_dashboards.details(sc, D[6], "CARTEIRA_1")
kinds = {k.split("|")[0] + "|" + k.split("|")[1] for v in view.values() for k in v["sens"]}
check({"spot|BRENT", "future|BRENT curva"} <= kinds and any("Commodity em US$ +20%" in v["stress"] for v in view.values()), "tela da carteira: risco de preco, de curva futura e estresse de commodity")
err = run("--date", D[6], *(x for s in sorted(goods) for x in ("--set", s)), *OFFICIAL)
check(err is None, f"memoria dos {len(goods)} netting sets com commodity: refaz o oficial")
seen, ok, uses = 0, True, set()
for s in goods:
    x = read(tmp / f"memoria_{s}_{D[6]}.xlsx")
    d, f = x["Dados"], x["Fluxos"]
    ok &= any(v == "confere" for v, _ in f.values()) and not any(v == "DIFERENTE" for v, _ in f.values()) and any(v and v.startswith("Commodities em") for v, _ in d.values())
    for k, (v, form) in d.items():
        if form and re.fullmatch(r"F(\d+)\*G\1", form):
            n = form[1:form.index("*")]
            seen += 1
            ok &= abs(float(d["F" + n][0]) * float(d["G" + n][0]) - float(v)) < 1e-6 and d["I" + n][0] == "arquivo oficial"
        if form and form.startswith("SQRT("):
            sc_, sx, r = (float(d[c + k[1:]][0]) for c in "EFG")
            ok &= abs((sc_ ** 2 + sx ** 2 + 2 * r * sc_ * sx) ** 0.5 - float(v)) < 1e-9
        uses |= {v} & {"média", "câmbio final", "PTAX do dia"}
check(ok and seen >= 3 and {"média", "PTAX do dia"} <= uses, f"Excel: fluxos somam o preco de hoje, vol em reais refeita, {seen} fixings = preco em US$ x PTAX")
s = next(r["netting_set"] for r in rows if r["product"].startswith("NDF asiatico"))
err = run("--date", D[6], "--set", s, *GOODS)
check(err and "--fixings" in err, "memoria sem o arquivo de fixings da noite: recusa")
# smile: a vol de cada opcao na planilha, e recusa sem o arquivo da noite
SMILE = [*OFFICIAL, "--smile", str(DATA / "smile_ilustrativo.csv")]
store = tmp / "smile"
subprocess.run([demo, "--store", str(store), "--days", "3", "--paths", "64", *SMILE], check=True, stdout=subprocess.DEVNULL)
with contextlib.redirect_stdout(io.StringIO()):
    xva_db.load(store, tmp / "s.db")  # confere explain, hedges e fluxos
ss = xva_db.Store(store)
D = ss.dates
calls = sorted({r["netting_set"] for b in ss.parts[D[2]] for r in ss.read("positions", D[2], b) if "all" in r["product"]})
err = run("--date", D[2], *(x for s in calls for x in ("--set", s)), *SMILE)
used, good = 0, err is None
for s in calls if good else []:
    x = read(tmp / f"memoria_{s}_{D[2]}.xlsx")
    good &= not any(v == "DIFERENTE" for v, _ in x["Fluxos"].values())
    for k, (v, form) in x["Dados"].items():
        if form and re.fullmatch(r"E(\d+)\*F\1", form):
            used += abs(float(x["Dados"]["F" + k[1:]][0]) - 1) > 1e-6
            good &= abs(float(x["Dados"]["E" + k[1:]][0]) * float(x["Dados"]["F" + k[1:]][0]) - float(v)) < 1e-12
check(good and used >= 3, f"memoria com smile: refaz o oficial e mostra vol no dinheiro x razao = vol usada ({used} opcoes) {err or ''}")
err = run("--date", D[2], "--set", calls[0], *OFFICIAL)
check(err and "--smile" in err, "memoria sem o arquivo de smile da noite: recusa")
short = tmp / "curto.csv"
short.write_text("".join(x for x in open(OFFICIAL[3], encoding="utf-8").readlines() if not x.startswith("2026-01-08,USDBRL")), encoding="utf-8")
r = subprocess.run([demo, "--store", str(tmp / "z"), "--days", "7", "--paths", "2", *GOODS, "--fixings", str(short)], capture_output=True, text=True)
check(r.returncode and "falta USDBRL" in r.stderr, "PTAX de um dia faltando no arquivo: a rodada para e diz qual")

print("\nTUDO OK" if not failures else f"\n{failures} FALHAS")
sys.exit(bool(failures))
