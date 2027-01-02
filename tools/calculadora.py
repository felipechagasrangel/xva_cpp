"""A calculadora: pega um pedido na fila, roda o motor em C++ e devolve o resultado. Ligue quantas quiser.

    py tools/calculadora.py --url http://127.0.0.1:8760          fila do proprio site (chave em XVA_CALC_KEY)
    py tools/calculadora.py --fila rabbit --deposito PASTA       RabbitMQ (endereco em XVA_RABBIT_URL)

O site liga a sua sozinho (--calculadoras). Cada calculo ja usa todos os nucleos: mais de uma por maquina nao acelera.
A chave e o endereco vem do ambiente, e nao da linha de comando, que outros programas conseguem ler.
"""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import xva_queue

ROOT = Path(__file__).resolve().parent.parent
WORK = ROOT / "out" / "calculadora"
SPARE = "XVA_NUCLEOS_LIVRES"
FILES = ("credit-curves", "market", "market-pfe", "currencies", "commodities", "smile", "cds")
OPTIONS = ("part", "day", "paths", "pfe-fx-drift", "mpor", "pfe-quantile", "set", "new-rating", "csa", "client-fx-jump",
           "rating", "rates-vol", "rates-bp", "fx-pct", "vol-pct", "funding-bp", "default-fx-pct")



def spare_cores(p):
    """A opcao --nucleos-livres. Quem calcula e o motor, que le a variavel de ambiente: vale para tudo o que este processo liga."""
    p.add_argument("--nucleos-livres", type=int, default=os.environ.get(SPARE) or 2, metavar="N",
                   help="processadores logicos que o calculo deixa para o resto do PC. Padrao: 2, ou a variavel XVA_NUCLEOS_LIVRES. Numa maquina so de calculo, 0")


def keep_free(a):
    if a.nucleos_livres < 0:
        raise SystemExit("--nucleos-livres: numero inteiro, 0 ou mais")
    os.environ[SPARE] = str(a.nucleos_livres)


class Calculator:
    def __init__(self, exe, name, work=WORK, pin=False):
        """`pin`: roda uma copia do programa, para uma recompilacao no meio do dia nao trocar o motor."""
        self.exe, self.name, self.work = Path(exe).resolve(), name, Path(work).resolve()
        self.engine = xva_queue.digest(self.exe)[:12]
        self.work.mkdir(parents=True, exist_ok=True)
        if pin:
            copy = self.work / "motor" / self.engine / self.exe.name
            if not copy.is_file() or xva_queue.digest(copy)[:12] != self.engine:
                copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(self.exe, copy)
            self.exe = copy

    def file(self, f, fetch):
        """Baixa uma vez e guarda. O hash no nome garante que e o mesmo arquivo do pedido."""
        path = self.work / "insumos" / f["blob"][:64] / Path(f["name"]).name
        if not path.is_file():
            data = fetch(f["blob"])
            path.parent.mkdir(parents=True, exist_ok=True)
            part = path.with_name(f"{path.name}.{os.getpid()}.{threading.get_ident()}")
            part.write_bytes(data)
            if xva_queue.digest(part) != f["blob"]:
                part.unlink()
                raise OSError(f"o arquivo {path.name} chegou diferente do que o pedido manda")
            os.replace(part, path)
        return path

    def run(self, job, fetch):
        """O resultado, ou o erro do calculo: um erro de conta se repete, entao volta para o site e nao para a fila.
        Falha de infraestrutura (arquivo que nao chega) sai como excecao, e o pedido volta para a fila."""
        start = time.perf_counter()
        out = {**xva_queue.named(job), "by": self.name, "engine": self.engine}
        if job["engine"] != self.engine:
            return {**out, "error": "a calculadora e o site usam versoes diferentes do motor"}
        if set(job["options"]) - set(OPTIONS) or set(job["files"]) - set(FILES):
            return {**out, "error": "o pedido traz uma opcao que esta calculadora nao conhece"}
        args = [x for k, v in job["options"].items() for x in (f"--{k}", str(v))]
        args += [x for k, f in job["files"].items() for x in (f"--{k}", str(self.file(f, fetch)))]
        with tempfile.TemporaryDirectory(dir=self.work, prefix="pedido_", ignore_cleanup_errors=True) as d:
            for name in ("request", "swaps"):
                if job.get(name):
                    p = Path(d) / name
                    p.write_text(job[name], encoding="utf-8", newline="")
                    args += [f"--{name}", str(p)]
            try:
                r = subprocess.run([str(self.exe), *args, "--out", str(Path(d) / "out.json")], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=1800)  # margem diaria e prazo longo: minutos
            except subprocess.TimeoutExpired:
                return {**out, "error": "o calculo passou de 30 minutos"}
            if r.returncode:
                return {**out, "error": (r.stderr or "o calculo falhou").strip().removeprefix("erro: ")[:300]}
            result = json.loads((Path(d) / "out.json").read_text(encoding="utf-8"))
        return {**out, "result": result, "took": time.perf_counter() - start}


