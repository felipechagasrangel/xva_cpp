"""Demonstracao do portal, so com dados inventados e so neste computador.

    py tools/demo.py        monta out/demo (na primeira vez) e abre o portal

Mercado, carteiras, smile, moedas, commodities, CDS e betas sao os ilustrativos do repositorio, nunca data/mercado_*.txt.
"""
import argparse
import sqlite3
import subprocess
import sys
from contextlib import closing

import calculadora
import xva_db
import xva_portal
from xva_quotes import ROOT

DEMO, DAYS = ROOT / "out" / "demo", "11"
PFE_QUANTILE, PATHS = 0.95, 5000  # os padroes do motor: uma demonstracao montada com outros e refeita


def current(db):
    if not db.is_file():
        return False
    with closing(sqlite3.connect(f"{db.resolve().as_uri()}?mode=ro", uri=True)) as con:
        if con.execute("PRAGMA user_version").fetchone()[0] != xva_db.VERSION or con.execute("SELECT min(schema) FROM runs").fetchone()[0] != xva_db.SCHEMAS[-1]:
            return False  # de antes de uma mudanca de formato: remonta os dias, e as cotacoes ficam
        return set(con.execute("SELECT DISTINCT pfe_quantile, n_paths FROM runs")) == {(PFE_QUANTILE, PATHS)}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port", default="8760")
    p.add_argument("--calculadoras", default="1", help="quantas ligar; 0 deixa os pedidos esperando na fila")
    calculadora.spare_cores(p)
    a = p.parse_args()
    calculadora.keep_free(a)
    store, db = DEMO / "store", DEMO / "xva.db"
    if not current(db):  # as cotacoes ja feitas ficam
        print("Montando a demonstracao...", flush=True)
        exe = next((e for e in (ROOT / "build" / "Release" / "demo_carteiras.exe", ROOT / "build" / "demo_carteiras") if e.is_file()), None)
        if not exe:
            raise SystemExit("Falta compilar: cmake --build build --config Release")
        DEMO.mkdir(parents=True, exist_ok=True)
        subprocess.run([str(exe), "--store", str(store), "--days", DAYS, "--paths", str(PATHS)], check=True, stdout=subprocess.DEVNULL)
        xva_db.load(store, db)
    data = ROOT / "data"
    sys.argv = ["xva_portal.py", "--store", str(store), "--db", str(db), "--day", DAYS, "--market", "sintetico", "--port", a.port, "--calculadoras", a.calculadoras,
                *(x for k in ("currencies:moedas", "commodities:commodities", "smile:smile", "cds:cds", "betas:betas")
                  for x in ("--" + k.split(":")[0], str(data / f"{k.split(':')[1]}_ilustrativo.csv")))]
    return xva_portal.main()


if __name__ == "__main__":
    sys.exit(main())
