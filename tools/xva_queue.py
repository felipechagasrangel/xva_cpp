"""Entre o site e a calculadora: a fila dos pedidos e o deposito dos arquivos. As duas pecas sao trocaveis.

O site so conhece tres operacoes: publish(pedido), on_result (chamado com cada resultado) e status. A calculadora
(calculadora.py) pega um pedido, calcula e devolve. Formato das mensagens: docs/arquitetura/fila_de_calculo.md.

    LocalQueue    na memoria do site; as calculadoras chegam por HTTP (SiteClient). So biblioteca padrao
    RabbitQueue   RabbitMQ, com o pacote pika. O deposito e uma pasta que as duas pontas enxergam

Regras das duas: o pedido so sai da fila depois do resultado; se a calculadora some, ele volta; depois de TRIES
tentativas vira erro. Um resultado pode chegar duas vezes, e quem recebe ignora o repetido.

Cada cotacao sao dois pedidos (`part`): main, com VAs, PFE e gregas, e stress, com os cenarios. Os de estresse so saem
quando nao ha nenhum main esperando.

A carteira (carteira_fila.py) usa as mesmas pecas em filas separadas, para o lote nao atrasar as cotacoes. La o pedido se
identifica por `lot` e `part` ("3/8"), e o resultado, que e grande, vai para o deposito.
"""
import hashlib
import json
import os
import re
import secrets
import shutil
import threading
import time
import urllib.error
import urllib.request
from collections import deque
from pathlib import Path

LEASE = 15.0   # segundos sem sinal da calculadora ate o pedido voltar para a fila
BEAT = 4.0     # intervalo do sinal
TRIES = 3
RETRY = 5.0    # segundos ate tentar de novo o RabbitMQ
GAVE_UP = f"o calculo parou {TRIES} vezes sem terminar"


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def named(m):
    """So a identificacao: o que vai num erro no lugar do pedido inteiro."""
    return {k: m[k] for k in (("lot", "part") if "lot" in m else ("date", "quote", "version", "part"))}


def key(m):
    return tuple(named(m).values())


class Depot:
    """Arquivos grandes numa pasta. O nome e o hash do conteudo: nunca muda, e quem baixa confere."""

    def __init__(self, folder):
        self.folder = Path(folder)

    def put(self, path):
        name = digest(path)
        if not (self.folder / name).is_file():
            self.folder.mkdir(parents=True, exist_ok=True)
            part = self.folder / f"{name}.{secrets.token_hex(4)}"  # nunca aparece pela metade
            shutil.copyfile(path, part)
            os.replace(part, self.folder / name)
        return name

    def get(self, name):
        if len(name) != 64 or set(name) - set("0123456789abcdef"):
            raise ValueError("nome de arquivo invalido no deposito")
        return (self.folder / name).read_bytes()

    # ---- o que cada job de carteira entregou. O nome nao depende de quem calculou: um pedido repetido acha o que ja existe ----
    def record(self, job):
        if set(job["lot"]) - set("0123456789abcdef") or not re.fullmatch(r"[0-9]+/[0-9]+", job["part"]):
            raise ValueError("lote ou job invalido")
        return self.folder / "lotes" / job["lot"] / (job["part"].replace("/", "-") + ".json")

    def save(self, result):
        path = self.record(result)
        path.parent.mkdir(parents=True, exist_ok=True)
        part = path.with_name(f"{path.name}.{secrets.token_hex(4)}")
        part.write_text(json.dumps(result, ensure_ascii=False), encoding="utf-8")
        os.replace(part, path)

    def saved(self, job):
        """O resultado de um job que ja terminou bem, ou None."""
        try:
            r = json.loads(self.record(job).read_text(encoding="utf-8"))
        except (FileNotFoundError, ValueError):
            return None
        return r if (self.folder / r["output"]).is_file() else None

    def closed(self, job, now=None):
        """O lote ja foi agrupado? Um pedido dele ainda na fila sobrou de um envio interrompido. `now` muda a resposta."""
        mark = self.record(job).with_name("fechado")
        if now is True:
            mark.parent.mkdir(parents=True, exist_ok=True)
            mark.touch()
        elif now is False:
            mark.unlink(missing_ok=True)
        return mark.exists()

    def forget(self, job):
        """Depois de agrupado: o arquivo e o registro dele nao servem mais."""
        r = self.saved(job)
        if r:
            (self.folder / r["output"]).unlink(missing_ok=True)
        self.record(job).unlink(missing_ok=True)


