"""Carrega o armazenamento diario em CSV num banco SQLite, para consulta. So biblioteca padrao.

    py tools/xva_db.py load out/xva_store              cria ou atualiza out/xva.db
    py tools/xva_db.py info out/xva.db                 o que ha no banco

As maquinas de calculo gravam CSV; so este carregador escreve no banco. O CSV e a fonte oficial: se o
banco se perder, recrie-o. Rodar de novo e seguro: so entram as datas cujo conteudo mudou, e cada uma
e trocada por inteiro. Data que saiu da pasta continua no banco.

A carga e tudo ou nada. Antes de gravar, confere para cada data nova e para a seguinte a ela:
  1. XVA de D-1 + soma dos efeitos = XVA de D, por netting set e medida;
  2. previsto do explain = sensibilidades gravadas em D-1 x variacoes gravadas em D;
  3. arquivos do explain: standard = XVA oficial de cada dia, standard - pos = degraus de posicao, e
     hedges de curvas e ativos = sensibilidades de D-1 x (nivel de D - nivel de D-1 ja rolado para D); theta = degrau
     do tempo, e market - theta = degraus de mercado. Rodada sem theta (schema 5): hedges no mesmo prazo, como foi gravada.

O banco guarda tambem as cotacoes (<store>/quotes), inclusive a media e os percentis do FVA: quem nao
pode ver o FVA antes da aprovacao, como o Sales, nao pode ter acesso ao arquivo.
Tabelas, visoes e consultas de exemplo: docs/arquitetura/banco_sqlite.md.
"""
import argparse
import csv
import hashlib
import io
import json
import math
import sqlite3
import sys
from collections import defaultdict
from contextlib import closing
from datetime import datetime, timezone
from pathlib import Path

from plot_xva import fail

VA = ("cva", "dva", "fva", "colva", "mva")
NEW_VA = {**dict.fromkeys(VA[:4], "REAL"), "mva": "REAL?"}  # rodada anterior ao MVA: coluna vazia, que nao e MVA zero
VERSION = 19  # 19: mva em sensitivities, xva_profile e stress; 18: capital; 17: default_jumps; 16: explain_files.theta, e market e pd da visao explain_terms medidos a partir dele; 15: quote_trades.barrier e monitoring; 14: quote_trades.level2; 13: quote_trades.fixed_fx; 12: quote_trades.quantity; 2: quote_trades.tenor; 3: as tabelas de VIEW_TABLES; 4: quote_trades.average_days; 5: o extinguisher em quote_trades; 6: o salto do dolar no default; 7: funding_profile; 8: runs.va_vols e runs.pfe_vols; 9: explain_files e a visao explain_terms; 10: o slippage dela desconta tambem o hedge de cambio; 11: quote_trades.pair e quote_events.premise
MARKET = "mercado"  # parte com os dados comuns a todas as carteiras
T, R, I = "TEXT", "REAL", "INTEGER"

# tabela: (colunas do CSV na ordem do arquivo, chave alem de data e carteira). "?" = pode faltar.
SCHEMA = {
    "measures": ({"netting_set": T, "measure": T, "value": R, "std_error": R + "?"}, ("netting_set", "measure")),
    "netting_sets": ({"netting_set": T, "rating": T, "lgd": R, "cds_bp": R, "mtm": R, "n_trades": I, "csa": I, "threshold": R,
                      "mta": R, "mpor_days": I}, ("netting_set",)),
    "positions": ({"netting_set": T, "trade_id": T, "product": T, "notional": R, "maturity": R}, ("netting_set", "trade_id")),
    "sensitivities": ({"netting_set": T, "kind": T, "factor": T, "bucket": I, "tenor": R, **NEW_VA},
                      ("netting_set", "kind", "factor", "bucket")),
    "exposure": ({"netting_set": T, "t": R, "epe": R, "ene": R, "pfe": R + "?"}, ("netting_set", "t")),
    "market": ({"kind": T, "factor": T, "bucket": I, "tenor": R, "value": R}, ("kind", "factor", "bucket")),
    "moves": ({"netting_set": T, "effect": T, "kind": T, "factor": T, "bucket": I, "tenor": R, "previous": R, "current": R, "move": R},
              ("netting_set", "effect", "kind", "factor", "bucket")),
    "explain": ({"netting_set": T, "step": I, "effect": T, "factor": T, "measure": T, "actual": R, "predicted": R + "?",
                 "convexity": R + "?"}, ("netting_set", "step", "effect", "factor", "measure")),
    "explain_files": ({"netting_set": T, "measure": T, "standard_prev": R, "market": R, "pd": R, "pos": R, "standard": R, "hedge_dv01": R,
                       "hedge_spot": R, "hedge_vega": R, "hedge_funding": R, "theta": R + "?"}, ("netting_set", "measure")),
    "events": ({"netting_set": T, "type": T, "detail": T}, ("line",)),
    "cashflows": ({"netting_set": T, "trade_id": T, "item": I, "indexer": T, "days": I, "pay_date": T, "projected": R, "pv": R, "amort": R},
                  ("netting_set", "trade_id", "item")),
    "xva_profile": ({"netting_set": T, "t0": R, "t1": R, **NEW_VA}, ("netting_set", "t0")),
    "funding_profile": ({"netting_set": T, "t0": R, "t1": R, "need": R, "excess": R}, ("netting_set", "t0")),
    "stress": ({"netting_set": T, "scenario": T, "mtm": R, **NEW_VA}, ("netting_set", "scenario")),
    "default_jumps": ({"netting_set": T, "jump": R, "cva": R, "loss": R, "official": I}, ("netting_set", "jump")),
    "capital": ({"netting_set": T, "method": T, "why": T, **dict.fromkeys(("ead", "k_ccr", "k_cva", "ccr", "cva", "cva_alone"), R)}, ("netting_set",)),
    "limits": ({"netting_set": T, "pfe_limit": R}, ("netting_set",)),
    "runs": ({"schema": I, "previous_date": T, "n_paths": I, "seed": I, "grid": T, "pfe_quantile": R, "mta_smooth": R,
              "seconds_official": R, "seconds_explain": R, "explain_runs": I, "va_vols": T, "pfe_vols": T}, ()),
}

