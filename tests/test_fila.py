"""A calculadora fora do site: outro processo, quedas no meio do calculo, resultado repetido e RabbitMQ simulado.

    py tests/test_fila.py build/Release/demo_quote.exe pasta_temporaria

O RabbitMQ daqui e um pika de mentira, na memoria: confere a ordem das chamadas (guardar, depois confirmar), a devolucao e
a fila de erros. NAO substitui um teste contra um servidor de verdade.
"""
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import types
from collections import deque
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import calculadora  # noqa: E402
import xva_http  # noqa: E402
import xva_queue as xf  # noqa: E402
import xva_quotes as xq  # noqa: E402

exe = sys.argv[1]
Path(sys.argv[2]).mkdir(parents=True, exist_ok=True)
tmp = Path(tempfile.mkdtemp(dir=sys.argv[2]))
fails = 0


def check(ok, what):
    global fails
    fails += not ok
    print(f"[{' OK  ' if ok else 'FALHOU'}] {what}", flush=True)


def until(f, limit=60):
    end = time.monotonic() + limit
    while not (r := f()) and time.monotonic() < end:
        time.sleep(0.05)
    return r


SMILE = ROOT / "data" / "smile_ilustrativo.csv"  # um arquivo de entrada, para passar pelo deposito
FILES = {"smile": SMILE, "commodities": ROOT / "data" / "commodities_ilustrativo.csv"}
ASK = {"user": "Vendas", "set": None, "rating": "AAA", "csa": "none", "trades": [{"product": "call_usd", "side": 1, "notional": 1e7, "maturity_days": 504, "level": None}]}


def status(d, q):
    """pricing ate chegarem os dois resultados: o preco e o estresse."""
    s = d.state(q)
    return "pricing" if s["stress"] == "waiting" else s["status"]


count = lambda d, q, k: sum(e["type"] == k for e in d.quotes[q])  # noqa: E731


def numbers(d, q):
    r = d.result(q, d.state(q)["version"])
    return {k: v for k, v in r.items() if k not in ("seconds", "timing")}


# ---- o mesmo pedido, calculado dentro do site: a referencia ----
inside = xq.Desk(exe, tmp / "dentro", 3, 400, None, **FILES)
q0 = inside.submit(ASK)["id"]
until(lambda: status(inside, q0) != "pricing")

# ---- preco e estresse separados = o calculo inteiro de uma vez ----
def whole(d, q):
    s, folder, r = d.state(q), (d.dir / q).resolve(), d.state(q)["request"]
    out = tmp / f"inteiro_{q}.json"
    d.calc(["--request", str(folder / "request.csv"), "--out", str(out), *(["--set", r["set"]] if r["set"] else ["--new-rating", r["rating"], "--csa", r["csa"]])])
    return {k: v for k, v in json.loads(out.read_text(encoding="utf-8")).items() if k not in ("seconds", "timing")}


mixed = xq.Desk(exe, tmp / "misto", 3, 400, None, cds=ROOT / "data" / "cds_ilustrativo.csv")
NDF = {"product": "ndf_usd", "side": 1, "notional": 1e7, "maturity_days": 252, "level": None}
cases = {"carteira existente": {"set": mixed.universe["sets"][0]["id"], "trades": [NDF]},
         "CDS": {"trades": [{"product": "cds", "side": 1, "notional": 1e7, "maturity_days": 756, "level": None, "pair": next(iter(mixed.credits)), "joint": 0.1}]},
         "extinguisher de um terceiro": {"trades": [{**NDF, "extinguisher": {"reference": "BBB", "joint": 0.2, "recovery": 0.0, "fx_jump": 0.1}}]}}
asked = {k: mixed.submit({**ASK, **c})["id"] for k, c in cases.items()}
for k, q in asked.items():
    until(lambda: status(mixed, q) != "pricing")
    check(status(mixed, q) == "pending" and len(numbers(mixed, q)["scenarios"]) >= 8 and numbers(mixed, q) == whole(mixed, q), f"preco + estresse = calculo inteiro, digito a digito: {k}")