class LocalQueue:
    def __init__(self, depot, lease=LEASE):
        self.depot, self.lease = depot, lease
        self.on_result = lambda m: None
        self.wake = threading.Condition()
        self.waiting, self.running, self.tries, self.seen = deque(), {}, {}, {}
        threading.Thread(target=self.watch, daemon=True).start()

    # ---- lado do site ----
    def publish(self, job):
        with self.wake:  # recotou: o que ainda esperava da versao anterior nao serve mais
            if "quote" in job:
                self.waiting = deque(j for j in self.waiting if key(j)[:2] != key(job)[:2] or j["version"] >= job["version"])
            self.waiting.append(job)
            self.wake.notify()

    def status(self, k):
        """{ahead: pedidos na frente, ou None se ja esta sendo calculado; calculators: quantas deram sinal ha pouco}"""
        with self.wake:
            ahead = next((i for i, j in enumerate(j for j in self.waiting if j["part"] == k[3]) if key(j) == k), None)
            return {"ahead": ahead, "calculators": sum(time.monotonic() - t < self.lease for t in self.seen.values())}

    def watch(self):
        while True:
            time.sleep(min(1.0, self.lease / 4))
            dead = []
            with self.wake:
                for receipt, (job, _, until) in list(self.running.items()):
                    if time.monotonic() > until:
                        del self.running[receipt]
                        if self.tries[key(job)] >= TRIES:
                            dead.append(self.tries.pop(key(job)) and job)
                        else:
                            self.waiting.appendleft(job)
                            self.wake.notify()
            for job in dead:
                self.on_result({**named(job), "error": GAVE_UP})

    # ---- lado da calculadora ----
    def take(self, engine, name, wait=10.0, alive=lambda: True):
        """(recibo, pedido), ou None se nada chegou em `wait` segundos. `alive`: quem pediu ainda esta la? Sem conferir,
        a espera de uma calculadora que morreu levaria o proximo pedido."""
        end = time.monotonic() + wait
        with self.wake:
            while True:
                if not alive():
                    self.wake.notify()  # o aviso era para outra
                    return None
                self.seen[name] = time.monotonic()
                if self.waiting:
                    job = next((j for j in self.waiting if j["part"] == "main"), self.waiting[0])
                    if job["engine"] != engine:
                        raise ValueError("a calculadora e o site usam versoes diferentes do motor")
                    self.waiting.remove(job)
                    receipt = secrets.token_hex(8)
                    self.tries[key(job)] = self.tries.get(key(job), 0) + 1
                    self.running[receipt] = (job, name, time.monotonic() + self.lease)
                    return receipt, job
                left = end - time.monotonic()
                if left <= 0:
                    return None
                self.wake.wait(min(left, self.lease / 3))

    def give_back(self, receipt):
        """A entrega falhou: volta na hora, sem contar como tentativa."""
        with self.wake:
            job = self.running.pop(receipt, (None,))[0]
            if job:
                self.tries[key(job)] -= 1
                self.waiting.appendleft(job)
                self.wake.notify()

    def beat(self, receipt):
        with self.wake:
            if receipt in self.running:
                job, name, _ = self.running[receipt]
                self.running[receipt] = (job, name, time.monotonic() + self.lease)
                self.seen[name] = time.monotonic()

    def done(self, receipt, result):
        """Aceita tambem o resultado de quem demorou e ja tinha perdido a vez: o site ignora o repetido."""
        self.on_result(result)  # antes de tirar da fila: se gravar falhar, o pedido volta
        with self.wake:
            self.running.pop(receipt, None)
            self.tries.pop(key(result), None)
            self.waiting = deque(j for j in self.waiting if key(j) != key(result))

    def fetch(self, name):
        return self.depot.get(name)


class Rejected(Exception):
    """O site recusou de vez: chave errada ou outra versao do motor. Nao adianta repetir."""