VIEW_TABLES = {"cashflows": 2, "xva_profile": 2, "stress": 2, "limits": 2, "funding_profile": 3, "explain_files": 5, "default_jumps": 7, "capital": 8}  # desde que runs.schema existem
ADDED = {2: 3, 3: 7, 5: 9, 7: 17, 8: 18}  # runs.schema: versao do banco que criou as tabelas dele
SCHEMAS = (1, 2, 3, 4, 5, 6, 7, 8, 9)
MVA = 9  # desde este schema ha MVA. Antes, a rodada nao tem linha nem coluna dele
THETA = 6  # desde este schema, explain_files tem theta, e market, pd e hedges partem da curva rolada. Antes: da data e do prazo de D-1
VOLS = ("va_vols", "pfe_vols")  # em runs desde o schema 4: origem da vol dos VAs e da do PFE. Antes: vazio

QUOTES = """
CREATE TABLE quotes (date TEXT, quote TEXT, netting_set TEXT, rating TEXT, csa TEXT, sales TEXT, note TEXT, at TEXT, client_fx_jump REAL,
    PRIMARY KEY (date, quote)) WITHOUT ROWID;
CREATE TABLE quote_trades (date TEXT, quote TEXT, line INTEGER, product TEXT, side INTEGER, notional REAL, maturity_days INTEGER, level REAL, tenor TEXT, average_days INTEGER, reference TEXT, joint REAL, recovery REAL, fx_jump REAL, pair TEXT, quantity REAL, fixed_fx REAL, level2 REAL, barrier REAL, monitoring TEXT,
    PRIMARY KEY (date, quote, line)) WITHOUT ROWID;
CREATE TABLE quote_versions (date TEXT, quote TEXT, version INTEGER, rating TEXT, cva REAL, dva REAL, fva REAL, colva REAL,
    fva_std_error REAL, mtm_new REAL, bp_value REAL, PRIMARY KEY (date, quote, version)) WITHOUT ROWID;
CREATE TABLE quote_percentiles (date TEXT, quote TEXT, version INTEGER, level REAL, fva REAL,
    PRIMARY KEY (date, quote, version, level)) WITHOUT ROWID;
CREATE TABLE quote_events (date TEXT, quote TEXT, line INTEGER, at TEXT, type TEXT, user TEXT, version INTEGER, basis TEXT, fva REAL,
    model_mean REAL, reason TEXT, valid_until TEXT, adjust TEXT, premise TEXT, PRIMARY KEY (date, quote, line)) WITHOUT ROWID;
"""
QUOTE_TABLES = ("quotes", "quote_trades", "quote_versions", "quote_percentiles", "quote_events")
TERMS = """CREATE VIEW explain_terms AS SELECT date, portfolio, netting_set, measure, standard - standard_prev AS delta,
    theta - standard_prev AS explain_theta, market - start AS explain_market, pd - start AS explain_pd, standard - pos AS explain_pos,
    (standard - standard_prev) - ((start - standard_prev) + (market - start) + (pd - start) + (standard - pos)) AS cross_term,
    hedge_dv01, hedge_spot, market - start - hedge_dv01 - hedge_spot AS slippage
  FROM (SELECT *, coalesce(theta, standard_prev) AS start FROM explain_files)"""  # rodada sem theta: explain_theta vazio, e o tempo fica no cross_term