# ---- nucleos livres para o resto do PC ----
q = asked["carteira existente"]
cores = os.cpu_count()
seen = {}
for spare in ("0", "2", "9999"):
    os.environ[calculadora.SPARE] = spare
    whole(mixed, q)
    seen[spare] = json.loads((tmp / f"inteiro_{q}.json").read_text(encoding="utf-8"))
    t = seen[spare].pop("timing")["threads"]
    seen[spare].pop("seconds")
    check(t == max(1, cores - int(spare)), f"{spare} nucleos livres de {cores}: o motor usa {t}")
check(seen["0"] == seen["2"] == seen["9999"], "o numero de threads nao muda o resultado")
os.environ[calculadora.SPARE] = "dois"
try:
    whole(mixed, q)
    check(False, "nucleos livres mal escrito: recusado")
except RuntimeError as e:
    check(calculadora.SPARE in str(e), "nucleos livres mal escrito: recusado, e diz qual variavel")
del os.environ[calculadora.SPARE]

# ---- calculadora em outro processo, por HTTP ----
KEY = "chave-de-teste"
desk = xq.Desk(exe, tmp / "fora", 3, 400, None, **FILES, calculators=0)
desk.queue.lease = 6.0
server = xva_http.serve(0, xq.handler(desk, {"sales": "s", "trader": "t", "calc": KEY}))
threading.Thread(target=server.serve_forever, daemon=True).start()
url = f"http://127.0.0.1:{server.server_port}"
q = desk.submit(ASK)["id"]
time.sleep(1.0)
b = desk.sales_view(q)
check(b["status"] == "pricing" and b["queue"] == {"ahead": 0, "calculators": 0}, "sem calculadora ligada, o pedido espera na fila, e a tela sabe disso")
crew = calculadora.Crew(1, exe, ["--url", url, "--orfa", "5"], {"XVA_CALC_KEY": KEY})
until(lambda: status(desk, q) != "pricing")
t = desk.trader_view(q)["timing"]
check(status(desk, q) == "pending" and numbers(desk, q) == numbers(inside, q0), "outro processo da o mesmo resultado, digito a digito")
check(t["by"] == "calculadora-1" and t["wait"] > 0.9 and "by" not in desk.sales_view(q)["timing"], f"a espera na fila aparece ({t['wait']:.2f} s), e so o trader ve quem calculou")
check(desk.queue.fetch(desk.blobs["smile"]["blob"]) == SMILE.read_bytes(), "o arquivo grande foi para o deposito, e a mensagem so o aponta")

# ---- a maquina cai no meio ----
# O site segura a primeira entrega: a calculadora fica parada com o pedido na mao, por mais rapido que seja o calculo
held, release = threading.Event(), threading.Event()
deliver = desk.queue.done
desk.queue.done = lambda *_: (held.set(), release.wait(60)) and None
q = desk.submit(ASK)["id"]
got = until(held.is_set)
old = crew.procs[0]
check(got and status(desk, q) == "pricing" and desk.queue.running and old.poll() is None, "a calculadora esta com o pedido, e nada foi entregue")
old.kill()
old.wait(10)
desk.queue.done = deliver  # o que ela tinha na mao se perde com ela
release.set()
until(lambda: status(desk, q) != "pricing", 90)
check(status(desk, q) == "pending" and count(desk, q, "priced") == count(desk, q, "stressed") == 1 and crew.procs[0].pid != old.pid, "a calculadora morreu no meio: outra entrou, e o pedido foi refeito uma vez")

# ---- repetido e atrasado ----
again = {"date": desk.universe["date"], "quote": q, "version": 1, "part": "main", "result": {"falso": 1}, "took": 1.0}
before = numbers(desk, q)
desk.queue.done("recibo-velho", again)
desk.queue.done("recibo-velho", {**again, "part": "stress"})
check(numbers(desk, q) == before and count(desk, q, "priced") == count(desk, q, "stressed") == 1, "resultado repetido e ignorado, do preco e do estresse")
desk.queue.done("x", {**again, "quote": "../Q0001"})
desk.queue.done("x", {**again, "date": "2020-01-01"})
check(count(desk, q, "priced") == 1, "resultado de cotacao desconhecida ou de outro dia e ignorado")
crew.close()
check(until(lambda: crew.procs[0].poll() is not None, 10), "fechar o site desliga as suas calculadoras")

