"""Calcula carteiras inteiras pela fila: divide em jobs, espera todos e agrupa. Guia: docs/integracao/distribuir.md.

    py tools/carteira_fila.py enviar data/carteira_exemplo --jobs 3 --saida out/lote           tudo nesta maquina
    py tools/carteira_fila.py enviar BASE CHOQUE1 CHOQUE2 --jobs 8 --saida out/noite           uma subpasta da saida por carteira
    py tools/carteira_fila.py enviar PASTA --jobs 8 --saida SAIDA --fila rabbit --deposito D   outras maquinas calculam
    py tools/carteira_fila.py calcular --fila rabbit --deposito D                              em cada uma delas

Interrompeu? Rode o mesmo comando: so o que falta e calculado. O endereco do RabbitMQ vem de XVA_RABBIT_URL.
Sai com 0 so se todas as carteiras ficaram prontas.
"""
import argparse
import hashlib
import io
import json
import os
import queue
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import zipfile
from pathlib import Path

import calculadora
import xva_queue

ROOT = Path(__file__).resolve().parent.parent
HOME = ROOT / "out" / "carteira_fila"
OPTIONS = ("sensibilidades", "um-por-vez", "caminhos")  # as do calcular_carteira que um pedido pode trazer
LIMIT = 6 * 3600  # segundos: um job travado nao segura a fila para sempre
DONE = "pronta"
FINAL = ("resultado.csv", "perfis.csv", "perfis_carteira.csv", "perfis_diarios.csv", "sensibilidades.csv", "sensibilidades_carteira.csv")


def program(folder, name):
    p = Path(folder) / (name + (".exe" if os.name == "nt" else ""))
    if not p.is_file():
        raise SystemExit(f"programa inexistente: {p}. Compile: cmake --build build --config Release")
    return p


def run(*cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=LIMIT)


def why(r):
    """A linha que explica a falha."""
    lines = (r.stdout + r.stderr).strip().splitlines()
    return next((x for x in lines if x.startswith("ERRO")), lines[-1] if lines else "o programa parou sem dizer por que").removeprefix("erro: ")[:300]


def pack(folder):
    """Um zip que depende so do conteudo: o mesmo resultado da sempre o mesmo arquivo no deposito."""
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as z:
        for p in sorted(x for x in Path(folder).rglob("*") if x.is_file()):
            i = zipfile.ZipInfo(p.relative_to(folder).as_posix(), (1980, 1, 1, 0, 0, 0))
            i.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(i, p.read_bytes())
    return b.getvalue()


class BookCalculator(calculadora.Calculator):
    """Um job: monta a pasta da carteira, calcula os netting sets dele e guarda a saida no deposito."""

    def __init__(self, exe, name, depot, work=HOME / "trabalho"):
        super().__init__(exe, name, work, pin=True)
        self.depot = depot

    def run(self, job, fetch):
        start = time.perf_counter()
        out = {**xva_queue.named(job), "by": self.name}
        if job["engine"] != self.engine:
            return {**out, "error": "quem enviou e quem calcula usam versoes diferentes do calcular_carteira"}
        if set(job["options"]) - set(OPTIONS) or any(not re.fullmatch(r"[\w.-]+\.csv", n) for n in job["files"]):
            return {**out, "error": "o pedido traz uma opcao ou um arquivo que esta calculadora nao conhece"}
        if self.depot.closed(job):
            return {**out, "error": "lote ja agrupado"}
        ready = self.depot.saved(job)
        if ready:  # o pedido voltou para a fila depois de calculado: nao faz de novo
            return ready
        with tempfile.TemporaryDirectory(dir=self.work, prefix="job_", ignore_cleanup_errors=True) as d:
            book, saida = Path(d) / "carteira", Path(d) / "saida"
            book.mkdir()
            for name, blob in job["files"].items():
                shutil.copyfile(self.file({"name": name, "blob": blob}, fetch), book / name)
            args = [x for k, v in job["options"].items() for x in ([f"--{k}"] if v is True else [f"--{k}", str(v)])]
            try:
                r = run(self.exe, book, "--saida", saida, "--por-cenario", "--job", job["part"], *args)
            except subprocess.TimeoutExpired:
                return {**out, "error": f"o job passou de {LIMIT // 3600} horas"}
            if r.returncode not in (0, 1, 2):  # morreu (memoria, por exemplo): outra tentativa pode dar certo
                raise OSError(f"o calculo caiu, codigo {r.returncode}")
            if r.returncode:
                return {**out, "error": why(r)}
            z = Path(d) / "saida.zip"
            z.write_bytes(pack(saida))
            result = {**out, "output": self.depot.put(z), "took": time.perf_counter() - start}
        self.depot.save(result)
        return result