XVA = """CREATE VIEW xva AS SELECT date, portfolio, netting_set, sum(value) FILTER (WHERE measure = 'cva') AS cva,
    sum(value) FILTER (WHERE measure = 'dva') AS dva, sum(value) FILTER (WHERE measure = 'fva') AS fva,
    sum(value) FILTER (WHERE measure = 'colva') AS colva, sum(value) FILTER (WHERE measure = 'mva') AS mva, sum(CASE measure WHEN 'dva' THEN -value ELSE value END) AS total
  FROM measures WHERE measure IN ('cva', 'dva', 'fva', 'colva', 'mva')
  GROUP BY date, portfolio, netting_set"""  # fca e fba ja estao no fva. mva vazio: rodada anterior a ele
VIEWS = """
CREATE INDEX measures_history ON measures (portfolio, netting_set, measure, date);
CREATE INDEX explain_history ON explain (portfolio, netting_set, effect, date);
CREATE VIEW slippage AS SELECT date, portfolio, netting_set, effect, factor, sum(s * actual) AS actual, sum(s * predicted) AS predicted,
    sum(s * (actual - predicted)) AS slippage, sum(s * convexity) AS convexity
  FROM (SELECT *, CASE measure WHEN 'dva' THEN -1 ELSE 1 END AS s FROM explain WHERE predicted IS NOT NULL)
  GROUP BY date, portfolio, netting_set, step, effect, factor;
CREATE VIEW approvals AS SELECT e.date, e.quote, q.netting_set, q.sales, e.user AS trader, e.at, e.version, e.basis, e.fva AS approved_fva,
    e.model_mean, e.fva - e.model_mean AS margin, e.reason
  FROM quote_events e JOIN quotes q USING (date, quote) WHERE e.type = 'approved';
"""


def table_ddl(name):
    cols, key = SCHEMA[name]
    body = ", ".join(f"{c} {t[:-1]}" if t.endswith("?") else f"{c} {t} NOT NULL" for c, t in cols.items())
    return (f"CREATE TABLE {name} (date TEXT NOT NULL, portfolio TEXT NOT NULL, line INTEGER NOT NULL, {body}, "
            f"PRIMARY KEY ({', '.join(('date', 'portfolio', *key))})) WITHOUT ROWID")


def ddl():
    out = ["CREATE TABLE loads (kind TEXT, date TEXT, sha256 TEXT, rows INTEGER, loaded_at TEXT, PRIMARY KEY (kind, date)) WITHOUT ROWID"]
    out += [table_ddl(name) for name in SCHEMA]
    return ";\n".join(out) + ";" + QUOTES + VIEWS + XVA + ";" + TERMS


def parse(table, text, where):
    """CSV -> tuplas com os tipos do esquema. Recusa coluna diferente, valor vazio e numero nao finito."""
    cols = SCHEMA[table][0]
    it = csv.reader(io.StringIO(text))
    head = next(it, None)
    late = VOLS if table == "runs" else ("theta",) if table == "explain_files" else ("mva",) if "mva" in cols else ()  # colunas que as rodadas antigas nao tem
    old = late and head == [c for c in cols if c not in late]
    if head != list(cols) and not old:
        fail(f"{where}: esperava as colunas {','.join(cols)}")
    kinds, out = list(cols.values()), []
    for n, row in enumerate(it, 2):
        row += [""] * (len(late) if old else 0)
        try:
            if len(row) != len(kinds):
                raise ValueError("numero de colunas")
            v = tuple(x if k == T else None if x == "" and k.endswith("?") else int(x) if k == I else float(x) for x, k in zip(row, kinds))
            if any(isinstance(x, float) and not math.isfinite(x) for x in v):
                raise ValueError("numero nao finito")
        except ValueError as e:
            fail(f"{where}, linha {n}: {e}")
        out.append(v)
    return out