q = desk.submit(ASK)["id"]
time.sleep(1.0)
check(not desk.queue.running and len(desk.queue.waiting) == 2, "a espera de uma calculadora que ja morreu nao leva o proximo pedido")
desk.queue.waiting.clear()

# ---- quem pode entrar ----
def outcome(f):
    try:
        f()
        return "aceito"
    except Exception as e:  # noqa: BLE001
        return type(e).__name__


check({outcome(lambda: xf.SiteClient(url, "errada").take(desk.engine, "x", 0)) for _ in range(200)} == {"Rejected"}, "chave errada nao pega pedido, e a recusa sempre chega")
check(outcome(lambda: xf.SiteClient(url, "s").take(desk.engine, "x", 0)) == "Rejected", "a chave do Sales tambem nao")
run = subprocess.run([sys.executable, str(ROOT / "tools" / "calculadora.py"), "--exe", exe, "--url", url], env={**os.environ, "XVA_CALC_KEY": "errada"}, capture_output=True, text=True, timeout=30)
check(run.returncode == 1 and "recusou" in run.stderr and "errada" not in run.stderr, "a calculadora com a chave errada para e diz por que, sem mostrar a chave")
client = xf.SiteClient(url, KEY)
check(outcome(lambda: client.fetch("..%2F..%2Funiverse.json")) == outcome(lambda: client.fetch("0" * 64)) == "OSError", "o deposito so entrega os arquivos dos pedidos")
q = desk.submit(ASK)["id"]
check(outcome(lambda: client.take("outro-motor", "x", 0)) == "Rejected", "outra versao do motor nao pega pedido")

# ---- a cotacao nova passa na frente do estresse ----
q2 = desk.submit(ASK)["id"]
order = [client.take(desk.engine, "x", 0)[1] for _ in range(4)]
check([(j["quote"], j["part"]) for j in order] == [(q, "main"), (q2, "main"), (q, "stress"), (q2, "stress")], "o estresse so sai da fila quando nao ha cotacao esperando")
main = {**xf.named(order[1]), "took": 0.1, "result": {k: v for k, v in json.loads((inside.dir / q0 / "v1.json").read_text(encoding="utf-8")).items()}}
desk.queue.done("x", main)
t, seen = desk.trader_view(q2), desk.sales_view(q2)
check(t["status"] == seen["status"] == "pending" and t["stress"] == {"state": "waiting"} and "scenarios" not in t["result"] and seen["cva"] == main["result"]["incremental"][0] and "stress" not in seen, "o preco sai sem esperar o estresse, e o Sales nem sabe dele")
check(desk.approve(q2, {"user": "Trader", "version": 1, "basis": "mean", "valid_minutes": 5})["fva"] == main["result"]["fva"]["mean"], "da para aprovar antes de o estresse chegar")
late = xq.Desk(exe, tmp / "fora", 3, 400, None, **FILES, calculators=1)
until(lambda: status(late, q2) != "pricing")
check(late.state(q2)["stress"] == "done" and late.state(q2)["status"] == "approved" and numbers(late, q2) == numbers(inside, q0), "site reiniciado: o estresse que faltava e calculado, e a aprovacao continua")
desk.queue.running.clear()
desk.queue.waiting.clear()
q = desk.submit(ASK)["id"]
desk.queue.done("x", {**main, "quote": q})
moved = xq.Desk(exe, tmp / "fora", 3, 600, None, **FILES, calculators=0)
check(moved.state(q)["stress"] == "error" and "mudou" in moved.trader_view(q)["stress"]["error"] and not any(j["quote"] == q for j in moved.queue.waiting), "reiniciado com outras premissas: nao mistura cenarios de um calculo com o preco de outro")
desk.queue.waiting.clear()

