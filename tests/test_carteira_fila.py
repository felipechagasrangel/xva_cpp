"""A carteira inteira pela fila: jobs, agrupamento, quedas, repeticao e RabbitMQ simulado (pika_falso.py).

    py tests/test_carteira_fila.py calcular_carteira.exe agrupar_carteira.exe pasta_temporaria
"""
import json
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import calculadora  # noqa: E402
import carteira_fila as cf  # noqa: E402
import xva_queue as xf  # noqa: E402
from pika_falso import broker  # noqa: E402

CALC, GROUP = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
Path(sys.argv[3]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[3])).resolve()
EXAMPLE = ROOT / "data" / "carteira_exemplo"
fails = 0


def check(ok, what, detail=""):
    global fails
    fails += not ok
    print(f"[{' OK  ' if ok else 'FALHOU'}] {what}{'' if ok else '  ' + str(detail)}", flush=True)


def until(f, limit=60):
    end = time.monotonic() + limit
    while not (r := f()) and time.monotonic() < end:
        time.sleep(0.05)
    return r


def book(name, spot=None):
    to = tmp / name
    shutil.copytree(EXAMPLE, to)
    if spot:
        p = to / "ativos.csv"
        rows = p.read_text(encoding="utf-8").split("\n")
        head = next(x for x in rows if x and x[0] != "#").split(",")
        k = next(i for i, x in enumerate(rows) if x.startswith("USDBRL,"))
        c = rows[k].split(",")
        c[head.index("spot")] = str(float(c[head.index("spot")]) * spot)
        rows[k] = ",".join(c)
        p.write_text("\n".join(rows), encoding="utf-8", newline="\n")
    return to


def same(a, b):
    return [n for n in cf.FINAL if (a / n).exists() != (b / n).exists() or (a / n).exists() and (a / n).read_bytes() != (b / n).read_bytes()]