class Store:
    """Pasta <tabela>/date=.../<carteira>.csv. Uma carteira so conta quando a sua parte de `runs` existe."""

    def __init__(self, root, last=0):
        self.root, self.parts = Path(root), {}
        for p in sorted((self.root / "runs").glob("date=*/*.csv")):
            self.parts.setdefault(p.parent.name[5:], []).append(p.stem)
        if not self.parts:
            fail(f"{root}: nenhuma rodada (tabela runs vazia)")
        self.dates = sorted(self.parts)[-last:] if last else sorted(self.parts)

    def file(self, table, date, part):
        return self.root / table / f"date={date}" / f"{part}.csv"

    def raw(self, table, date, part):
        p = self.file(table, date, part)
        if not p.exists():
            fail(f"falta {p}")
        return p.read_bytes()

    def tables(self, date):
        """(tabela, parte) que formam uma data."""
        run = {b: self.read("runs", date, b)[0] for b in self.parts[date]}
        first = {b for b, r in run.items() if not r["previous_date"]}
        for t in SCHEMA:
            if t in ("market", "moves"):
                yield t, MARKET
            if t != "market":  # sem data anterior nao ha explain: essas partes podem nao existir
                yield from ((t, b) for b in self.parts[date]
                            if run[b]["schema"] >= VIEW_TABLES.get(t, 1) and (b not in first or t not in ("explain", "explain_files", "moves", "events") or self.file(t, date, b).exists()))

    def read(self, table, date, part):
        if table in VIEW_TABLES and self.read("runs", date, part)[0]["schema"] < VIEW_TABLES[table]:
            return []
        rows = parse(table, self.raw(table, date, part).decode("utf-8"), f"{table}/{date}/{part}")
        if table == "runs" and (len(rows) != 1 or rows[0][0] not in SCHEMAS):
            fail(f"{date}/{part}: esquema desconhecido")
        return [dict(zip(SCHEMA[table][0], r)) for r in rows]


class Db:
    """Mesma leitura da Store, no banco. Uma instancia ve um retrato unico, mesmo com carga em andamento."""

    def __init__(self, con, last=0):
        self.con, self.parts = con, {}
        for d, b in con.execute("SELECT date, portfolio FROM runs WHERE date IN (SELECT DISTINCT date FROM runs ORDER BY date DESC LIMIT ?) "
                                "ORDER BY date, portfolio", (last or -1,)):
            self.parts.setdefault(d, []).append(b)
        self.dates = list(self.parts)

    def read(self, table, date, part):
        cols = SCHEMA[table][0]
        cur = self.con.execute(f"SELECT {', '.join(cols)} FROM {table} WHERE date = ? AND portfolio = ? ORDER BY line", (date, part))
        return [dict(zip(cols, r)) for r in cur]


def connect(path, write=False):
    path = Path(path)
    new = not path.exists()
    if new and not write:
        fail(f"{path} nao existe: rode xva_db.py load antes")
    con = sqlite3.connect(f"{path.resolve().as_uri()}?mode={'rwc' if write else 'ro'}", uri=True, timeout=30, isolation_level=None)
    try:
        if write:
            con.execute("PRAGMA cache_size = -200000")  # 200 MB: a carga cabe na memoria e so bloqueia a leitura no COMMIT
        con.execute("BEGIN IMMEDIATE" if write else "BEGIN")
        v = con.execute("PRAGMA user_version").fetchone()[0]
        empty = not con.execute("SELECT count(*) FROM sqlite_master").fetchone()[0]
        if write and v == 0 and empty:
            for stmt in filter(str.strip, ddl().split(";")):
                con.execute(stmt)
            con.execute(f"PRAGMA user_version = {VERSION}")
        elif write and 1 <= v < VERSION:
            con.execute("DROP VIEW IF EXISTS explain_terms")
            con.execute("DROP VIEW IF EXISTS xva")
            if v == 1:
                con.execute("ALTER TABLE quote_trades ADD COLUMN tenor TEXT")
            for name, schema in VIEW_TABLES.items():
                if v < ADDED[schema]:
                    con.execute(table_ddl(name))
            if v < 4:
                con.execute("ALTER TABLE quote_trades ADD COLUMN average_days INTEGER")
            for col in ("reference TEXT", "joint REAL", "recovery REAL") if v < 5 else ():
                con.execute(f"ALTER TABLE quote_trades ADD COLUMN {col}")
            if v < 6:
                con.execute("ALTER TABLE quote_trades ADD COLUMN fx_jump REAL")
                con.execute("ALTER TABLE quotes ADD COLUMN client_fx_jump REAL")
            if v < 11:
                con.execute("ALTER TABLE quote_trades ADD COLUMN pair TEXT")
                con.execute("ALTER TABLE quote_events ADD COLUMN premise TEXT")
            if v < 12:
                con.execute("ALTER TABLE quote_trades ADD COLUMN quantity REAL")
            if v < 13:
                con.execute("ALTER TABLE quote_trades ADD COLUMN fixed_fx REAL")
            if v < 14:
                con.execute("ALTER TABLE quote_trades ADD COLUMN level2 REAL")
            if v < 15:
                con.execute("ALTER TABLE quote_trades ADD COLUMN barrier REAL")
                con.execute("ALTER TABLE quote_trades ADD COLUMN monitoring TEXT")
            for col in VOLS if v < 8 else ():
                con.execute(f"ALTER TABLE runs ADD COLUMN {col} TEXT NOT NULL DEFAULT ''")
            if 9 <= v < 16:
                con.execute("ALTER TABLE explain_files ADD COLUMN theta REAL")
            for name in ("sensitivities", "xva_profile", "stress") if v < 19 else ():
                if "mva" not in {r[1] for r in con.execute(f"PRAGMA table_info({name})")}:  # tabela criada agora ja tem a coluna
                    con.execute(f"ALTER TABLE {name} ADD COLUMN mva REAL")
            con.execute(XVA)
            con.execute(TERMS)
            con.execute(f"PRAGMA user_version = {VERSION}")
        elif 1 <= v < VERSION:
            fail(f"{path}: banco da versao anterior. Rode xva_db.py load para atualiza-lo (nada e apagado)")
        elif v != VERSION:
            fail(f"{path}: banco de outra versao ({v}); esta e a {VERSION}. Apague-o e recarregue os CSVs")
    except sqlite3.DatabaseError as e:
        con.close()
        fail(f"{path}: {e}")
    except SystemExit:
        con.close()
        raise
    return con