class SiteClient:
    """A LocalQueue vista de outro processo, por HTTP."""

    def __init__(self, url, secret):
        self.url, self.secret = url.rstrip("/") + "/api/calc/", secret

    def call(self, path, body=None):
        r = urllib.request.Request(self.url + path, None if body is None else json.dumps(body).encode(), {"X-Key": self.secret, "Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(r, timeout=40) as f:
                return f.read()
        except urllib.error.HTTPError as e:
            text = e.read().decode("utf-8", "replace")
            if e.code in (403, 409):
                raise Rejected(json.loads(text).get("error", text)) from None
            raise OSError(f"o site respondeu {e.code}") from None

    def take(self, engine, name, wait=10.0):
        r = json.loads(self.call("take", {"engine": engine, "name": name, "wait": wait}))
        return (r["receipt"], r["job"]) if r else None

    def beat(self, receipt):
        self.call("beat", {"receipt": receipt})

    def done(self, receipt, result):
        self.call("done", {"receipt": receipt, "result": result})

    def fetch(self, name):
        return self.call("blob/" + name)


# ---- RabbitMQ -----------------------------------------------------------------------------------------------------
QUOTES, BOOKS = "cotacao", "carteira"  # o comeco do nome de cada fila


def results_queue(kind=QUOTES):
    return f"{kind}.resultados"


def dead_queue(kind=QUOTES):
    return f"{kind}.erros"


def requests_queue(engine, part="main", kind=QUOTES):
    if kind == BOOKS:
        return f"carteira.pedidos.{engine}"
    return f"cotacao.{'pedidos' if part == 'main' else 'estresse'}.{engine}"  # a versao no nome: uma calculadora so recebe o que sabe calcular igual


def declare(channel, engine, kind=QUOTES):
    """Filas duraveis (quorum, RabbitMQ 3.8 ou mais novo). Sem permissao para criar, peca-as ja prontas com estes argumentos."""
    for name in (dead_queue(kind), results_queue(kind)):
        channel.queue_declare(name, durable=True, arguments={"x-queue-type": "quorum"})
    for name in dict.fromkeys(requests_queue(engine, part, kind) for part in ("main", "stress")):
        channel.queue_declare(name, durable=True, arguments={
            "x-queue-type": "quorum", "x-delivery-limit": TRIES - 1,  # devolucoes; com a primeira entrega, TRIES tentativas
            "x-dead-letter-exchange": "", "x-dead-letter-routing-key": dead_queue(kind), "x-expires": 7 * 24 * 3600 * 1000})


def send(pika, channel, queue, message):
    """So volta quando o RabbitMQ confirma que guardou."""
    channel.basic_publish("", queue, json.dumps(message, ensure_ascii=False).encode("utf-8"), mandatory=True, properties=pika.BasicProperties(
        delivery_mode=2, content_type="application/json", message_id="/".join(map(str, key(message)))))


class RabbitQueue:
    """O lado do site. A conexao de escuta tem a sua propria thread, porque a do pika nao pode ser dividida."""

    def __init__(self, url, depot, engine, kind=QUOTES):
        import pika
        self.pika, self.params, self.depot, self.engine, self.kind = pika, pika.URLParameters(url), depot, engine, kind
        self.listening = threading.Event()
        self.on_result, self.calculators = lambda m: None, None
        c = pika.BlockingConnection(self.params)  # falha aqui, na partida, e nao no primeiro pedido
        declare(c.channel(), engine, kind)
        c.close()

    def start(self):
        threading.Thread(target=self.listen, daemon=True).start()

    def publish(self, job):
        c = self.pika.BlockingConnection(self.params)  # uma por pedido: cotacoes sao poucas, e conexao parada cai
        try:
            ch = c.channel()
            ch.confirm_delivery()
            send(self.pika, ch, requests_queue(self.engine, job["part"], self.kind), job)
        finally:
            c.close()

    def status(self, k):
        return {"ahead": None, "calculators": self.calculators}

    def listen(self):
        while True:
            try:
                c = self.pika.BlockingConnection(self.params)
                ch = c.channel()
                ch.basic_qos(prefetch_count=20)
                for name in (results_queue(self.kind), dead_queue(self.kind)):
                    ch.basic_consume(name, self.received, exclusive=self.kind == BOOKS)  # dois lotes dividiriam os resultados, e cada um perderia a metade
                self.listening.set()
                look = c.channel()
                while True:
                    self.calculators = look.queue_declare(requests_queue(self.engine, kind=self.kind), passive=True).method.consumer_count
                    c.process_data_events(time_limit=5)
            except Exception as e:  # noqa: BLE001 - a rede cai; tenta de novo ate voltar
                self.calculators = None
                print(f"RabbitMQ: {type(e).__name__}. Nova tentativa em {RETRY:g} s", flush=True)
                time.sleep(RETRY)

    def received(self, ch, method, props, body):
        try:
            m = json.loads(body)
            if not m.keys() & {"result", "output", "error"}:  # um pedido na fila de erros
                m = {**named(m), "error": GAVE_UP}
            key(m)
        except (ValueError, KeyError, TypeError):
            print("RabbitMQ: mensagem fora do formato, descartada", flush=True)
        else:
            self.on_result(m)  # se gravar falhar, a conexao cai sem confirmar, e a mensagem volta
        ch.basic_ack(method.delivery_tag)