class Lot:
    """Uma carteira: os jobs dela, o que ja chegou e o fechamento."""

    def __init__(self, folder, out, jobs, options, daily, exe, grouper, engine, depot):
        self.folder, self.out, self.daily, self.grouper, self.depot = Path(folder), Path(out).resolve(), daily, grouper, depot
        self.name, self.errors, self.got, self.start = self.folder.name, {}, {}, time.monotonic()
        plan = run(exe, self.folder, "--planejar", jobs, *(["--sensibilidades"] if options.get("sensibilidades") else []), *(["--um-por-vez"] if options.get("um-por-vez") else []))
        if plan.returncode:
            raise ValueError(f"{folder}: {why(plan)}")
        rows = [x.split() for x in plan.stdout.splitlines() if x.startswith("job ")]
        self.parts = {r[1]: r[-1] for r in rows if r[-1] != "(vazio)"}
        files = {p.name: depot.put(p) for p in sorted(self.folder.glob("*.csv")) if not p.name.startswith("referencia")}
        base = {"engine": engine, "options": options, "files": files}
        self.lot = hashlib.sha256(json.dumps([base, sorted(self.parts.items()), jobs], sort_keys=True).encode()).hexdigest()[:16]
        self.jobs = {p: {"lot": self.lot, "part": p, **base} for p in self.parts}

    def note(self, state):
        self.out.mkdir(parents=True, exist_ok=True)
        part = self.out / "lote.json.novo"
        part.write_text(json.dumps({"lote": self.lot, "perfil_diario": self.daily, "situacao": state, "erros": self.errors}, ensure_ascii=False, indent=1), encoding="utf-8")
        os.replace(part, self.out / "lote.json")

    def ready(self):
        try:
            s = json.loads((self.out / "lote.json").read_text(encoding="utf-8"))
        except (FileNotFoundError, ValueError):
            return False
        return s.get("lote") == self.lot and s.get("situacao") == DONE and s.get("perfil_diario") == self.daily and (self.out / "resultado.csv").is_file()

    def begin(self):
        """Tira o resultado antigo: se este lote falhar, ninguem toma o de ontem pelo de hoje."""
        self.depot.closed(next(iter(self.jobs.values())), False)
        self.note("calculando")
        for f in FINAL:
            (self.out / f).unlink(missing_ok=True)

    def receive(self, m):
        """Falso se ja se sabia: um resultado pode chegar duas vezes."""
        p = m["part"]
        if p not in self.jobs or p in self.got or p in self.errors:
            return False
        if "error" in m:
            self.errors[p] = m["error"]
        else:
            self.got[p] = m
        return True

    def over(self):
        return len(self.got) + len(self.errors) == len(self.jobs)

    def close(self):
        """Agrupa. So com todos os jobs: o PFE da carteira nao existe pela metade."""
        try:
            if not self.errors:
                with tempfile.TemporaryDirectory(dir=self.out, prefix="jobs_", ignore_cleanup_errors=True) as d:
                    folders = []
                    for k, (p, m) in enumerate(self.got.items()):
                        data = self.depot.get(m["output"])
                        if hashlib.sha256(data).hexdigest() != m["output"]:
                            self.depot.forget(self.jobs[p])
                            raise ValueError(f"a saida do job {p} esta corrompida no deposito. Rode de novo: so ele sera refeito")
                        folders.append(Path(d) / f"job_{k + 1}")
                        with zipfile.ZipFile(io.BytesIO(data)) as z:
                            z.extractall(folders[-1])
                    r = run(self.grouper, *folders, "--saida", self.out, *(["--perfil-diario"] if self.daily else []))
                    if r.returncode:
                        raise ValueError(why(r))
        except (OSError, ValueError, zipfile.BadZipFile, subprocess.TimeoutExpired) as e:
            self.errors["agrupador"] = str(e)
        self.note("erro" if self.errors else DONE)
        if not self.errors:
            for j in self.jobs.values():
                self.depot.closed(j, True)
                self.depot.forget(j)
        return not self.errors