# ---- conferencia ------------------------------------------------------------------
def levels(st, d, b):
    v = defaultdict(dict)
    for r in st.read("measures", d, b):
        v[r["netting_set"]][r["measure"]] = r["value"]
    return v


def load_sens(st, d, b):
    return {(r["netting_set"], r["kind"], r["factor"], r["bucket"]): (r["tenor"], [r[m] or 0.0 for m in VA]) for r in st.read("sensitivities", d, b)}


def unseen(levels, s, m):
    """D-1 gravado antes do MVA e D depois: o explain de D tem o MVA de D-1, mas nao ha com o que o comparar"""
    return m == "mva" and s in levels and m not in levels[s]


def check_day(d, b, prev_levels, now, prev_sens, moves, expl):
    worst = 0.0
    total = defaultdict(float)
    for r in expl:
        total[r["netting_set"], r["measure"]] += r["actual"]
    for s in set(prev_levels) | set(now):
        for m in VA:
            if unseen(prev_levels, s, m):
                continue
            a, z = prev_levels.get(s, {}).get(m, 0.0), now.get(s, {}).get(m, 0.0)
            if abs(a + total[s, m] - z) > 1e-6 * max(1.0, abs(a), abs(z)) + 1e-3:
                fail(f"{d}/{b}/{s}/{m}: D-1 {a} + efeitos {total[s, m]} != D {z}")
    pred, scale = defaultdict(float), defaultdict(float)
    by_factor = defaultdict(list)
    for (s, kind, f, k), (_, v) in prev_sens.items():
        by_factor[kind, f, k].append((s, v))
    for r in moves:
        for s, v in by_factor.get((r["kind"], r["factor"], r["bucket"]), ()):
            if r["netting_set"] and r["netting_set"] != s:
                continue
            f = r["factor"] if r["effect"] in ("delta", "funding") else ""
            for m, x in zip(VA, v):
                pred[s, r["effect"], f, m] += x * r["move"]
                scale[s, r["effect"], f, m] += abs(x * r["move"])
    for r in expl:
        if r["predicted"] is None or unseen(prev_levels, r["netting_set"], r["measure"]):
            continue
        k = (r["netting_set"], r["effect"], r["factor"] if r["effect"] in ("delta", "funding") else "", r["measure"])
        gap = abs(pred[k] - r["predicted"])
        if gap > 1e-6 * max(scale[k], 1.0):
            fail(f"{d}/{b}: previsto de {k}: {r['predicted']} no explain, {pred[k]} pelo armazenamento")
        worst = max(worst, gap / max(scale[k], 1.0))
    return worst


