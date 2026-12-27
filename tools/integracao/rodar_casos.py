"""Roda muitas pastas de carteira: confere, calcula, compara com a referencia e resume num CSV.

  py tools/integracao/rodar_casos.py trabalho/casos out/lote [--so-mtm] [--exe build/Release] [-- opcoes do comparar_referencia]

Cada subpasta com rodada.csv e um caso. Um caso ruim nao para os outros.
situacao: erro_na_pasta | sem_referencia | fora | ok. A tela inteira de cada caso fica em saida.txt, na pasta de saida dele.
Sai com 0 so se todos os casos estao ok.
"""
import csv
import os
import subprocess
import sys


def run(cmd, log):
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    log.write("$ " + " ".join(cmd) + "\n" + p.stdout + p.stderr + "\n")
    return p.returncode, p.stdout


def main(argv):
    extra = []
    if "--" in argv:
        k = argv.index("--")
        argv, extra = argv[:k], argv[k + 1:]
    exe, only_mtm, at = "build/Release", False, []
    it = iter(argv)
    for a in it:
        if a == "--exe":
            exe = next(it, None) or sys.exit("falta o valor de --exe")
        elif a == "--so-mtm":
            only_mtm = True
        elif a.startswith("-"):
            sys.exit(f"opcao desconhecida: {a}")
        else:
            at.append(a)
    if len(at) != 2:
        sys.exit(__doc__)
    src, dest = at
    program = lambda n: os.path.join(os.path.abspath(exe), n + (".exe" if os.name == "nt" else ""))
    cases = sorted(d for d in os.listdir(src) if os.path.exists(os.path.join(src, d, "rodada.csv")))
    if not cases:
        sys.exit(f"nenhuma subpasta de {src} tem rodada.csv")
    summary = []
    for name in cases:
        folder, out = os.path.join(src, name), os.path.join(dest, name)
        os.makedirs(out, exist_ok=True)
        r = dict(caso=name, situacao="erro_na_pasta", erros=0, avisos=0, ok=0, fora=0, falta_aqui=0, sem_referencia=0, primeiro_erro="")
        with open(os.path.join(out, "saida.txt"), "w", encoding="utf-8") as log:
            code, text = run([program("calcular_carteira"), folder, "--saida", out] + (["--so-mtm"] if only_mtm else []), log)
            lines = text.splitlines()
            r["erros"], r["avisos"] = sum(x.startswith("ERRO") for x in lines), sum(x.startswith("AVISO") for x in lines)
            r["primeiro_erro"] = next((x for x in lines if x.startswith("ERRO")), "" if code == 0 else "o calculo parou: veja saida.txt")
            if code == 0:
                r["situacao"] = "sem_referencia"
                if os.path.exists(os.path.join(folder, "referencia.csv")):
                    old = os.path.join(out, "diferencas.csv")
                    if os.path.exists(old):
                        os.remove(old)
                    code, text = run([program("comparar_referencia"), out, folder] + extra, log)
                    r["situacao"] = {0: "ok", 1: "fora"}.get(code, "erro_na_pasta")
                    if code not in (0, 1):
                        r["primeiro_erro"] = next((x for x in text.splitlines() if x.startswith("ERRO")), "a comparacao parou: veja saida.txt")
                    else:
                        with open(old, encoding="utf-8", newline="") as f:
                            for x in csv.DictReader(f):
                                r[x["situacao"]] += 1
        summary.append(r)
        print(f"{name:<30} {r['situacao']:<15} ok {r['ok']:>6}  fora {r['fora']:>5}  falta {r['falta_aqui']:>5}  avisos {r['avisos']:>4}  {r['primeiro_erro']}")
    with open(os.path.join(dest, "resumo.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, list(summary[0]))
        w.writeheader(), w.writerows(summary)
    good = sum(r["situacao"] == "ok" for r in summary)
    print(f"\n{good} de {len(summary)} casos ok. Resumo em {dest}/resumo.csv")
    return 0 if good == len(summary) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