# ---- desiste depois de tres quedas ----
desk.queue.lease = 0.4
q = desk.submit(ASK)["id"]
for _ in range(xf.TRIES):
    got = until(lambda: client.take(desk.engine, "fantasma", 0), 10)
    until(lambda: not desk.queue.running, 10)
until(lambda: desk.state(q)["status"] != "pricing", 10)
check(got and desk.state(q)["error"] == xf.GAVE_UP and got[1]["part"] == "main" and len(desk.queue.waiting) <= 1, "tres quedas no mesmo pedido: vira erro, e a fila segue")

# ---- o que a calculadora recusa ----
calc = calculadora.Calculator(exe, "teste", tmp / "calc")
job = {"date": "d", "quote": "Q", "version": 1, "part": "main", "engine": calc.engine, "files": {}, "options": {"out": "C:/x"}, "request": ""}
check("opcao" in calc.run(job, None)["error"], "opcao fora da lista e recusada: a mensagem nao escolhe onde gravar")
blob = desk.blobs["smile"]
check(outcome(lambda: calc.file(blob, lambda _: b"outro conteudo")) == "OSError", "arquivo trocado no deposito e recusado pelo hash")
check(calc.file({**blob, "name": "../../fora.csv"}, desk.queue.fetch).parent.name == blob["blob"], "nome com pasta nao sai do lugar")
server.shutdown()


# ---- RabbitMQ de mentira --------------------------------------------------------------------------------------------
class Lost(Exception):
    pass


class Broker:
    def __init__(self):
        self.queues, self.log, self.cut, self.tag, self.lock = {}, [], 0, 0, threading.RLock()


broker = Broker()


class Channel:
    def __init__(self, con):
        self.con, self.unacked, self.consumers = con, {}, []

    def queue_declare(self, name, passive=False, durable=False, arguments=None):
        with broker.lock:
            if not passive:
                assert durable and arguments["x-queue-type"] == "quorum"
                broker.queues.setdefault(name, (deque(), arguments))
            n = len(broker.queues[name][0])
        return types.SimpleNamespace(method=types.SimpleNamespace(consumer_count=1, message_count=n))

    def confirm_delivery(self):
        self.confirm = True

    def basic_qos(self, prefetch_count):
        self.qos = prefetch_count

    def basic_publish(self, exchange, routing, body, properties, mandatory):
        assert exchange == "" and self.confirm and mandatory and properties["delivery_mode"] == 2
        with broker.lock:
            broker.queues[routing][0].append((body, 0))
            broker.log.append(("guardou", routing))
            if routing == xf.RESULTS and broker.cut:  # a conexao cai depois de guardar o resultado e antes da confirmacao
                broker.cut -= 1
                self.con.close()
                raise Lost()

    def pop(self, name):
        with broker.lock:
            q = broker.queues[name][0]
            if not q or len(self.unacked) >= self.qos:
                return None
            broker.tag += 1
            self.unacked[broker.tag] = (name, *q.popleft())
            return types.SimpleNamespace(delivery_tag=broker.tag), {}, self.unacked[broker.tag][1]

    def basic_get(self, name):
        keep, self.qos = self.qos, 10**9  # o limite de entregas nao vale para a busca
        m, self.qos = self.pop(name), keep
        return m or (None, None, None)

    def cancel(self):
        pass  # aqui, consume so entrega quando pedem: nada fica preso

    def back(self, tag):
        name, body, n = self.unacked.pop(tag)
        q, args = broker.queues[name]
        if "x-delivery-limit" in args and n + 1 > args["x-delivery-limit"]:
            broker.queues[args["x-dead-letter-routing-key"]][0].append((body, 0))
        else:
            q.appendleft((body, n + 1))

    def basic_ack(self, tag):
        with broker.lock:
            broker.log.append(("confirmou", self.unacked.pop(tag)[0]))

    def basic_nack(self, tag, requeue):
        with broker.lock:
            self.back(tag)

    def basic_consume(self, name, f):
        self.consumers.append((name, f))

    def consume(self, name, inactivity_timeout):
        while True:
            m = self.pop(name)
            if not m:
                time.sleep(0.05)
            yield m or (None, None, None)