def check_files(d, b, prev_levels, now, prev_sens, m0, m1, files, expl, moves, schema):
    """Os arquivos do explain contra o que ja estava gravado. `m0`, `m1`: niveis de mercado de D-1 e de D."""
    zero, position, steps, rolled = dict.fromkeys(VA, 0.0), defaultdict(float), defaultdict(float), schema >= THETA
    move = {(r["kind"], r["factor"], r["bucket"]): r["move"] for r in moves}
    for r in expl:
        if r["effect"] in ("exits", "entries", "margin", "other"):
            position[r["netting_set"], r["measure"]] += r["actual"]
        else:
            steps[r["netting_set"], r["measure"], "time" if r["effect"] == "time" else "market" if r["effect"] in ("delta", "fixing", "vol") else ""] += r["actual"]
    hedge, scale = defaultdict(float), defaultdict(float)
    for (s, kind, f, k), (_, v) in prev_sens.items():
        if kind in ("curve", "spot", "future"):  # future: a curva futura da commodity, com os ativos
            a, z = m0[kind, f, k], m1[kind, f, k]
            size = move.get((kind, f, k), 0.0) if rolled else (z - a) * (100 / a if kind == "spot" else 1e4)
            kind = "curve" if kind == "curve" else "spot"
            for m, x in zip(VA, v):
                y = x * size
                hedge[s, m, kind] += y
                scale[s, m, kind] += abs(y)
    if {(r["netting_set"], r["measure"]) for r in files} != {(r["netting_set"], r["measure"]) for r in expl}:
        fail(f"{d}/{b}: explain_files e explain tem netting sets diferentes")
    for r in files:
        s, m = r["netting_set"], r["measure"]
        new = unseen(prev_levels, s, m)
        a, z = r["standard_prev"] if new else prev_levels.get(s, zero)[m], now.get(s, zero)[m]
        tol = 1e-6 * max(1.0, abs(a), abs(z)) + 1e-3
        if (r["theta"] is not None) != rolled:
            fail(f"{d}/{b}/{s}/{m}: explain_files {'sem' if rolled else 'com'} theta numa rodada de schema {schema}")
        more = [("theta - standard de D-1", r["theta"] - r["standard_prev"], steps[s, m, "time"], tol)] if rolled else []
        if rolled and m in ("cva", "dva"):  # os outros tambem dependem do funding, que a escada troca depois do credito
            more.append(("market - theta", r["market"] - r["theta"], steps[s, m, "market"], tol))
        hedges = () if new else (("hedges de DV01", r["hedge_dv01"], hedge[s, m, "curve"], 1e-6 * scale[s, m, "curve"] + 1e-3),
                                 ("hedges de ativos", r["hedge_spot"], hedge[s, m, "spot"], 1e-6 * scale[s, m, "spot"] + 1e-3))
        for what, x, y, eps in (*more, *hedges, ("standard de D-1", r["standard_prev"], a, tol), ("standard de D", r["standard"], z, tol),
                                ("standard - pos", r["standard"] - r["pos"], position[s, m], tol)):
            if abs(x - y) > eps:
                fail(f"{d}/{b}/{s}/{m}: {what} e {x} em explain_files, e {y} pelo resto do armazenamento")


def market_levels(st, d):
    return {(r["kind"], r["factor"], r["bucket"]): r["value"] for r in st.read("market", d, MARKET)}


def check_views(st, d, b):
    """Fluxos somam o MtM; XVA por periodo soma o XVA; o perfil de funding com as curvas do dia refaz o FVA."""
    schema = st.read("runs", d, b)[0]["schema"]
    if schema == 1:
        return
    pv, size, prof = defaultdict(float), defaultdict(float), defaultdict(float)
    for r in st.read("cashflows", d, b):
        pv[r["netting_set"]] += r["pv"]
        size[r["netting_set"]] += abs(r["pv"])
    for r in st.read("xva_profile", d, b):
        for m in VA:
            prof[r["netting_set"], m] += r[m] or 0.0
    for r in st.read("netting_sets", d, b):
        s = r["netting_set"]
        if abs(pv[s] - r["mtm"]) > 1e-8 * size[s] + 1e-2:
            fail(f"{d}/{b}/{s}: fluxos somam {pv[s]}, e o MtM e {r['mtm']}")
    for s, v in levels(st, d, b).items():
        for m in VA:
            if (m in v) != (m != "mva" or schema >= MVA):
                fail(f"{d}/{b}/{s}: medida {m} {'sobra' if m in v else 'falta'} numa rodada de schema {schema}")
            if m in v and abs(prof[s, m] - v[m]) > 1e-6 * abs(v[m]) + 1e-2:
                fail(f"{d}/{b}/{s}/{m}: XVA por periodo soma {prof[s, m]}, e o oficial e {v[m]}")
    if schema < 3:
        return
    import ftp  # ftp.py importa este modulo
    if schema >= VIEW_TABLES["default_jumps"]:
        rows, cva = defaultdict(list), {s: v["cva"] for s, v in levels(st, d, b).items()}
        for r in st.read("default_jumps", d, b):
            rows[r["netting_set"]].append(r)
        for s, v in cva.items():
            used = [r["cva"] for r in rows[s] if r["official"]]
            if len(used) != 1 or not any(r["jump"] == 0 for r in rows[s]) or abs(used[0] - v) > 1e-6 * abs(v) + 1e-2:
                fail(f"{d}/{b}/{s}: salto do dolar no default: a linha oficial tem CVA {used}, e o oficial e {v}")
    if schema >= VIEW_TABLES["capital"]:
        rows = {r["netting_set"]: r for r in st.read("capital", d, b)}
        if set(rows) != {r["netting_set"] for r in st.read("netting_sets", d, b)}:
            fail(f"{d}/{b}: capital nao tem uma linha por netting set")
        for s, r in rows.items():  # a diversificacao so reduz o capital de CVA
            if r["method"] not in ("addon", "epe", "none") or min(r[k] for k in ("ead", "k_ccr", "k_cva", "ccr", "cva")) < 0 or r["cva"] > r["cva_alone"] * (1 + 1e-9) + 1e-6:
                fail(f"{d}/{b}/{s}: capital invalido: {r}")
    now, have = ftp.today(st, d), ftp.profiles(st, d, b)
    for s, v in levels(st, d, b).items():
        x = ftp.fva(have.get(s, []), now)
        if abs(x[0] - x[1] - v["fva"]) > 1e-6 * (abs(x[0]) + abs(x[1])) + 1e-2:
            fail(f"{d}/{b}/{s}: perfil de funding da FVA {x[0] - x[1]}, e o oficial e {v['fva']}")


