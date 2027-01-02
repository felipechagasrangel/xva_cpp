"""Um pika na memoria, para os testes da fila: guarda, confirma, devolve e manda para a fila de erros. Nao substitui um
RabbitMQ de verdade. Importar este modulo ja o poe no lugar do pika."""
import sys
import threading
import time
import types
from collections import deque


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
            if routing.endswith(".resultados") and broker.cut:  # a conexao cai depois de guardar o resultado e antes da confirmacao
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

    def basic_consume(self, name, f, exclusive=False):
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
