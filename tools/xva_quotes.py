"""Cotacao intraday com aprovacao do FVA pelo trader. Servidor local, so biblioteca padrao.

    py tools/xva_quotes.py --open

Imprime tres enderecos, para o Sales, o Trader e o Admin, cada um com a sua chave. O Sales monta
os trades e ve CVA, DVA e ColVA na hora; o FVA, e tudo de que ele poderia ser deduzido, so sai do
servidor depois que o trader aprova. O trader ve a distribuicao do FVA, recota com ajustes e aprova pela
media, por um percentil ou por um valor manual justificado.

PROTOTIPO: escuta so em 127.0.0.1, e a chave no endereco faz o papel do login. Em producao, use o login
corporativo e tire o nome do usuario dele, nao da tela.

O admin, com uma terceira chave, exclui e restaura cotacoes. Excluir so esconde: e mais um evento, e nada e apagado do disco.

Registro: <store>/quotes/date=AAAA-MM-DD/Q0001/ com request.csv, v1.json, v2.json, ... e events.jsonl.
O estado da cotacao e deduzido dos eventos, que so crescem: e a trilha de auditoria.
"""
import argparse
import datetime as dt
import hashlib
import json
import math
import os
import secrets
import select
import socket
import subprocess
import sys
import threading
import time
import webbrowser
from datetime import datetime, timedelta, timezone
from pathlib import Path

import calculadora
import swaps
import vertices
import xva_http
import xva_queue
from calendario import amortization, schedule
from plot_xva import compose

ROOT = Path(__file__).resolve().parent.parent
WEB = Path(__file__).parent / "web"
TENORS = ("1D", "1M", "3M", "6M", "12M")  # SOFR diario e Term SOFR
PRODUCTS = ("pre_cdi", "real_cdi", "usd_cdi", "sofr_cdi", "ndf_usd", "call_eq", "put_eq", "ndf_usd_asian", "call_usd_asian", "put_usd_asian",
            "ndf_usd_asian_float", "call_usd_asian_float", "put_usd_asian_float", "cap_cdi", "floor_cdi", "cap_sofr", "floor_sofr",
            "call_usd", "put_usd", "collar_usd", "call_spread_usd", "put_spread_usd", "digital_call_usd", "digital_put_usd",
            "call_out_usd", "put_out_usd", "call_in_usd", "put_in_usd",
            "lookback_call_usd", "lookback_put_usd", "lookback_call_usd_float", "lookback_put_usd_float",
            "american_call_usd", "american_put_usd")
BARRIERS = ("call_out_usd", "put_out_usd", "call_in_usd", "put_in_usd")
TWO_STRIKES = ("collar_usd", "call_spread_usd", "put_spread_usd")  # level < level2. Collar: level e o da put
PAYMENTS = ("1M", "3M", "6M", "12M", "end")  # cap e floor de CDI: de quanto em quanto tempo paga; end: so no vencimento
# produto: (tenor padrao, os que aceita)
PRODUCT_TENORS = {"sofr_cdi": ("1D", TENORS), **{p: ("6M", PAYMENTS) for p in ("cap_cdi", "floor_cdi")}, **{p: ("3M", TENORS) for p in ("cap_sofr", "floor_sofr")}}
# cmd: strike em R$ (composite); cmdus: em US$; cmdq: quanto. _last: a media e convertida pela PTAX final
COMMODITY = ("ndf_cmd", "ndf_cmdus", "ndf_cmdq", "ndf_cmd_asian", "ndf_cmdus_asian", "ndf_cmdq_asian", "ndf_cmd_asian_last", "ndf_cmdus_asian_last",
             *(f"{o}_{p}" for o in ("call", "put") for p in ("cmd", "cmdus", "cmdq", "cmd_asian", "cmdus_asian", "cmdq_asian", "cmd_asian_last", "cmdus_asian_last")))
CDS = ("cds",)  # pair: a referencia; level: spread; joint: chance de ela quebrar junto com o cliente. +1 compra protecao
IN_CURRENCY = tuple(p for p in PRODUCTS if p == "usd_cdi" or "_usd" in p)  # aceitam outra moeda no lugar do dolar
CSA = {"threshold_cpty": ("threshold do cliente", 1e11), "threshold_own": ("threshold nosso", 1e11), "mta_cpty": ("MTA do cliente", 1e11),
       "mta_own": ("MTA nosso", 1e11), "mpor_days": ("MPOR, em dias uteis", 60)}
MARGIN = {"daily": 1, "weekly": 5, "biweekly": 10, "monthly": 21}  # dias uteis entre chamadas. Pedido gravado sem isto: mensal, como foi calculado
# Premissas do calculo que valem para toda cotacao nova ou recalculada: {campo: (nome, minimo, maximo, inteiro?)}
CONFIG = {"mpor_days": ("MPOR para todos os CSAs, em dias uteis", 0, 60, True), "paths": ("numero de cenarios", 500, 20000, True),
          "pfe_quantile": ("percentil do PFE", 50, 99.9, False)}
OWN_MPOR = 10  # o do CSA de um cliente novo pedido enquanto a configuracao manda no MPOR
ADJUST = {"rates_bp": (-1000, 1000), "fx_pct": (-50, 100), "vol_pct": (-50, 200), "funding_bp": (-500, 500), "default_fx_pct": (-50, 200)}


class Refused(Exception):
    def __init__(self, status, msg):
        super().__init__(msg)
        self.status = status


def now():
    return datetime.now(timezone.utc)


def stamp(t):
    return t.isoformat(timespec="seconds")


def text(v, name, limit, required=False):
    v = "" if v is None else v
    if not isinstance(v, str) or len(v) > limit or any(ord(c) < 32 for c in v):
        raise Refused(400, f"{name}: texto invalido")
    if required and not v.strip():
        raise Refused(400, f"informe {name}")
    return v.strip()


def number(v, name, lo, hi):
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v) or not lo <= v <= hi:
        raise Refused(400, f"{name}: use um numero entre {lo} e {hi}")
    return v