def send(lots, line, results):
    """Publica o que falta, espera e fecha cada carteira assim que os jobs dela terminam. Devolve quantas ficaram prontas."""
    line.on_result = results.put
    good, waiting = 0, {}
    for x in lots:
        if x.ready():
            print(f"{x.name}: ja estava pronta", flush=True)
            good += 1
            continue
        x.begin()
        waiting[x.lot] = x
    for x in waiting.values():
        todo = []
        for p, j in x.jobs.items():
            old = x.depot.saved(j)
            if old:
                x.receive(old)
            else:
                todo.append(j)
        print(f"{x.name}: {len(x.jobs)} jobs, {len(x.got)} ja calculados", flush=True)
        for j in todo:
            line.publish(j)
    quiet = 0
    while True:
        for x in [x for x in waiting.values() if x.over()]:
            del waiting[x.lot]
            ok = x.close()
            good += ok
            took = time.monotonic() - x.start
            print(f"{x.name}: {'pronta em ' + str(x.out) if ok else 'ERRO'} ({took:.1f} s)", flush=True)
            for p, e in x.errors.items():
                print(f"  {p} [{x.parts.get(p, '')}]: {e}", flush=True)
        if not waiting:
            return good
        try:
            m = results.get(timeout=1)  # com prazo, para o Ctrl+C funcionar no Windows
        except queue.Empty:
            quiet += 1
            if quiet % 60 == 5 and line.status((None,) * 4)["calculators"] == 0:
                print("nenhuma calculadora ligada: os jobs esperam na fila", flush=True)
            continue
        quiet = 0
        x = waiting.get(m.get("lot"))
        if x and x.receive(m):
            what = m.get("error") or f"{m['by']}, {m['took']:.1f} s"
            print(f"{x.name}: {len(x.got) + len(x.errors)}/{len(x.jobs)}  job {m['part']}  {what}", flush=True)


def outputs(folders, out):
    if len(folders) == 1:
        return [(folders[0], Path(out))]
    names = [Path(f).resolve().name for f in folders]
    twice = next((n for n in names if names.count(n) > 1), None)
    if twice:
        raise SystemExit(f"duas pastas com o nome {twice}: as saidas se misturariam")
    return [(f, Path(out) / n) for f, n in zip(folders, names)]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="what", required=True)
    s, c = sub.add_parser("enviar"), sub.add_parser("calcular")
    s.add_argument("pastas", nargs="+")
    s.add_argument("--jobs", type=int, required=True, help="em quantos dividir cada carteira")
    s.add_argument("--saida", required=True)
    s.add_argument("--sensibilidades", action="store_true")
    s.add_argument("--perfil-diario", action="store_true")
    s.add_argument("--um-por-vez", action="store_true")
    s.add_argument("--caminhos", type=int)
    for q in (s, c):
        q.add_argument("--exe", default=ROOT / "build" / "Release" if (ROOT / "build" / "Release").is_dir() else ROOT / "build", help="pasta dos programas")
        q.add_argument("--fila", choices=("local", "rabbit"), default="local")
        q.add_argument("--deposito", help="pasta que todas as maquinas enxergam. Obrigatoria com rabbit")
        calculadora.spare_cores(q)
    c.add_argument("--nome", default=f"{socket.gethostname()}-{os.getpid()}")
    a = p.parse_args()
    calculadora.keep_free(a)
    remote = a.fila == "rabbit"
    if a.what == "calcular" and not remote:
        raise SystemExit("calcular e para outras maquinas: use --fila rabbit. Sem ela, enviar ja calcula aqui")
    if remote and not (a.deposito and os.environ.get("XVA_RABBIT_URL")):
        raise SystemExit("com --fila rabbit, informe --deposito e a variavel de ambiente XVA_RABBIT_URL")
    url, depot = os.environ.get("XVA_RABBIT_URL"), xva_queue.Depot(a.deposito or HOME / "deposito")
    calc = BookCalculator(program(a.exe, "calcular_carteira"), getattr(a, "nome", "esta maquina"), depot)
    try:
        if a.what == "calcular":
            return calculadora.rabbit(url, depot, calc, kind=xva_queue.BOOKS)
        if a.jobs < 1:
            raise SystemExit("--jobs: a partir de 1")
        options = {k: v for k, v in (("sensibilidades", a.sensibilidades), ("um-por-vez", a.um_por_vez), ("caminhos", a.caminhos)) if v}
        grouper = program(a.exe, "agrupar_carteira")
        lots = [Lot(f, o, a.jobs, options, a.perfil_diario, calc.exe, grouper, calc.engine, depot) for f, o in outputs(a.pastas, a.saida)]
        if len({x.lot for x in lots}) < len(lots):
            raise SystemExit("duas pastas com exatamente os mesmos arquivos")
        if remote:
            line = xva_queue.RabbitQueue(url, depot, calc.engine, xva_queue.BOOKS)
            results = queue.Queue()
            line.on_result = results.put
            line.start()
            if not line.listening.wait(5):
                print("esperando a vez: outro envio esta usando a fila", flush=True)
                while not line.listening.wait(1):
                    pass
        else:
            line, results = xva_queue.LocalQueue(depot), queue.Queue()
            threading.Thread(target=calculadora.work, args=(line, calc), daemon=True).start()
        return int(send(lots, line, results) < len(lots))
    except ValueError as e:
        raise SystemExit(f"erro: {e}") from None
    except ModuleNotFoundError as e:
        raise SystemExit(f"falta o pacote {e.name}") from None
    except KeyboardInterrupt:
        raise SystemExit("\ninterrompido. O mesmo comando continua de onde parou") from None


if __name__ == "__main__":
    sys.exit(main())