def one(folder, *args):
    """A referencia: a rodada unica, sem fila."""
    out = tmp / f"unica_{folder.name}"
    r = subprocess.run([str(CALC), str(folder), "--saida", str(out), "--caminhos", "400", *args], capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stdout + r.stderr
    return out


class Counted(cf.BookCalculator):
    """Conta os calculos de verdade, e quebra quando mandam."""
    def __init__(self, *a):
        super().__init__(*a)
        self.calls, self.breaks = [], {}

    def run(self, job, fetch):
        self.calls.append(job["part"])
        if self.breaks.get(job["part"], 0) > 0:
            self.breaks[job["part"]] -= 1
            raise OSError("maquina caiu")
        return super().run(job, fetch)


def lot(folder, out, depot, jobs=3, options=None, daily=True):
    return cf.Lot(folder, tmp / out, jobs, options or {"caminhos": 400, "sensibilidades": True}, daily, calc.exe, GROUP, calc.engine, depot)


def local(lots, lease=xf.LEASE):
    """O envio numa maquina so. Devolve quantas carteiras ficaram prontas."""
    line, stop = xf.LocalQueue(calc.depot, lease), threading.Event()
    t = threading.Thread(target=calculadora.work, args=(line, calc, stop), daemon=True)
    t.start()
    good = cf.send(lots, line, queue.Queue())
    stop.set()
    return good


depot = xf.Depot(tmp / "deposito")
calc = Counted(CALC, "maquina-1", depot, tmp / "trabalho")
base, bump = book("base"), book("choque", 1.01)
wants = {b.name: one(b, "--sensibilidades", "--perfil-diario") for b in (base, bump)}

# ---- base e choque no mesmo envio ----
lots = [lot(base, "s/base", depot), lot(bump, "s/choque", depot)]
check(local(lots) == 2, "duas carteiras no mesmo envio: as duas ficam prontas")
check(not same(tmp / "s/base", wants["base"]) and not same(tmp / "s/choque", wants["choque"]), "cada uma com os arquivos da rodada unica, byte a byte", (same(tmp / "s/base", wants["base"]), same(tmp / "s/choque", wants["choque"])))
check((tmp / "s/base/resultado.csv").read_bytes() != (tmp / "s/choque/resultado.csv").read_bytes(), "e o choque muda o resultado")
inputs = {b for x in lots for j in x.jobs.values() for b in j["files"].values()}
left = {p.name for p in depot.folder.iterdir() if p.is_file()}
check(left == inputs and len(inputs) == len(list(base.glob("*.csv"))) - len(list(base.glob("referencia*.csv"))) + 1, "no deposito, o arquivo igual entra uma vez, e a saida dos jobs sai depois de agrupar", (len(left), len(inputs)))

# ---- de novo ----
calc.calls = []
check(local([lot(base, "s/base", depot)]) == 1 and not calc.calls, "o mesmo envio de novo: ja estava pronta, sem calcular nada")
check(lot(base, "s/base", depot, daily=False).ready() is False and lot(base, "s/base", depot, jobs=2).ready() is False, "outra divisao ou outra saida nao conta como pronta")

# ---- queda passageira, e queda que nao passa ----
calc.calls, calc.breaks = [], {"2/3": 1}
x = lot(base, "q/base", depot)
check(local([x], lease=1.0) == 1 and calc.calls.count("2/3") == 2 and not same(tmp / "q/base", wants["base"]), "um job que cai uma vez volta para a fila, e o lote fecha igual", calc.calls)
calc.calls, calc.breaks = [], {"2/3": 99}
shutil.copytree(tmp / "q/base", tmp / "r/base")  # o resultado de um lote anterior
pair = [lot(base, "r/base", depot, jobs=3, options={"caminhos": 400}), lot(bump, "r/choque", depot, jobs=1, options={"caminhos": 400})]
check(local(pair, lease=1.0) == 1 and pair[0].errors == {"2/3": xf.GAVE_UP} and calc.calls.count("2/3") == xf.TRIES, "um job que sempre cai: tres tentativas, e so a carteira dele falha", (pair[0].errors, calc.calls))
check(not any((tmp / "r/base" / n).exists() for n in cf.FINAL) and json.loads((tmp / "r/base/lote.json").read_text(encoding="utf-8"))["situacao"] == "erro", "a carteira que falhou nao deixa resultado, nem o antigo")
calc.calls, calc.breaks = [], {}
check(local([lot(base, "r/base", depot, jobs=3, options={"caminhos": 400})]) == 1 and calc.calls == ["2/3"], "o mesmo envio depois do conserto: so o job que faltou e calculado", calc.calls)

# ---- saida corrompida no deposito ----
x = lot(base, "c/base", depot, jobs=2, options={"caminhos": 200})
for j in x.jobs.values():
    calc.run(j, depot.get)
hurt = depot.folder / depot.saved(x.jobs["1/2"])["output"]
hurt.write_bytes(hurt.read_bytes()[:-100])
check(local([x]) == 0 and "corrompida" in x.errors["agrupador"], "saida corrompida no deposito: recusada", x.errors)
calc.calls = []
check(local([lot(base, "c/base", depot, jobs=2, options={"caminhos": 200})]) == 1 and calc.calls == ["1/2"], "e de novo: so ela e refeita", calc.calls)

# ---- recusas ----
broken = book("quebrada")
p = broken / "ativos.csv"
p.write_text(p.read_text(encoding="utf-8").replace("USDBRL,", "USDBRL,x", 1), encoding="utf-8")
try:
    lot(broken, "e", depot)
    check(False, "pasta com erro: recusada antes da fila")
except ValueError as e:
    check("quebrada" in str(e) and ".csv" in str(e), "pasta com erro: recusada antes da fila, com o arquivo", e)
j = next(iter(lot(base, "e", depot, options={"caminhos": 200}).jobs.values()))
check("versoes diferentes" in calc.run({**j, "engine": "0" * 12}, depot.get)["error"], "outro programa: recusado")
check("nao conhece" in calc.run({**j, "options": {"saida": "C:/"}}, depot.get)["error"] and "nao conhece" in calc.run({**j, "files": {"../x.csv": "0" * 64}}, depot.get)["error"], "opcao ou nome de arquivo estranho: recusado")

# ---- RabbitMQ simulado: a conexao cai depois de o resultado estar guardado ----
xf.RETRY = 0.1
far = xf.Depot(tmp / "deposito2")
calc = Counted(CALC, "rabbit-1", far, tmp / "trabalho2")
line, over = xf.RabbitQueue("amqp://inventado", far, calc.engine, xf.BOOKS), threading.Event()
results = queue.Queue()
line.on_result = results.put
line.start()
check(line.listening.wait(5), "RabbitMQ simulado: quem envia escuta antes de publicar")
real, runs = cf.run, []
cf.run = lambda *c: (runs.append(1) if "--job" in c else None) or real(*c)
broker.cut = 1
threading.Thread(target=calculadora.rabbit, args=("amqp://inventado", far, calc, over.is_set, xf.BOOKS), daemon=True).start()
x = lot(base, "b/base", far)
check(cf.send([x], line, results) == 1 and not same(tmp / "b/base", wants["base"]), "RabbitMQ simulado: os arquivos da rodada unica, byte a byte")
ask = xf.requests_queue(calc.engine, kind=xf.BOOKS)
until(lambda: broker.log.count(("confirmou", ask)) == 3, 10)
check(len(calc.calls) == 4 and len(runs) == 3, "a conexao caiu antes da confirmacao: o pedido voltou, e o resultado guardado foi reusado", (calc.calls, len(runs)))
check(all(n.startswith("carteira.") for n in broker.queues), "as filas da carteira sao separadas das de cotacao", list(broker.queues))
old = next(iter(x.jobs.values()))
line.publish(old)  # sobra de um envio interrompido
until(lambda: len(calc.calls) == 5, 10)
until(lambda: not results.empty(), 10)
check(len(runs) == 3 and results.get(timeout=1)["error"] == "lote ja agrupado", "pedido de um lote ja agrupado: nao calcula")
over.set()
cf.run = real

# ---- o comando ----
r = subprocess.run([sys.executable, "-X", "utf8", str(ROOT / "tools/carteira_fila.py"), "enviar", str(base), str(bump), "--jobs", "20", "--caminhos", "100", "--saida", str(tmp / "cmd"), "--deposito", str(tmp / "dep3"), "--exe", str(CALC.parent)],
                   capture_output=True, text=True, encoding="utf-8", env={**os.environ, "XVA_NUCLEOS_LIVRES": "2"})
check(r.returncode == 0 and "base: 4 jobs" in r.stdout and (tmp / "cmd/choque/resultado.csv").is_file(), "pela linha de comando, com mais jobs que netting sets", r.stdout + r.stderr)
r = subprocess.run([sys.executable, "-X", "utf8", str(ROOT / "tools/carteira_fila.py"), "enviar", str(broken), "--jobs", "2", "--saida", str(tmp / "cmd2"), "--exe", str(CALC.parent)], capture_output=True, text=True, encoding="utf-8")
check(r.returncode == 1 and "quebrada" in r.stderr, "pela linha de comando, pasta com erro: sai com 1", r.stdout + r.stderr)

print(f"{fails} FALHA(S)" if fails else "Tudo certo")
sys.exit(bool(fails))