# ---- carga ------------------------------------------------------------------------
def insert(con, table, rows):
    if rows:
        con.executemany(f"INSERT INTO {table} VALUES ({','.join('?' * len(rows[0]))})", rows)
    return len(rows)


def digest(parts):
    h = hashlib.sha256()
    for name, data in parts:
        h.update(f"{name}\0{len(data)}\0".encode())
        h.update(data)
    return h.hexdigest()


def changed(con, kind, date, sha):
    r = con.execute("SELECT sha256 FROM loads WHERE kind = ? AND date = ?", (kind, date)).fetchone()
    return r is None or r[0] != sha


def loaded(con, kind, date, sha, rows):
    con.execute("INSERT OR REPLACE INTO loads VALUES (?,?,?,?,?)", (kind, date, sha, rows, datetime.now(timezone.utc).isoformat(timespec="seconds")))


def load_runs(con, st):
    new, rows = [], 0
    for d in st.dates:
        files = [((t, b), st.raw(t, d, b)) for t, b in st.tables(d)]  # le uma vez: o que confere e o que grava
        sha = digest((f"{t}/{b}", x) for (t, b), x in files)
        if not changed(con, "runs", d, sha):
            continue
        for t in SCHEMA:
            con.execute(f"DELETE FROM {t} WHERE date = ?", (d,))
        n = 0
        for (t, b), x in files:
            data = parse(t, x.decode("utf-8"), f"{t}/{d}/{b}")
            if t == "runs" and (len(data) != 1 or data[0][0] not in SCHEMAS):
                fail(f"{d}/{b}: esquema desconhecido")
            try:
                n += insert(con, t, [(d, b, i, *r) for i, r in enumerate(data)])
            except sqlite3.IntegrityError as e:
                fail(f"{t}/{d}/{b}: linha repetida ({e})")
        loaded(con, "runs", d, sha, n)
        new.append(d)
        rows += n
    return new, rows


def check_loaded(con, new):
    """Confere as datas novas e a seguinte a cada uma: refazer D sem refazer D+1 deixa o explain de D+1 velho."""
    db = Db(con)
    at = {d: i for i, d in enumerate(db.dates)}
    todo = sorted({i for d in new for i in (at[d], at[d] + 1) if i < len(db.dates)})
    checked, worst, warn = 0, 0.0, []
    for i in todo:
        d, before = db.dates[i], db.dates[i - 1] if i else None
        if before and (gone := set(db.parts[before]) - set(db.parts[d])):
            warn.append(f"{d}: sem {', '.join(sorted(gone))}, que havia em {before}; os totais de todas as carteiras ficam incompletos")
        shared = db.read("moves", d, MARKET)
        m0, m1 = market_levels(db, before) if before else {}, market_levels(db, d)
        for b in db.parts[d]:
            if d in new:
                check_views(db, d, b)
            prev = db.read("runs", d, b)[0]["previous_date"]
            if before is None or not prev:
                continue
            if prev != before or b not in db.parts[before]:
                fail(f"{d}/{b}: explain contra {prev}, mas a data anterior no banco e {before}")
            hint = "" if d in new else f" ({d} ja estava no banco: {before} foi refeita, refaca {d} tambem)"
            try:
                a, z, sens, expl = levels(db, before, b), levels(db, d, b), load_sens(db, before, b), db.read("explain", d, b)
                worst = max(worst, check_day(d, b, a, z, sens, shared + db.read("moves", d, b), expl))
                if files := db.read("explain_files", d, b):
                    check_files(d, b, a, z, sens, m0, m1, files, expl, shared, db.read("runs", d, b)[0]["schema"])
            except SystemExit as e:
                raise SystemExit(f"{e}{hint}") from None
            checked += 1
    return checked, worst, warn


