"""Benchmark do motor num comando: tempo, memoria, VAs e conferencia, em tres cenarios. Dados inventados, so biblioteca padrao.

    py tools/benchmark_resumo.py                         a tabela na tela (cerca de 2 minutos)
    py tools/benchmark_resumo.py --saida out/bench.md    grava tambem em Markdown, com acentos, pronta para anexar
    py tools/benchmark_resumo.py --rapido                poucos cenarios: so confere que funciona

Roda o demo_generic_mc com CSA, reuso do colateral, KVA e margem inicial, e le o JSON que ele exporta. O bump e projetado
a partir de uma amostra de fatores: refazer todos levaria horas. Feche outros programas pesados antes de medir.
"""
import argparse
import datetime
import json
import platform
import re
import subprocess
import sys
import tempfile
import unicodedata
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMMON = "--csa threshold --fva-collateral csa --vega --kva 0.10 --margin 10000000 --no-tape --no-mta-study".split()
CASES = (("5 anos, mensal", "--years 5 --bumps 12"),
         ("2 anos, diária", "--years 2 --daily --bumps 8"),
         ("25 anos, mensal, grande", "--years 25 --curves 5 --spots 40 --trades 100 --paths 5000 --bumps 2"))
VAS = (("CVA", "cva", 1), ("− DVA", "dva", -1), ("FVA", "fva", 1), ("ColVA", "colva", 1), ("MVA", "mva", 1),
       ("**Total**", "total", 1), ("KVA (fora do total)", "kva", 1))


def fail(msg):
    raise SystemExit(f"benchmark_resumo: {msg}")


def plain(s):
    return unicodedata.normalize("NFKD", s).encode("ascii", "ignore").decode()


def number(x, digits=0):
    return f"{x:,.{digits}f}".replace(",", " ").replace(".", ",").replace(" ", ".")


def secs(x):
    return f"{number(x / 3600, 1)} h" if x >= 3600 else f"{number(x / 60, 1)} min" if x >= 120 else f"{number(x, 3 if x < 1 else 1)} s"


def run(exe, args, folder):
    out = Path(folder) / "r.json"
    out.unlink(missing_ok=True)
    p = subprocess.run([str(exe), *COMMON, *args, "--export", str(out)], capture_output=True, text=True, encoding="utf-8", errors="replace")
    if p.returncode or not out.exists():
        fail(f"{exe.name} {' '.join(args)} falhou: {(p.stderr or p.stdout)[-400:]}")
    d = json.loads(out.read_text(encoding="utf-8"))
    times, s = d["validation"]["timings"], d["summary"]
    vegas = re.search(r"(\d+) vegas:", p.stdout)
    deltas = re.search(r"Bump: (\d+) deltas", times[-1]["name"])
    if not vegas or not deltas or len(times) != 4:
        fail("a saida do demo_generic_mc mudou de formato")
    if abs(s["cva"] - s["dva"] + s["fva"] + s["colva"] + s["mva"] - s["total"]) > 1e-6 * abs(s["total"]) + 0.01:
        fail("a soma dos VAs nao fecha no total")
    rows = d["validation"]["bumps"]  # diferenca contra o bump, sobre o maior delta da medida na amostra
    top = [max(abs(r["bump"][m]) for r in rows) for m in range(5)]
    worst = max(abs(r["hybrid"][m] - r["bump"][m]) / top[m] for r in rows for m in range(5) if top[m])
    return {"meta": d["meta"], "sum": s, "xva": times[0], "delta": times[1], "vega": times[2], "bump": times[3],
            "deltas": int(deltas[1]), "vegas": int(vegas[1]), "worst": worst, "sample": len(rows)}


def table(head, rows):
    return "\n".join("| " + " | ".join(r) + " |" for r in [head, ["---"] + ["---:"] * (len(head) - 1), *rows])


def report(R, quick):
    names, r0 = [n for n, _ in CASES], R[0]["meta"]
    each = lambda f: [f(r) for r in R]
    times = lambda k: each(lambda r: f"{secs(r[k]['seconds'])} ({number(r[k]['seconds'] / r['xva']['seconds'], 1)}×)")
    grid = [["Cenários", *each(lambda r: number(r["meta"]["n_paths"]))], ["Trades", *each(lambda r: str(r["meta"]["n_trades"]))],
            ["Deltas", *each(lambda r: number(r["deltas"]))], ["Vegas", *each(lambda r: number(r["vegas"]))],
            ["Só os VAs", *each(lambda r: secs(r["xva"]["seconds"]))], ["VAs + todos os deltas", *times("delta")],
            ["VAs + deltas + vegas", *times("vega")], ["Bump de todos os deltas, projetado", *each(lambda r: secs(r["bump"]["seconds"]))],
            ["Ganho nos deltas", *each(lambda r: f"{number(r['bump']['seconds'] / r['delta']['seconds'])}×")],
            ["Pico de RAM, com deltas e vegas", *each(lambda r: f"{number(r['vega']['ram_mb'])} MB")],
            ["Maior diferença contra o bump", *each(lambda r: f"{r['worst']:.0e} ({r['sample']} fatores)")]]
    values = [[n, *each(lambda r: number(sign * r["sum"][k]) + (f" ± {number(r['sum'][k + '_se'])}" if k + "_se" in r["sum"] else ""))]
              for n, k, sign in VAS]
    return "\n".join([
        *(["> **Modo rápido:** poucos cenários, só para conferir que funciona. Não use estes números.", ""] if quick else []),
        f"Medido em {datetime.date.today():%d/%m/%Y}, com {r0['threads']} threads. Processador: {platform.processor() or platform.machine()}.", "",
        "**Tempo e memória**", "", table(["", *names], grid), "", "**Valores, em R$ (± 1 erro padrão)**", "", table(["", *names], values), "",
        "- Carteira e mercado inventados, com CSA (threshold), reuso do colateral e margem inicial. O KVA usa a EPE como exposição.",
        "- Entre parênteses: quantas vezes o tempo de calcular só os VAs. A compilação dos trades está incluída.",
        "- O bump é projetado: poucos fatores medidos, multiplicados pelo número de deltas. O pico de RAM é o do processo inteiro.",
        "- Diferença contra o bump: sobre o maior delta da medida na amostra. Os mesmos cenários nos dois lados."])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    exe = ROOT / "build" / "Release" / "demo_generic_mc.exe"
    p.add_argument("--exe", type=Path, default=exe if exe.exists() else ROOT / "build" / "demo_generic_mc")
    p.add_argument("--saida", type=Path, help="grava a tabela neste arquivo .md")
    p.add_argument("--rapido", action="store_true", help="poucos cenarios, so para conferir")
    a = p.parse_args()
    if not a.exe.is_file():
        fail("falta compilar: cmake --build build --config Release")
    R = []
    with tempfile.TemporaryDirectory() as folder:
        for name, args in CASES:
            print("rodando: " + plain(name), file=sys.stderr, flush=True)
            R.append(run(a.exe, args.split() + (["--paths", "64", "--bumps", "1"] if a.rapido else []), folder))
    text = report(R, a.rapido)
    screen = text.replace("−", "-").replace("×", "x").replace("±", "+/-")
    print(plain(screen))
    if a.saida:
        a.saida.parent.mkdir(parents=True, exist_ok=True)
        a.saida.write_text(text + "\n", encoding="utf-8")
        print(f"gravado: {a.saida}", file=sys.stderr)


if __name__ == "__main__":
    sys.exit(main())