class Connection:
    def __init__(self, params):
        self.channels = []

    def channel(self):
        self.channels.append(Channel(self))
        return self.channels[-1]

    def process_data_events(self, time_limit):
        for c in self.channels:
            for name, f in c.consumers:
                while m := c.pop(name):
                    f(c, *m)
        time.sleep(min(time_limit, 0.02))

    def close(self):
        with broker.lock:
            for c in self.channels:
                for tag in list(c.unacked):
                    c.back(tag)


sys.modules["pika"] = types.SimpleNamespace(BlockingConnection=Connection, URLParameters=lambda u: u, BasicProperties=lambda **k: k, exceptions=types.SimpleNamespace(AMQPError=Lost))
xf.RETRY = 0.1
box = xf.Depot(tmp / "deposito")
rq = xq.Desk(exe, tmp / "rabbit", 3, 400, None, **FILES, calculators=0, connect=lambda _, engine: xf.RabbitQueue("amqp://inventado", box, engine))
rq.queue.start()
over = threading.Event()
worker = calculadora.Calculator(exe, "rabbit-1", tmp / "calc2")
threading.Thread(target=calculadora.rabbit, args=("amqp://inventado", box, worker, over.is_set), daemon=True).start()
q = rq.submit(ASK)["id"]
until(lambda: status(rq, q) != "pricing")
first, second = (xf.requests_queue(rq.engine, x) for x in ("main", "stress"))
until(lambda: ("confirmou", second) in broker.log, 5)
check(status(rq, q) == "pending" and numbers(rq, q) == numbers(inside, q0), "RabbitMQ simulado: o mesmo resultado, digito a digito")
back = [x for x in broker.log if x != ("confirmou", xf.RESULTS)]
stored = confirmed = 0
fair = True
for what, where in back:  # as duas publicacoes e a calculadora correm juntas: a ordem entre elas varia, a regra nao
    stored += (what, where) == ("guardou", xf.RESULTS)
    confirmed += what == "confirmou"
    fair = fair and confirmed <= stored <= confirmed + 1
check(fair and stored == confirmed == 2, "cada pedido so e confirmado depois de o seu resultado estar guardado")
check([b for a, b in back if a == "confirmou"] == [first, second], "RabbitMQ simulado: o preco sai antes do estresse, mesmo com os dois chegando juntos")
broker.cut, broker.log = 1, []
q = rq.submit(ASK)["id"]
until(lambda: status(rq, q) != "pricing")
until(lambda: not any(broker.queues[x][0] for x in (first, second, xf.RESULTS)) and ("confirmou", second) in broker.log, 20)
time.sleep(1.0)
check(status(rq, q) == "pending" and count(rq, q, "priced") == count(rq, q, "stressed") == 1 and broker.log.count(("guardou", xf.RESULTS)) == 3, "a conexao caiu antes da confirmacao: calculou de novo, e o site ignorou o repetido")
gone = next(iter(box.folder.iterdir()))
gone.rename(gone.with_suffix(".sumiu"))
worker.work = tmp / "calc3"  # sem o arquivo guardado de antes
worker.work.mkdir()
q = rq.submit(ASK)["id"]
until(lambda: rq.state(q)["status"] != "pricing", 30)
check(rq.state(q)["error"] == xf.GAVE_UP, "arquivo que nunca chega: tres tentativas, fila de erros, e a cotacao mostra o erro")
over.set()
bad = lambda *_: (_ for _ in ()).throw(ConnectionError())  # noqa: E731
rq.queue.publish = bad
q = rq.submit(ASK)["id"]
check(status(rq, q) == "error" and "fila" in rq.state(q)["error"], "fila fora do ar: a cotacao mostra o erro em vez de calcular para sempre")

print(f"{fails} FALHA(S)" if fails else "Tudo certo")
sys.exit(bool(fails))