def patient(f, *a, tries=6):
    """A rede ou o site podem falhar por instantes. Com o site fora por mais tempo, desiste: ao voltar, ele pede de novo."""
    for k in range(tries):
        try:
            return f(*a)
        except OSError:
            if k + 1 == tries:
                raise
            time.sleep(min(0.25 * 2**k, 4))


def work(client, calc, stop=None, orphan=None):
    """Laco da fila do site. `orphan`: segundos sem o site ate parar (calculadora que o proprio site ligou)."""
    lost = None
    while not (stop and stop.is_set()):
        try:
            got = client.take(calc.engine, calc.name)
            lost = None
        except OSError as e:
            if lost is None:
                lost = time.monotonic()
                print(f"{calc.name}: sem o site ({type(e).__name__}: {e}). Tentando de novo", flush=True)
            if orphan is not None and time.monotonic() - lost > orphan:
                return
            time.sleep(1)
            continue
        if not got:
            continue
        receipt, job = got
        finished = threading.Event()

        def beat():
            while not finished.wait(xva_queue.BEAT):
                try:
                    client.beat(receipt)
                except (OSError, xva_queue.Rejected):
                    pass
        threading.Thread(target=beat, daemon=True).start()
        try:
            patient(client.done, receipt, calc.run(job, client.fetch))
        except Exception as e:  # noqa: BLE001 - sem resposta, o prazo vence e o pedido volta para a fila
            if isinstance(e, xva_queue.Rejected):
                raise
            print(f"{calc.name}: {' '.join(map(str, xva_queue.key(job)))} volta para a fila ({type(e).__name__}: {e})", flush=True)
        finally:
            finished.set()