def load_quotes(con, root):
    n = 0
    for folder in sorted((Path(root) / "quotes").glob("date=*")):
        d, files = folder.name[5:], []
        for q in sorted(folder.glob("Q*")):
            if (q / "events.jsonl").exists():
                files += [(q.name, p.name, p.read_bytes()) for p in (q / "events.jsonl", *sorted(q.glob("v*.json")))]
        sha = digest((f"{q}/{p}", x) for q, p, x in files)
        if not files or not changed(con, "quotes", d, sha):
            continue
        for t in QUOTE_TABLES:
            con.execute(f"DELETE FROM {t} WHERE date = ?", (d,))
        results = {(q, p): x for q, p, x in files if p != "events.jsonl"}
        rows = 0
        for q, p, x in files:
            if p != "events.jsonl":
                continue
            # so linhas inteiras: o servidor pode estar gravando a ultima
            ev = [json.loads(line) for line in x[:x.rfind(b"\n") + 1].decode("utf-8").splitlines()]
            if not ev:
                continue
            if next((e["type"] == "deleted" for e in reversed(ev) if e["type"] in ("deleted", "restored")), False):
                continue  # excluida pelo admin: os arquivos ficam, o banco nao a mostra
            r = ev[0]["request"]
            rows += insert(con, "quotes", [(d, q, r["set"], r["rating"], r["csa"] if isinstance(r["csa"], str) else json.dumps(r["csa"]), ev[0]["user"], r["note"], ev[0]["at"], r.get("client_fx_jump"))])
            rows += insert(con, "quote_trades", [(d, q, i, t["product"] if "legs" not in t else "swap " + " x ".join(l["kind"] for l in sorted(t["legs"], key=lambda l: -l["side"])), t["side"], t["notional"], t["maturity_days"], t["level"], t.get("tenor"), t.get("average_days"),
                                                  *((t.get("extinguisher") or {"joint": t.get("joint")}).get(c) for c in ("reference", "joint", "recovery", "fx_jump")), t.get("pair"), t.get("quantity"), t.get("fixed_fx"), t.get("level2"), t.get("barrier"), t.get("monitoring"))
                                                 for i, t in enumerate(r["trades"])])
            rows += insert(con, "quote_events", [(d, q, i, e["at"], e["type"], e["user"], e.get("version"), e.get("basis"), e.get("fva"),
                                                  e.get("model_mean"), e.get("reason") or e.get("error"), e.get("valid_until"),
                                                  json.dumps(e["adjust"], ensure_ascii=False) if e.get("adjust") else None, " ".join(e.get("premise", ())) or None)
                                                 for i, e in enumerate(ev)])
            for v in sorted({e["version"] for e in ev if e["type"] == "priced"}):
                o = json.loads(results[q, f"v{v}.json"])
                rows += insert(con, "quote_versions", [(d, q, v, o["rating"], *o["incremental"], o["fva"]["std_error"], o["mtm_new"], o["bp_value"])])
                rows += insert(con, "quote_percentiles", [(d, q, v, a, y) for a, y in zip(o["fva"]["levels"], o["fva"]["values"])])
        loaded(con, "quotes", d, sha, rows)
        n += 1
    return n


def load(store, path):
    st = Store(store)
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    created = not Path(path).exists()
    done = False
    try:
        with closing(connect(path, write=True)) as con:  # fechar sem COMMIT desfaz tudo
            new, rows = load_runs(con, st)
            checked, worst, warn = check_loaded(con, new)
            quotes = load_quotes(con, store)
            con.execute("COMMIT")
            done = True
    finally:
        if created and not done:
            Path(path).unlink(missing_ok=True)  # nao deixa um banco vazio para tras
    for w in warn:
        print(f"aviso: {w}")
    print(f"{path}: {len(new)} datas carregadas de {len(st.dates)} na pasta, {rows} linhas, {checked} explains conferidos (dif. {worst:.0e}); "
          f"cotacoes de {quotes} datas")


def info(path):
    with closing(connect(path)) as con:
        a, z, n = con.execute("SELECT min(date), max(date), count(DISTINCT date) FROM runs").fetchone()
        print(f"{path}: {n} datas, de {a} a {z}, {Path(path).stat().st_size / 1e6:.1f} MB")
        for t in (*SCHEMA, *QUOTE_TABLES):
            print(f"  {t:18}{con.execute(f'SELECT count(*) FROM {t}').fetchone()[0]:>10}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest="cmd", required=True)
    q = s.add_parser("load", help="CSV -> SQLite")
    q.add_argument("store")
    q.add_argument("--db", help="padrao: xva.db ao lado da pasta")
    s.add_parser("info", help="datas, tamanho e linhas").add_argument("db")
    a = p.parse_args()
    if a.cmd == "info":
        info(a.db)
    else:
        load(a.store, Path(a.db) if a.db else Path(a.store).resolve().parent / "xva.db")


if __name__ == "__main__":
    sys.exit(main())