class Desk:
    """Regras do fluxo. Nao sabe nada de HTTP."""

    def __init__(self, exe, store, day, paths, curves, market=None, market_pfe=None, pfe_fx_drift="carry", currencies=None, commodities=None, smile=None, cds=None,
                 connect=None, calculators=1):
        """`connect(deposito, versao do motor)` cria a fila; sem ele, a do proprio site. `calculators`: quantas rodam aqui
        dentro, em threads. As telas passam 0 e usam processos a parte (calculadora.py)."""
        self.exe = Path(exe).resolve()
        self.store = Path(store)
        self.args = ["--day", str(day), "--paths", str(paths)] + (["--credit-curves", str(Path(curves).resolve())] if curves else [])
        self.args += ["--market", str(Path(market).resolve())] if market else []
        self.args += ["--market-pfe", str(Path(market_pfe).resolve())] if market_pfe else []
        self.args += ["--pfe-fx-drift", pfe_fx_drift] if pfe_fx_drift != "carry" else []
        self.args += ["--currencies", str(Path(currencies).resolve())] if currencies else []
        self.args += ["--commodities", str(Path(commodities).resolve())] if commodities else []
        self.args += ["--smile", str(Path(smile).resolve())] if smile else []
        self.args += ["--cds", str(Path(cds).resolve())] if cds else []
        self.files = {k: Path(v).resolve() for k, v in zip(calculadora.FILES, (curves, market, market_pfe, currencies, commodities, smile, cds)) if v}
        self.base = {"day": day, "paths": paths, "pfe-fx-drift": pfe_fx_drift}
        self.lock, self.asked = threading.RLock(), {}
        self.defaults = {"mpor_days": None, "paths": paths, "pfe_quantile": 95, "pfe_fx_drift": pfe_fx_drift}
        self.changes = self.store / "config.jsonl"  # uma linha por mudanca; a ultima e a que vale
        self.settings = [json.loads(x) for x in self.changes.read_text(encoding="utf-8").splitlines()] if self.changes.is_file() else []
        self.store.mkdir(parents=True, exist_ok=True)
        uni = self.store / "universe.json"
        self.calc(["--universe", str(uni.resolve())])
        self.universe = json.loads(uni.read_text(encoding="utf-8"))
        self.universe["credit_file"] = Path(curves).name if curves else ""  # vazio: as curvas por rating sao inventadas
        self.pairs = {p["pair"]: p for p in self.universe["pairs"]}
        self.commodities = {c["pair"]: c for c in self.universe["commodities"]}
        self.credits = {c["name"]: c for c in self.universe["credits"]}
        self.ref = dt.date.fromisoformat(self.universe["date"])
        models = ROOT / "data" / "casos_swaps.json"
        book = json.loads(models.read_text(encoding="utf-8")) if models.is_file() else {"date": None}
        self.universe["models"] = book["models"] if book["date"] == self.universe["date"] else []  # as datas sao absolutas
        self.dir = self.store / "quotes" / f"date={self.universe['date']}"
        self.dir.mkdir(parents=True, exist_ok=True)
        self.quotes, self.past = {}, {}
        for p in sorted(self.dir.glob("Q*")):
            if (p / "events.jsonl").exists():
                self.quotes[p.name] = [json.loads(x) for x in (p / "events.jsonl").read_text(encoding="utf-8").splitlines()]
        self.engine = xva_queue.digest(self.exe)[:12]
        depot = xva_queue.Depot(self.store / "insumos")
        self.queue = connect(depot, self.engine) if connect else xva_queue.LocalQueue(depot)
        self.blobs = {k: {"name": f.name, "blob": self.queue.depot.put(f)} for k, f in self.files.items()}  # antes de qualquer pedido
        self.inputs = hashlib.sha256(json.dumps([self.engine, self.blobs, self.base], sort_keys=True).encode()).hexdigest()[:12]
        self.queue.on_result = self.receive
        for k in range(calculators):
            c = calculadora.Calculator(self.exe, f"interna-{k + 1}", self.store / "calculadora")
            threading.Thread(target=calculadora.work, args=(self.queue, c), daemon=True).start()
        for q, ev in self.quotes.items():  # calculo interrompido por uma parada do servidor
            s = self.state(q)
            if s["status"] == "pricing":
                self.enqueue(q, s["version"])
            elif s["stress"] == "waiting":
                if s["inputs"] == self.inputs:
                    self.enqueue(q, s["version"], ("stress",))
                else:  # cenarios de um mercado ao lado de VAs de outro enganariam o trader
                    self.log(q, "stress_failed", "motor", version=s["version"], error="o mercado ou o motor mudou desde a cotacao. Recote para ve-los")

    def enqueue(self, q, version, parts=("main", "stress")):
        """Publica os pedidos. Tudo o que o calculo usa vai na mensagem, ou e apontado por ela pelo hash. Os cenarios de
        estresse levam mais tempo que todo o resto: vao a parte, e o preco nao espera por eles."""
        s = self.state(q)
        r, folder = s["request"], self.dir / q
        o = {**self.base, **({"set": r["set"]} if r["set"] else {"new-rating": r["rating"], "csa": r["csa"] if isinstance(r["csa"], str) else ",".join([*(repr(float(r["csa"].get(k, 1e18))) for k in (*CSA, "reuse")), str(MARGIN[r["csa"].get("margin", "monthly")])])})}
        c = s["config"]
        o.update({k: x for k, x in (("mpor", c.get("mpor_days")), ("paths", c.get("paths")), ("pfe-fx-drift", c.get("pfe_fx_drift")),
                                    ("pfe-quantile", c["pfe_quantile"] / 100 if c.get("pfe_quantile") else None)) if x is not None})
        if r.get("client_fx_jump"):
            o["client-fx-jump"] = r["client_fx_jump"]
        o.update((k.replace("_", "-"), x) for k, x in s["adjust"].items())
        swap = folder / "swaps.txt"
        job = {"date": self.universe["date"], "quote": q, "version": version, "engine": self.engine, "files": self.blobs,
               "request": (folder / "request.csv").read_text(encoding="utf-8"), "swaps": swap.read_text(encoding="utf-8") if swap.is_file() else None}
        for part in parts:
            self.asked[q, version, part] = time.perf_counter()
            try:
                self.queue.publish({**job, "part": part, "options": {**o, "part": part}})
            except Exception as e:  # noqa: BLE001 - sem fila nao ha calculo: o Sales ve o erro e pode recotar
                print(f"fila: {type(e).__name__}: {e}", flush=True)
                self.receive({**job, "part": part, "error": "a fila de calculo nao respondeu. Tente recotar"})
                break

    def receive(self, m):
        """Um resultado que chegou. Repetido, atrasado ou de cotacao desconhecida: ignora."""
        with self.lock:
            q, v, part = m["quote"], m["version"], m["part"]
            if m["date"] != self.universe["date"] or q not in self.quotes:
                return
            s = self.state(q)
            main = part == "main"
            if s["version"] != v or (s["status"] != "pricing" if main else s["status"] == "error" or s["stress"] in ("done", "error")):
                return
            since, who = self.asked.pop((q, v, part), None), {k: str(m[k])[:80] for k in ("by", "engine") if k in m}
            if "error" in m:
                return self.log(q, "failed" if main else "stress_failed", "motor", version=v, error=str(m["error"])[:300], **who)
            path = self.dir / q / (f"v{v}.json" if main else f"stress{v}.json")
            draft = path.with_suffix(".part")
            draft.write_text(json.dumps(m["result"], ensure_ascii=False), encoding="utf-8")
            os.replace(draft, path)
            took = m["took"]  # relogio da calculadora; a espera e o resto, no relogio do site
            self.log(q, "priced" if main else "stressed", "motor", version=v, **({"inputs": self.inputs} if main else {}), wait=round(max(0.0, time.perf_counter() - since - took), 3) if since else 0.0, took=round(took, 3), **who)

    def calc(self, args):
        r = subprocess.run([str(self.exe), *self.args, *args], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
        if r.returncode:
            raise RuntimeError((r.stderr or "calculo falhou").strip().removeprefix("erro: ")[:300])

    def log(self, q, kind, user, folder=None, **data):
        """`folder`: a pasta de outra data."""
        e = {"at": stamp(now()), "type": kind, "user": user, **data}
        with open((folder or self.dir) / q / "events.jsonl", "a", encoding="utf-8") as f:
            f.write(json.dumps(e, ensure_ascii=False) + "\n")
        if folder in (None, self.dir):
            self.quotes[q].append(e)
        else:
            self.past.pop(folder.name, None)  # le de novo

    def state(self, q):
        return self.fold(self.quotes[q])

    @staticmethod
    def fold(events):
        """Dobra os eventos num estado: pricing, pending, approved, expired, rejected, won, lost ou error."""
        s = {"status": "pricing", "version": 0, "adjust": {}, "approval": None, "error": None, "reason": None, "outcome": None, "stress": None, "inputs": None, "config": {}, "deleted": None}
        for e in events:
            k = e["type"]
            if k in ("submitted", "repriced", "requoted"):
                s["config"] = e.get("config", {})  # sem isto, e de antes da pagina: os padroes do servidor
            if k == "submitted":
                s.update(version=1, request=e["request"], sales=e["user"], at=e["at"])
            elif k in ("repriced", "requoted"):
                s.update(status="pricing", version=e["version"], adjust=e["adjust"], approval=None, reason=None, error=None, stress=None, inputs=None)
            elif k == "priced" and e["version"] == s["version"]:
                s["status"] = "pending"
                if "inputs" in e:  # sem isto, e de antes da separacao: os cenarios estao no proprio resultado
                    s.update(inputs=e["inputs"], stress=s["stress"] or "waiting")
            elif k in ("stressed", "stress_failed") and e["version"] == s["version"]:
                s["stress"] = "done" if k == "stressed" else "error"
            elif k == "failed" and e["version"] == s["version"]:
                s.update(status="error", error=e["error"])
            elif k == "approved":
                s.update(status="approved", approval=e)
            elif k == "rejected":
                s.update(status="rejected", reason=e["reason"])
            elif k in ("won", "lost"):
                s.update(status=k, outcome=e)
            elif k in ("deleted", "restored"):
                s["deleted"] = e if k == "deleted" else None
        if s["status"] == "approved" and now() >= datetime.fromisoformat(s["approval"]["valid_until"]):
            s["status"] = "expired"
        return s

    def result(self, q, version):
        """O resultado principal, com os cenarios de estresse se ja chegaram. Sem eles, nao ha a chave `scenarios`."""
        r, late = json.loads((self.dir / q / f"v{version}.json").read_text(encoding="utf-8")), self.dir / q / f"stress{version}.json"
        if "scenarios" not in r and late.is_file():
            x = json.loads(late.read_text(encoding="utf-8"))
            r["scenarios"], t, u = x["scenarios"], r["timing"], x["timing"]
            if "jumps" in x:  # as cotacoes de antes nao tem
                r["jumps"] = x["jumps"]
            if u["full"] > 0:  # so agora se sabe quanto a simulacao leva sem gregas
                greeks = max(0.0, t["sweep"] - u["full"])
                t.update(va=t["va"] - greeks, greeks=t["greeks"] + greeks, split=True)
            t.update(stress=u["stress"], stress_runs=u["stress_runs"])
        return r

    def elapsed(self, q, version, who=()):
        """Segundos na fila e na calculadora, medidos pelo servidor. None nas cotacoes de antes da medicao."""
        e = next((e for e in self.quotes[q] if e["type"] == "priced" and e["version"] == version), {})
        return {**{k: e[k] for k in ("wait", "took", *who) if k in e}, "n_paths": self.result(q, version)["n_paths"]} if "took" in e else None

    def find(self, q):
        if q not in self.quotes:
            raise Refused(404, "cotacao inexistente")
        s = self.state(q)
        if s["deleted"]:
            raise Refused(404, "cotacao excluida pelo admin")
        return s

    # ---- configuracao -------------------------------------------------------------
    @property
    def config(self):
        return {**self.defaults, **(self.settings[-1]["values"] if self.settings else {})}

    def configure(self, body):
        """Troca as premissas. So as cotacoes pedidas ou recalculadas daqui em diante mudam: cada uma guarda as suas."""
        user, v = text(body.get("user"), "seu nome", 60, True), body.get("values")
        if not isinstance(v, dict) or v.keys() != self.defaults.keys():
            raise Refused(400, "configuracao incompleta")
        for k, (name, lo, hi, whole) in CONFIG.items():
            if v[k] is None and k == "mpor_days":
                continue  # o de cada CSA
            if v[k] != self.defaults[k]:
                number(v[k], name, lo, hi)
            if whole and v[k] != int(v[k]):
                raise Refused(400, f"{name}: use um numero inteiro")
        if v["paths"] % 2:
            raise Refused(400, "numero de cenarios: precisa ser par, porque eles saem em pares opostos")
        if v["pfe_fx_drift"] not in ("carry", "zero"):
            raise Refused(400, "cambio do PFE: carry ou zero")
        v = {**v, "paths": int(v["paths"]), "mpor_days": None if v["mpor_days"] is None else int(v["mpor_days"])}
        with self.lock:
            if v != self.config:
                e = {"at": stamp(now()), "user": user, "values": v}
                with open(self.changes, "a", encoding="utf-8") as f:
                    f.write(json.dumps(e, ensure_ascii=False) + "\n")
                self.settings.append(e)
            return self.config_view()

    def config_view(self):
        with self.lock:
            return {"now": self.config, "defaults": self.defaults, "changes": self.settings[:-21:-1]}

    @staticmethod
    def terms(csa, config):
        """O CSA como foi calculado: com o MPOR da configuracao, se ela manda nele."""
        m = config.get("mpor_days")
        if m is None or not csa or csa == "none":
            return csa
        return {**({"threshold_cpty": 0, "threshold_own": 0, "mta_cpty": 5e5, "mta_own": 5e5, "reuse": True} if csa == "mta" else csa), "mpor_days": m}

    def universe_view(self):
        c = self.config
        return {**self.universe, "config": c, "sets": [{**s, "csa_terms": self.terms(s["csa_terms"], c)} if "csa_terms" in s else s for s in self.universe["sets"]]}

    # ---- acoes ------------------------------------------------------------------
    def submit(self, body):
        user, note = text(body.get("user"), "seu nome", 60, True), text(body.get("note"), "observacao", 300)
        ns, rating, csa = body.get("set"), None, "none"
        if ns:
            if ns not in {s["id"] for s in self.universe["sets"]}:
                raise Refused(400, "netting set inexistente")
        else:
            csa = body.get("csa", "none")
            if isinstance(csa, dict) and "mpor_days" not in csa and self.config["mpor_days"] is not None:  # a tela nem pergunta
                csa = {**csa, "mpor_days": OWN_MPOR}
            rating, csa = body.get("rating"), self.csa(csa)
            if rating not in self.universe["ratings"]:
                raise Refused(400, "cliente novo: escolha o rating")
        jump = number(body.get("client_fx_jump") or 0, "salto do dolar no default do cliente, em %", -50, 200)
        trades = body.get("trades")
        if not isinstance(trades, list) or not 1 <= len(trades) <= 20:
            raise Refused(400, "informe de 1 a 20 trades")
        lines, clean = ["product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx,level2,barrier,monitoring"], []
        legs = []
        for k, t in enumerate(trades, 1):
            ext, tail = self.extinguisher(t.get("extinguisher") if isinstance(t, dict) else None)
            cmd = isinstance(t, dict) and t.get("product") in COMMODITY
            swap_of_credit = isinstance(t, dict) and t.get("product") in CDS
            joint = t.get("joint") if isinstance(t, dict) else None
            if swap_of_credit:
                if ext:
                    raise Refused(400, "CDS: nao combina com extinguisher. A chance de quebrar junto vai no proprio trade")
                joint = number(joint or 0, "chance de a referencia quebrar junto", 0, 1)
                tail = f",{joint!r},,"
            elif joint is not None:
                raise Refused(400, "chance de quebrar junto: no CDS, ou no terceiro do extinguisher")
            pair = self.reference(t.get("pair")) if swap_of_credit else self.commodity(t.get("pair")) if cmd else self.pair(t.get("pair")) if isinstance(t, dict) else None
            if isinstance(t, dict) and t.get("product") == "swap":
                try:
                    c = swaps.clean({**t, "pair": pair}, self.ref, self.universe["max_days"])
                except ValueError as e:
                    raise Refused(400, f"trade {k}: {e}") from None
                legs.append(swaps.text(f"T{k}", c, self.ref, self.pairs[pair or "USDBRL"]["spot"]))
                lines.append(f"swap,1,{c['notional']!r},{c['maturity_days']},,,,{tail},{pair or ''}")
                clean.append({**c, "extinguisher": ext})
                continue
            if not isinstance(t, dict) or t.get("product") not in PRODUCTS + COMMODITY + CDS or t.get("side") not in (1, -1):
                raise Refused(400, "trade com produto ou lado invalido")
            if pair and not cmd and not swap_of_credit and t["product"] not in IN_CURRENCY:
                raise Refused(400, "moeda: so em cambio x CDI, NDF, opcoes de cambio e swap. SOFR so existe em dolar")
            amount = None
            if cmd:  # o contrato e em quantidade; o notional e ela ao preco de hoje, em R$
                if t.get("notional") is not None:
                    raise Refused(400, "commodity: informe a quantidade, e nao o notional")
                amount = number(t.get("quantity"), "quantidade", 1e-6, 1e12)
            elif t.get("quantity") is not None:
                raise Refused(400, "quantidade: so em commodity")
            fixed = t.get("fixed_fx")
            if "_cmdq" in t["product"]:  # o cambio do contrato; sem ele, o dolar de hoje
                fixed = number(self.universe["spot"] if fixed is None else fixed, "cambio fixo", 0.01, 1000)
            elif fixed is not None:
                raise Refused(400, "cambio fixo: so no quanto")
            n, d = number(amount * self.commodities[pair]["spot"] if cmd else t.get("notional"), "notional em R$", 1000, 1e11), number(t.get("maturity_days"), "prazo", 5, 1512)
            if d != int(d):
                raise Refused(400, "prazo em dias uteis inteiros")
            lvl = t.get("level")
            if lvl is not None:
                number(lvl, "taxa ou strike", -0.5, 1e6)
                if swap_of_credit:
                    number(lvl, "spread do CDS", 1e-6, 0.9999)
            k2 = t.get("level2")
            if k2 is not None:
                if t["product"] not in TWO_STRIKES:
                    raise Refused(400, "segundo strike: so em collar e spread")
                number(k2, "segundo strike", 1e-6, 1e6)
            if t["product"] in TWO_STRIKES:
                if t["product"] == "collar_usd" and lvl is None and k2 is None:
                    raise Refused(400, "collar: informe pelo menos um strike. O outro sai com custo zero")
                if t["product"] != "collar_usd" and (lvl is None or k2 is None):
                    raise Refused(400, "spread: informe os dois strikes")
                if lvl is not None and k2 is not None and not lvl < k2:
                    raise Refused(400, "o segundo strike precisa ser maior que o primeiro")
            H, watch = t.get("barrier"), t.get("monitoring")
            if t["product"] in BARRIERS:
                spot, k0 = self.pairs[pair or "USDBRL"]["spot"], lvl
                H, watch, k0 = number(H, "barreira", 1e-6, 1e6), watch or "continuous", spot if lvl is None else lvl
                if watch not in ("continuous", "daily"):
                    raise Refused(400, "observacao da barreira: continuous ou daily")
                if H == spot:
                    raise Refused(400, "a barreira precisa ser diferente do cambio de hoje")
                call = t["product"].startswith("call")
                if "_out_" in t["product"] and (H > spot) == call and (H <= k0 if call else H >= k0):
                    raise Refused(400, "este knock-out nunca paga: para chegar ao strike, o cambio passa pela barreira")
            elif t["product"].startswith("lookback_") and H is None:
                watch = watch or "continuous"
                if watch not in ("continuous", "daily"):
                    raise Refused(400, "observacao da lookback: continuous ou daily")
            elif H is not None or watch is not None:
                raise Refused(400, "barreira: so em knock-in e knock-out")
            default, accepted = PRODUCT_TENORS.get(t["product"], (None, ()))
            tenor = t.get("tenor") or default
            if tenor is not None and tenor not in accepted:
                raise Refused(400, ("tenor ou pagamento: um de " + ", ".join(accepted)) if accepted else "tenor: so em SOFR x CDI, cap e floor")
            if t["product"].startswith(("cap_", "floor_")):
                if lvl is not None and not 0 < lvl <= 1:
                    raise Refused(400, "strike de cap ou floor: entre 0 e 100% ao ano")
                if t["product"].endswith("_sofr") and tenor != "1D" and d <= 21 * int(tenor[:-1]):
                    raise Refused(400, "cap ou floor de Term SOFR: o prazo precisa passar do tenor, porque o primeiro periodo ja tem a taxa conhecida")
            avg = t.get("average_days")
            floating = t["product"].endswith("_float")
            if floating and lvl is not None:
                raise Refused(400, f"strike flutuante: o strike e {'o maximo ou o minimo' if t['product'].startswith('lookback_') else 'a media'}, deixe-o vazio")
            if "_asian" in t["product"]:
                avg = number(21 if avg is None else avg, "dias da media", 2 if floating else 1, d - 2)
                if avg != int(avg):
                    raise Refused(400, "dias da media: use dias uteis inteiros")
                avg = int(avg)
            elif avg is not None:
                raise Refused(400, "dias da media: so nos produtos asiaticos")
            lines.append(f"{t['product']},{t['side']},{n!r},{int(d)},{'' if lvl is None else repr(lvl)},{tenor or ''},{avg or ''},{tail},{pair or ''},{'' if fixed is None else repr(fixed)},{'' if k2 is None else repr(k2)},{'' if H is None else repr(H)},{watch or ''}")
            clean.append({"product": t["product"], "side": t["side"], "notional": n, "maturity_days": int(d), "level": lvl, "tenor": tenor, "average_days": avg, "pair": pair, "extinguisher": ext, **({"joint": joint} if swap_of_credit else {}), **({"quantity": amount} if cmd else {}), **({"fixed_fx": fixed} if fixed else {}), **({"level2": k2} if k2 is not None else {}), **({"barrier": H} if H is not None else {}), **({"monitoring": watch} if watch else {})})
        with self.lock:
            q = f"Q{1 + max([int(p.name[1:]) for p in self.dir.glob('Q*')], default=0):04d}"
            (self.dir / q).mkdir()
            (self.dir / q / "request.csv").write_text("\n".join(lines) + "\n", encoding="utf-8")
            if legs:
                (self.dir / q / "swaps.txt").write_text("".join(legs), encoding="utf-8")
            self.quotes[q] = []
            self.log(q, "submitted", user, request={"set": ns or None, "rating": rating, "csa": csa, "trades": clean, "note": note, "client_fx_jump": jump}, config=self.config)
        self.enqueue(q, 1)
        return {"id": q}

    @staticmethod
    def csa(v):
        """Termos do CSA de um cliente novo: "none", "mta" (o atalho antigo) ou {campo: valor}. Os nossos, se faltarem, sao os do cliente.
        posts: "both" (bilateral), "client" ou "own" (unilateral: so o cliente entrega, ou so nos). Quem nao entrega nao tem threshold."""
        if v in ("none", "mta"):
            return v
        if not isinstance(v, dict) or v.keys() - {*CSA, "reuse", "posts", "margin"} or v.get("posts", "both") not in ("both", "client", "own") or not isinstance(v.get("reuse", True), bool):
            raise Refused(400, "CSA invalido")
        margin = v.get("margin", "monthly")
        if not isinstance(margin, str) or margin not in MARGIN:
            raise Refused(400, "CSA: a margem e diaria, semanal, quinzenal ou mensal")
        out, posts = {"posts": v.get("posts", "both")}, v.get("posts", "both")
        idle = {"client": "threshold_own", "own": "threshold_cpty"}.get(posts)
        if v.get(idle) is not None:
            raise Refused(400, "CSA unilateral: so quem entrega colateral tem threshold")
        for k, (name, hi) in CSA.items():
            if k == idle:
                continue
            x = v.get(k)
            if x is None and k.endswith("_own"):
                x = out.get(k.replace("_own", "_cpty"))  # so nos entregamos: nao ha o que copiar, e number() recusa
            out[k] = number(x, name, 0, hi)
        m = number(out["mpor_days"], CSA["mpor_days"][0], 0, CSA["mpor_days"][1])
        if m != int(m):
            raise Refused(400, "MPOR: use dias uteis inteiros")
        return {**out, "mpor_days": int(m), "reuse": v.get("reuse", True), "margin": margin}

    def pair(self, v):
        """O par do trade, se nao for o dolar. A lista e a do mercado carregado."""
        if v in (None, "", "USDBRL"):
            return None
        if not isinstance(v, str) or v not in self.pairs:
            raise Refused(400, f"o par {str(v)[:20]} nao esta no mercado de hoje. Ha: " + ", ".join(self.pairs))
        return v

    def commodity(self, v):
        if not isinstance(v, str) or v not in self.commodities:
            raise Refused(400, "escolha a commodity. " + ("Ha: " + ", ".join(c["name"] for c in self.commodities.values()) if self.commodities else "O servidor foi aberto sem --commodities"))
        return v

    def reference(self, v):
        if not isinstance(v, str) or v not in self.credits:
            raise Refused(400, "escolha a referencia do CDS. " + ("Ha: " + ", ".join(self.credits) if self.credits else "O servidor foi aberto sem --cds"))
        return v

    def extinguisher(self, x):
        """O que extingue o trade: (campos conferidos, as quatro ultimas colunas do request.csv)."""
        if x is None:
            return None, ",,,"
        ref = x.get("reference") if isinstance(x, dict) else None
        if ref != "client" and ref not in self.universe["ratings"]:
            raise Refused(400, "extinguisher: a referencia e o cliente ou o rating de um terceiro")
        rec, joint = number(x.get("recovery") or 0, "extinguisher, recuperacao", 0, 1), x.get("joint")
        jump = x.get("fx_jump")
        if ref == "client":
            if joint is not None or jump is not None:
                raise Refused(400, "extinguisher: a chance de quebrar junto e o salto proprio so valem para um terceiro")
        else:
            joint = number(joint or 0, "extinguisher, chance de quebrar junto", 0, 1)
            jump = number(jump or 0, "extinguisher, salto do dolar", -0.5, 2)
        return {"reference": ref, "joint": joint, "recovery": rec, "fx_jump": jump}, f"{ref},{'' if joint is None else repr(joint)},{rec!r},{'' if jump is None else repr(jump)}"

    def schedule(self, body):
        """Cronograma de uma perna: o Sales edita depois. Nao grava nada."""
        try:
            n = swaps.num(body.get("notional"), "notional", 1000, 1e11)
            start, end = swaps.day(body.get("start"), "inicio"), swaps.day(body.get("end"), "vencimento")
            months = int(swaps.num(body.get("months"), "frequencia", 0, 12))
            if months and 12 * (end.year - start.year + 1) / months > swaps.MAX_FLOWS:
                raise ValueError("fluxos demais")
            grace = int(swaps.num(body.get("grace") or 0, "carencia em meses", 0, 600))
            dates = schedule(start, end, months)
            return {"start": start.isoformat(), "flows": [[d.isoformat(), a] for d, a in zip(dates, amortization(body.get("amort"), n, start, dates, grace))]}
        except ValueError as e:
            raise Refused(400, str(e)) from None

    def reprice(self, q, body):
        user, a = text(body.get("user"), "seu nome", 60, True), {}
        for k, (lo, hi) in ADJUST.items():
            if body.get(k):
                a[k] = number(body[k], k, lo, hi)
        if body.get("rating"):
            if body["rating"] not in self.universe["ratings"]:
                raise Refused(400, "rating invalido")
            a["rating"] = body["rating"]
        if body.get("rates_vol"):
            if body["rates_vol"] not in ("hw1", "hw2", "hw3"):
                raise Refused(400, "vol de juros: hw1, hw2 ou hw3")
            a["rates_vol"] = body["rates_vol"]
        with self.lock:
            s = self.find(q)
            if s["status"] == "pricing":
                raise Refused(409, "a cotacao ainda esta sendo calculada")
            if s["status"] in ("won", "lost"):
                raise Refused(409, "a cotacao ja foi encerrada")
            self.log(q, "repriced", user, version=s["version"] + 1, adjust=a, config=self.config)
        self.enqueue(q, s["version"] + 1)
        return {"version": s["version"] + 1}

    def requote(self, q, body):
        """Sales pede preco novo depois de vencer ou ser recusada: volta para a fila do trader."""
        user = text(body.get("user"), "seu nome", 60, True)
        with self.lock:
            s = self.find(q)
            if s["status"] not in ("expired", "rejected", "error"):
                raise Refused(409, "so se recota uma cotacao vencida, recusada ou com erro")
            self.log(q, "requoted", user, version=s["version"] + 1, adjust={}, config=self.config)
        self.enqueue(q, s["version"] + 1)
        return {"version": s["version"] + 1}

    def approve(self, q, body):
        user, reason = text(body.get("user"), "seu nome", 60, True), text(body.get("reason"), "justificativa", 300)
        minutes = number(body.get("valid_minutes"), "validade em minutos", 1, 480)
        with self.lock:
            s = self.find(q)
            if s["status"] != "pending":
                raise Refused(409, "a cotacao nao esta aguardando aprovacao")
            if body.get("version") != s["version"]:  # alguem recotou enquanto a tela estava aberta
                raise Refused(409, "a cotacao mudou desde que voce a abriu; confira a versao nova")
            r = self.result(q, s["version"])
            f, basis = r["fva"], body.get("basis")
            premise = [c["pair"] for c in r.get("currencies", []) if c["source"] == "premissa"]
            if premise and not reason:
                raise Refused(400, f"a taxa de {', '.join(p[:-3] for p in premise)} e premissa, nao cotacao de mercado: aprovar pede justificativa")
            if basis == "mean":
                value = f["mean"]
            elif basis == "manual":
                value = number(body.get("value"), "FVA manual", -1e12, 1e12)
                if not reason:
                    raise Refused(400, "FVA manual pede justificativa")
            else:  # percentil: o valor sai do resultado gravado, nunca da tela
                levels = {f"p{x:g}": v for x, v in zip(f["levels"], f["values"])}
                if basis not in levels:
                    raise Refused(400, "base do FVA invalida")
                value = levels[basis]
            self.log(q, "approved", user, version=s["version"], basis=basis, fva=value, model_mean=f["mean"], reason=reason,
                     **({"premise": premise} if premise else {}), valid_until=stamp(now() + timedelta(minutes=minutes)))
        return {"fva": value}

    def reject(self, q, body):
        user, reason = text(body.get("user"), "seu nome", 60, True), text(body.get("reason"), "o motivo da recusa", 300, True)
        with self.lock:
            if self.find(q)["status"] != "pending":
                raise Refused(409, "a cotacao nao esta aguardando aprovacao")
            self.log(q, "rejected", user, reason=reason)
        return {}

    def close(self, q, body):
        """Sales registra o desfecho com o cliente. E final: para outro preco, uma cotacao nova."""
        user, reason = text(body.get("user"), "seu nome", 60, True), text(body.get("reason"), "motivo", 300)
        if body.get("outcome") not in ("won", "lost"):
            raise Refused(400, "desfecho: won ou lost")
        with self.lock:
            if self.find(q)["status"] not in ("approved", "expired"):
                raise Refused(409, "so se fecha uma cotacao que o trader aprovou")
            self.log(q, body["outcome"], user, reason=reason)
        return {}

    # ---- admin: excluir e restaurar -------------------------------------------------
    def erase(self, body, back=False):
        """Exclui (ou restaura) cotacoes de qualquer data. So grava um evento: o registro da aprovacao continua no disco.
        Confere todas antes de mexer na primeira."""
        user, reason, items = text(body.get("user"), "seu nome", 60, True), text(body.get("reason"), "motivo", 300), body.get("items")
        if not isinstance(items, list) or not 1 <= len(items) <= 500:
            raise Refused(400, "escolha de 1 a 500 cotacoes")
        with self.lock:
            rows = {(r["date"], r["id"]): r for r in self.records()}
            picked = []
            for i in items:
                k = (i.get("date"), i.get("id")) if isinstance(i, dict) else None
                if k is None or not all(isinstance(x, str) for x in k) or k not in rows or k in picked:
                    raise Refused(400, "cotacao inexistente ou repetida na lista")
                if bool(rows[k]["deleted"]) != back:
                    raise Refused(409, f"{k[1]} de {k[0]}: " + ("nao esta excluida" if back else "ja foi excluida"))
                if not back and rows[k]["approved"] and not reason:
                    raise Refused(400, f"{k[1]} teve FVA aprovado: excluir pede motivo")
                picked.append(k)
            for date, q in picked:
                self.log(q, "restored" if back else "deleted", user, folder=self.dir.parent / f"date={date}", reason=reason)
        return self.admin_view()

    def admin_view(self):
        """Todas as cotacoes, com as excluidas. Sem valores de VA nem FVA: excluir nao pede ve-los."""
        with self.lock:
            return [{k: r[k] for k in ("date", "id", "status", "sales", "set", "rating", "trades", "notional", "approved", "deleted")} for r in self.records()]

    def history(self):
        """As cotacoes gravadas, sem as excluidas, uma linha cada, para o trader."""
        with self.lock:
            return [{k: v for k, v in r.items() if k not in ("approved", "deleted")} for r in self.records() if not r["deleted"]]

    def records(self, last=250):
        """Todas as cotacoes das `last` datas mais recentes. Datas passadas ficam na memoria, ate o admin mexer numa delas."""
        with self.lock:
            out = []
            for folder in sorted(self.dir.parent.glob("date=*"), reverse=True)[:last]:
                if folder == self.dir:
                    out += [self.record(folder, q, self.quotes[q]) for q in sorted(self.quotes, reverse=True)]
                    continue
                if folder.name not in self.past:
                    self.past[folder.name] = [
                        self.record(folder, p.name, [json.loads(x) for x in (p / "events.jsonl").read_text(encoding="utf-8").splitlines()])
                        for p in sorted(folder.glob("Q*"), reverse=True) if (p / "events.jsonl").exists()]
                out += self.past[folder.name]
            return out

    def record(self, folder, q, events):
        s = self.fold(events)
        r, a, x = s["request"], s["approval"], {}
        if s["version"] and s["status"] not in ("pricing", "error"):
            x = json.loads((folder / q / f"v{s['version']}.json").read_text(encoding="utf-8"))
        owner = {n["id"]: n["rating"] for n in self.universe["sets"]}
        return {"date": folder.name[5:], "id": q, "status": s["status"], "sales": s["sales"], "set": r["set"],
                "approved": any(e["type"] == "approved" for e in events), "deleted": s["deleted"] and {k: s["deleted"][k] for k in ("at", "user", "reason")},
                "rating": x.get("rating") or r["rating"] or owner.get(r["set"]), "versions": s["version"],
                "trades": [t["product"] for t in x.get("trades", [])], "notional": sum(t["notional"] for t in r["trades"]),
                "mean": x["fva"]["mean"] if x else None, "va": x.get("incremental"), "bp_value": x.get("bp_value"),
                "fva": a and a["fva"], "basis": a and a["basis"], "trader": a and a["user"], "reason": (s["outcome"] or {}).get("reason") or s["reason"]}

    # ---- o que cada um ve ---------------------------------------------------------
    def brief(self, q):
        s = self.state(q)
        r = s["request"]
        return {"id": q, "status": s["status"], "version": s["version"], "at": s["at"], "sales": s["sales"], "set": r["set"],
                "rating": r["rating"], "csa": self.terms(r["csa"], s["config"]), "trades": r["trades"], "note": r["note"], "client_fx_jump": r.get("client_fx_jump", 0),
                **({"queue": self.queue.status((self.universe["date"], q, s["version"], "main"))} if s["status"] == "pricing" else {})}

    def sales_view(self, q):
        """Lista do que PODE sair. O FVA do modelo, percentis, cenarios, deltas e limite nunca vao para o Sales. PFE: so o dos trades pedidos, isolados."""
        with self.lock:
            s = self.find(q)
            out = {**self.brief(q), "error": s["error"], "reason": s["reason"], "outcome": s["outcome"]}
            if s["status"] in ("pricing", "error"):
                return out
            r = self.result(q, s["version"])
            i = r["incremental"]
            out.update(cva=i[0], dva=i[1], colva=i[3], bp_value=r["bp_value"], mtm_new=r["mtm_new"],
                       priced=[{k: v for k, v in t.items() if not k.startswith("vol_")} for t in r["trades"]],
                       adjusted=bool(s["adjust"]))
            out["timing"] = self.elapsed(q, s["version"])
            E = r["exposure"]
            if E.get("pfe_alone"):
                k = max(range(len(E["t"])), key=E["pfe_alone"].__getitem__)
                out.update(pfe_peak=E["pfe_alone"][k], pfe_when=E["t"][k], pfe_profile=[E["t"], E["pfe_alone"]], pfe_quantile=r.get("pfe_quantile"))
            if s["status"] in ("approved", "won"):
                f = s["approval"]["fva"]
                out.update(fva=f, total=i[0] - i[1] + f + i[3], valid_until=s["approval"]["valid_until"], approved_by=s["approval"]["user"])
            return out

    def trader_view(self, q):
        with self.lock:
            s = self.find(q)
            out = {**self.brief(q), "error": s["error"], "reason": s["reason"], "adjust": s["adjust"], "config": s["config"], "config_now": self.config, "outcome": s["outcome"], "approval": s["approval"], "events": self.quotes[q]}
            if s["status"] not in ("pricing", "error"):
                late = next((e for e in self.quotes[q] if e["type"] in ("stressed", "stress_failed") and e["version"] == s["version"]), {})
                out["stress"] = {"state": s["stress"], **{k: late[k] for k in ("wait", "took", "by", "error") if k in late}}
                r = dict(self.result(q, s["version"]))
                if (buckets := r.pop("curve_buckets", None)) is not None:  # as cotacoes antigas nao os tem
                    r["vertices"] = vertices.from_quote(r["date"], buckets)
                out["result"], out["timing"] = r, self.elapsed(q, s["version"], ("by", "engine"))
            return out

    def listing(self, role):
        with self.lock:
            rows = [self.brief(q) for q in sorted(self.quotes, reverse=True) if not self.state(q)["deleted"]]
            for r in rows:  # a lista e pedida a cada 2 s: sem os cronogramas
                r["trades"] = [{**t, "legs": [{x: v for x, v in l.items() if x != "flows"} for l in t["legs"]]} if "legs" in t else t for t in r["trades"]]
            if role == "trader":
                for r in rows:
                    if r["status"] not in ("pricing", "error"):
                        x = self.result(r["id"], r["version"])
                        r["fva"], r["incremental"] = x["fva"]["mean"], x["incremental"]
            return rows


def handler(desk, keys):
    pages = {f"/{r}": compose(WEB / f"quote_{r}.html", {}) for r in (*(k for k in keys if k != "calc"), "history", "config")}

    class Handler(xva_http.Handler):
        def route(self, method):
            unread = method == "POST"
            try:
                if not self.local():
                    raise Refused(403, "host recusado")  # outro site apontando para este endereco
                if method == "GET" and self.path in pages:
                    return self.page(pages[self.path])
                parts = self.path.strip("/").split("/")
                if len(parts) < 3 or parts[0] != "api" or parts[1] not in keys:
                    raise Refused(404, "endereco inexistente")
                role, rest = parts[1], parts[2:]
                if not secrets.compare_digest(self.headers.get("X-Key", "").encode(), keys[role].encode()):
                    raise Refused(403, "chave invalida para este perfil")
                if method == "GET" and role == "calc":
                    if len(rest) != 2 or rest[0] != "blob" or rest[1] not in {f["blob"] for f in desk.blobs.values()}:
                        raise Refused(404, "arquivo inexistente")
                    return self.send(200, desk.queue.fetch(rest[1]), "application/octet-stream")
                if method == "GET" and role == "admin":
                    if rest != ["quotes"]:
                        raise Refused(404, "endereco inexistente")
                    return self.send(200, desk.admin_view())
                if method == "GET":
                    if rest == ["universe"]:
                        return self.send(200, desk.universe_view())
                    if rest == ["config"] and role == "trader":
                        return self.send(200, desk.config_view())
                    if rest == ["history"] and role == "trader":
                        return self.send(200, desk.history())
                    if rest == ["quotes"]:
                        return self.send(200, desk.listing(role))
                    if len(rest) == 2 and rest[0] == "quotes":
                        return self.send(200, desk.sales_view(rest[1]) if role == "sales" else desk.trader_view(rest[1]))
                    raise Refused(404, "endereco inexistente")
                size = int(self.headers.get("Content-Length") or 0)
                if not 0 < size <= (50_000_000 if role == "calc" else 100_000):
                    raise Refused(413, "pedido vazio ou grande demais")
                unread = False
                body = json.loads(self.rfile.read(size))
                if not isinstance(body, dict):
                    raise Refused(400, "pedido invalido")
                if role == "calc":
                    return Handler.calc(self, rest, body)  # o portal empresta so as rotas
                if role == "admin":
                    if rest not in (["delete"], ["restore"]):
                        raise Refused(404, "endereco inexistente")
                    return self.send(200, desk.erase(body, back=rest == ["restore"]))
                if role == "sales" and rest == ["quotes"]:
                    return self.send(201, desk.submit(body))
                if role == "trader" and rest == ["config"]:
                    return self.send(200, desk.configure(body))
                if role == "sales" and rest == ["schedule"]:
                    return self.send(200, desk.schedule(body))
                actions = {"sales": {"requote": desk.requote, "close": desk.close},
                           "trader": {"approve": desk.approve, "reject": desk.reject, "reprice": desk.reprice}}[role]
                if len(rest) == 3 and rest[0] == "quotes" and rest[2] in actions:
                    return self.send(200, actions[rest[2]](rest[1], body))
                raise Refused(404, "endereco inexistente")
            except Refused as e:
                if unread:  # fechar com dados por ler derruba a conexao antes de a resposta chegar
                    Handler.drain(self)
                self.send(e.status, {"error": str(e)})
            except (ValueError, UnicodeDecodeError):
                self.send(400, {"error": "pedido invalido"})

        def drain(self):
            try:
                self.connection.settimeout(1)
                self.rfile.read(min(max(int(self.headers.get("Content-Length") or 0), 0), 100_000))
            except (OSError, ValueError):
                pass

        def connected(self):
            """O cliente ja mandou tudo: se ha algo a ler, e o fim da conexao."""
            try:
                return not select.select([self.connection], [], [], 0)[0] or bool(self.connection.recv(1, socket.MSG_PEEK))
            except OSError:
                return False

        def calc(self, rest, body):
            """A fila do site, para calculadoras em outro processo (xva_queue.SiteClient)."""
            if rest == ["take"]:
                try:
                    got = desk.queue.take(text(body.get("engine"), "motor", 64, True), text(body.get("name"), "nome", 80, True), number(body.get("wait"), "espera", 0, 20), lambda: Handler.connected(self))
                except ValueError as e:
                    raise Refused(409, str(e)) from None
                try:
                    return self.send(200, {"receipt": got[0], "job": got[1]} if got else {})
                except OSError:
                    return desk.queue.give_back(got[0]) if got else None
            if rest == ["beat"]:
                return self.send(200, desk.queue.beat(body.get("receipt")) or {})
            r = body.get("result")
            if rest != ["done"] or not isinstance(r, dict) or not {"date", "quote", "version", "part"} <= r.keys() or r["part"] not in ("main", "stress") or not ("error" in r or {"result", "took"} <= r.keys()):
                raise Refused(400, "resultado invalido")
            self.send(200, desk.queue.done(body.get("receipt"), r) or {})

        def do_GET(self):
            self.route("GET")

        def do_POST(self):
            self.route("POST")

    return Handler


def options(p):
    exe = ROOT / "build" / "Release" / "demo_quote.exe"
    p.add_argument("--exe", default=exe if exe.exists() else ROOT / "build" / "demo_quote")
    p.add_argument("--store", default=ROOT / "out" / "xva_store")
    p.add_argument("--day", type=int, default=11, help="dia das carteiras sinteticas")
    p.add_argument("--paths", type=int, default=5000)
    p.add_argument("--market", default="auto", help="mercado dos VAs. Padrao: data/implicito_DATA.txt (calibrar_mercado --quotes) da data mais recente de mercado_b3.py, ou o proprio, se nao houver. 'sintetico': as inventadas")
    p.add_argument("--market-pfe", help="mesma data, com vols historicas, para o PFE. Padrao: data/mercado_DATA.txt, quando --market e automatico")
    p.add_argument("--pfe-fx-drift", choices=("carry", "zero"), default="carry", help="cambio do PFE: diferencial de juros ou parado em media")
    p.add_argument("--currencies", help="CSV de moedas sem curva propria (currency.hpp). Sem ele, so as do mercado. Exemplo inventado: data/moedas_ilustrativo.csv")
    p.add_argument("--commodities", help="CSV de commodities em dolar (commodity.hpp). Sem ele, a tela nao as oferece. Exemplo inventado: data/commodities_ilustrativo.csv")
    p.add_argument("--smile", help="CSV de vol por delta ou strike (smile.hpp). Sem ele, uma vol so por ativo. Exemplo inventado: data/smile_ilustrativo.csv")
    p.add_argument("--cds", help="CSV de referencias de CDS (cds.hpp). Sem ele, a tela nao oferece CDS. Exemplo inventado: data/cds_ilustrativo.csv")
    p.add_argument("--credit-curves", help="CSV rating,tenor,spread_bp (ver anbima_curvas.py)")
    p.add_argument("--fila", choices=("site", "rabbit"), default="site", help="rabbit: RabbitMQ, com o endereco em XVA_RABBIT_URL (docs/arquitetura/fila_de_calculo.md)")
    p.add_argument("--deposito", help="pasta dos arquivos grandes, vista pelo site e pelas calculadoras. So com --fila rabbit")
    p.add_argument("--calculadoras", type=int, help="quantas ligar nesta maquina. Padrao: 1 na fila do site, 0 no RabbitMQ")
    calculadora.spare_cores(p)


def open_desk(a):
    """A mesa sem calculadora dentro: quem calcula sao processos a parte (start_crew)."""
    connect = None
    if a.fila == "rabbit":
        if not os.environ.get("XVA_RABBIT_URL") or not a.deposito:
            raise RuntimeError("--fila rabbit pede a variavel de ambiente XVA_RABBIT_URL e --deposito")
        connect = lambda _, engine: xva_queue.RabbitQueue(os.environ["XVA_RABBIT_URL"], xva_queue.Depot(a.deposito), engine)  # noqa: E731
    try:
        desk = Desk(a.exe, a.store, a.day, a.paths, a.credit_curves, *market_files(a), a.pfe_fx_drift, a.currencies, a.commodities, a.smile, a.cds, connect, 0)
    except ModuleNotFoundError as e:
        raise RuntimeError(f"falta o pacote {e.name}") from None
    except Exception as e:  # noqa: BLE001 - os erros do pika so existem com o pacote instalado
        if connect and not isinstance(e, (OSError, RuntimeError)):
            raise RuntimeError(f"RabbitMQ: {type(e).__name__}") from None
        raise
    if desk.config != desk.defaults:
        print("Configuracao salva na tela, no lugar dos padroes: " + ", ".join(f"{k} = {v}" for k, v in desk.config.items() if v != desk.defaults[k]), flush=True)
    if connect:
        desk.queue.start()
    return desk


def calc_key():
    """A chave das calculadoras. Para ligar uma de fora, defina XVA_CALC_KEY igual nos dois lados."""
    return os.environ.get("XVA_CALC_KEY") or secrets.token_urlsafe(16)


def start_crew(a, base, key):
    n = a.calculadoras if a.calculadoras is not None else int(a.fila == "site")
    args = ["--url", base, "--orfa", "5"] if a.fila == "site" else ["--fila", "rabbit", "--deposito", str(a.deposito)]
    return calculadora.Crew(n, Path(a.exe).resolve(), args, {"XVA_CALC_KEY": key})


def market_files(a, data=ROOT / "data"):
    """(mercado dos VAs, mercado do PFE ou None: o mesmo dos VAs)"""
    if a.market != "auto":
        return None if a.market == "sintetico" else a.market, a.market_pfe
    hist = max(data.glob("mercado_*.txt"), default=None)
    if not hist:
        return None, a.market_pfe
    va = hist.with_name("implicito_" + hist.name.removeprefix("mercado_"))
    return (va, a.market_pfe or hist) if va.is_file() else (hist, a.market_pfe)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    options(p)
    p.add_argument("--port", type=int, default=8740)
    p.add_argument("--open", action="store_true", help="abre as duas telas no navegador")
    a = p.parse_args()
    calculadora.keep_free(a)
    try:
        desk = open_desk(a)
    except (OSError, RuntimeError) as e:
        raise SystemExit(f"xva_quotes: {e}")
    keys = {r: secrets.token_urlsafe(16) for r in ("sales", "trader", "admin")}
    calc = calc_key()
    server = xva_http.serve(a.port, handler(desk, {**keys, "calc": calc}))
    crew = start_crew(a, f"http://127.0.0.1:{server.server_port}", calc)
    urls = {r: f"http://127.0.0.1:{server.server_port}/{r}#k={k}" for r, k in keys.items()}  # apos o #, a chave nao vai na requisicao
    print(f"Sales:  {urls['sales']}\nTrader: {urls['trader']}\nAdmin:  {urls['admin']}\nCtrl+C para parar", flush=True)
    if a.open:
        for r in ("sales", "trader"):
            webbrowser.open(urls[r])
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        crew.close()


if __name__ == "__main__":
    sys.exit(main())