def rabbit(url, depot, calc, idle=lambda: False, kind=xva_queue.QUOTES):
    """Laco do RabbitMQ. O calculo roda em outra thread para esta manter a conexao viva; so ela fala com o RabbitMQ.
    Os pedidos principais chegam sozinhos; o estresse so e buscado quando nao ha nenhum deles esperando."""
    import pika
    pool = ThreadPoolExecutor(1)
    main, stress = (xva_queue.requests_queue(calc.engine, p, kind) for p in ("main", "stress"))

    def handle(c, ch, method, body):
        f = pool.submit(lambda: calc.run(json.loads(body), depot.get))
        while not f.done():
            c.process_data_events(time_limit=0.05)
        try:
            result = f.result()
        except Exception as e:  # noqa: BLE001 - devolve; depois de TRIES tentativas o RabbitMQ manda para a fila de erros
            print(f"{calc.name}: pedido devolvido ({type(e).__name__}: {e})", flush=True)
            ch.basic_nack(method.delivery_tag, requeue=True)
            c.process_data_events(time_limit=1)
            return
        xva_queue.send(pika, ch, xva_queue.results_queue(kind), result)
        ch.basic_ack(method.delivery_tag)  # so depois de o resultado estar guardado

    while not idle():
        try:
            c = pika.BlockingConnection(pika.URLParameters(url))
            ch = c.channel()
            xva_queue.declare(ch, calc.engine, kind)
            ch.confirm_delivery()
            ch.basic_qos(prefetch_count=1)  # um pedido por vez: o resto fica para as outras
            while not idle():
                spare = None
                for method, _, body in ch.consume(main, inactivity_timeout=0.2):
                    if idle():
                        break
                    if method:
                        handle(c, ch, method, body)
                        continue
                    if stress == main:  # carteira: uma fila so
                        continue
                    spare = ch.basic_get(stress)
                    if spare[0]:
                        break
                ch.cancel()  # sem isto, um pedido principal ficaria preso aqui enquanto o estresse roda
                if spare and spare[0]:
                    # o preco e publicado antes do estresse, mas pode ter chegado entre as duas consultas: confere de novo
                    method, _, body = ch.basic_get(main)
                    if method:
                        handle(c, ch, method, body)
                    handle(c, ch, spare[0], spare[2])
        except pika.exceptions.AMQPError as e:
            print(f"RabbitMQ: {type(e).__name__}. Nova tentativa em {xva_queue.RETRY:g} s", flush=True)
            time.sleep(xva_queue.RETRY)


class Crew:
    """As calculadoras que o site liga na propria maquina. Se uma cai, outra entra no lugar."""

    def __init__(self, n, exe, args, env):
        self.stop, self.procs = threading.Event(), {}
        self.lock = threading.Lock()
        for k in range(n):
            threading.Thread(target=self.keep, args=(k, [sys.executable, str(Path(__file__).resolve()), "--exe", str(exe), "--nome", f"calculadora-{k + 1}", *args], {**os.environ, **env}), daemon=True).start()

    def keep(self, k, cmd, env):
        while not self.stop.is_set():
            with self.lock:
                if self.stop.is_set():
                    return
                p = self.procs[k] = subprocess.Popen(cmd, env=env, stdin=subprocess.DEVNULL)
            p.wait()
            self.stop.wait(2)

    def close(self):
        with self.lock:
            self.stop.set()
            for p in self.procs.values():
                p.terminate()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    exe = ROOT / "build" / "Release" / "demo_quote.exe"
    p.add_argument("--exe", default=exe if exe.exists() else ROOT / "build" / "demo_quote")
    p.add_argument("--nome", default=f"{socket.gethostname()}-{os.getpid()}", help="aparece para o trader em cada cotacao")
    p.add_argument("--fila", choices=("site", "rabbit"), default="site")
    p.add_argument("--url", default="http://127.0.0.1:8760", help="endereco do site, na fila do site")
    p.add_argument("--deposito", help="pasta dos arquivos grandes, vista pelo site e pelas calculadoras (rabbit)")
    p.add_argument("--orfa", type=float, help="para depois destes segundos sem o site")
    spare_cores(p)
    a = p.parse_args()
    keep_free(a)
    name = "XVA_CALC_KEY" if a.fila == "site" else "XVA_RABBIT_URL"
    if not os.environ.get(name):
        raise SystemExit(f"defina a variavel de ambiente {name}")
    if a.fila == "rabbit" and not a.deposito:
        raise SystemExit("informe --deposito")
    if not Path(a.exe).is_file():
        raise SystemExit(f"motor inexistente: {a.exe}. Compile: cmake --build build --config Release")
    try:
        calc = Calculator(a.exe, a.nome, pin=True)
        if a.fila == "rabbit":
            rabbit(os.environ[name], xva_queue.Depot(a.deposito), calc)
        else:
            work(xva_queue.SiteClient(a.url, os.environ[name]), calc, orphan=a.orfa)
    except xva_queue.Rejected as e:
        raise SystemExit(f"{a.nome}: o site recusou: {e}")
    except ModuleNotFoundError as e:
        raise SystemExit(f"falta o pacote {e.name}")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    sys.exit(main())
