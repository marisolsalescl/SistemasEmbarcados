#!/usr/bin/env python3
"""
Gera um histórico simulado da geladeira de vacinas na tabela `leituras` do SQLite.

Usa o mesmo modelo do simulador do Node-RED (fuga de calor, porta, termostato com
histerese, regra de alarme e luz na câmara), com um registro a cada 10 s, e grava
os dias ANTERIORES à primeira leitura real que já estiver no banco.

Eventos incluídos para as consultas terem o que mostrar:
  - aberturas de porta mais frequentes de manhã, menos à tarde, raras à noite;
  - algumas aberturas longas (> 60 s);
  - uma falha de resfriamento de algumas horas (temperatura acima de 8 °C);
  - uma noite com a vedação ruim (luz com a porta fechada).

Uso:
  python3 scripts/gerar_historico.py                  # 7 dias
  python3 scripts/gerar_historico.py --dias 3
  python3 scripts/gerar_historico.py --forcar         # apaga o histórico simulado anterior
"""
import argparse
import math
import random
import sqlite3
import time
from datetime import datetime

# ---- constantes nomeadas (mesmas do simulador / firmware) ----
BANCO = "data/sqlite/leituras.db"
INTERVALO_REGISTRO_S = 10
K_FUGA = 0.0005           # 1/s
K_PORTA = 0.002           # 1/s
K_FRIO = 0.02             # °C/s
TMIN, TMAX = 2.0, 8.0
PORTA_LIMITE_S = 60
RUIDO_SENSOR = 0.1        # ± °C
RUIDO_LUZ = 0.05          # ± 5 %
LUZ_AMBIENTE_NOITE = 60
LUZ_AMBIENTE_DIA = 300
FRACAO_LUZ_PORTA = 0.8
LUZ_VEDACAO_RUIM = 25

# chance de abrir a porta por segundo, por turno
CHANCE_PORTA = {"manha": 1 / 1000, "tarde": 1 / 1600, "noite": 1 / 12000}   # ~22 / ~13 / ~4 por dia

CRIAR_TABELA = """
CREATE TABLE IF NOT EXISTS leituras (
  id        INTEGER PRIMARY KEY AUTOINCREMENT,
  ts        INTEGER NOT NULL,
  temp_int  REAL,
  luz       REAL,
  porta     INTEGER,
  rele      INTEGER,
  alarme    INTEGER
);
CREATE INDEX IF NOT EXISTS idx_leituras_ts ON leituras(ts);
"""


def turno(hora):
    if 7 <= hora < 13:
        return "manha"
    if 13 <= hora < 19:
        return "tarde"
    return "noite"


def gerar(inicio, fim, rng):
    """Simula de `inicio` a `fim` (segundos Unix) e devolve as linhas a gravar."""
    dias = (fim - inicio) / 86400
    # falha de resfriamento: um dia no meio do período, das 14 h às 17 h
    dia_falha = datetime.fromtimestamp(inicio + 86400 * max(1, int(dias * 0.4))).replace(hour=14, minute=0, second=0)
    falha = (dia_falha.timestamp(), dia_falha.timestamp() + 3 * 3600)
    # vedação ruim: outra noite, das 20 h às 22 h
    dia_ved = datetime.fromtimestamp(inicio + 86400 * max(1, int(dias * 0.7))).replace(hour=20, minute=0, second=0)
    vedacao = (dia_ved.timestamp(), dia_ved.timestamp() + 2 * 3600)

    temp, rele, porta, fecha_em, porta_desde = 5.0, 0, 0, 0, 0
    linhas = []
    t = inicio
    while t < fim:
        d = datetime.fromtimestamp(t)
        hora = d.hour + d.minute / 60

        # porta
        if not porta and rng.random() < CHANCE_PORTA[turno(d.hour)]:
            longa = rng.random() < 0.06
            porta, porta_desde = 1, t
            fecha_em = t + (rng.uniform(70, 180) if longa else rng.uniform(5, 50))
        if porta and t >= fecha_em:
            porta = 0

        # física
        t_amb = 28 + 2 * math.sin(2 * math.pi * (hora - 9) / 24)
        em_falha = falha[0] <= t < falha[1]
        delta = t_amb - temp
        frio = K_FRIO if (rele and not em_falha) else 0
        temp += K_FUGA * delta + K_PORTA * porta * delta - frio

        # termostato com histerese
        if temp >= TMAX - 1:
            rele = 1
        elif temp <= TMIN + 1:
            rele = 0

        # luz
        luz_sala = LUZ_AMBIENTE_NOITE + LUZ_AMBIENTE_DIA * max(0.0, math.sin(math.pi * (hora - 6) / 12))
        if porta:
            luz = luz_sala * FRACAO_LUZ_PORTA
        elif vedacao[0] <= t < vedacao[1]:
            luz = LUZ_VEDACAO_RUIM
        else:
            luz = 0.5

        # alarme
        aberta_s = t - porta_desde if porta else 0
        alarme = 1 if (temp < TMIN or temp > TMAX or aberta_s > PORTA_LIMITE_S) else 0

        if int(t) % INTERVALO_REGISTRO_S == 0:
            linhas.append((int(t),
                           round(temp + rng.uniform(-RUIDO_SENSOR, RUIDO_SENSOR), 1),
                           round(luz * (1 + rng.uniform(-RUIDO_LUZ, RUIDO_LUZ))),
                           porta, rele, alarme))
        t += 1
    return linhas, falha, vedacao


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dias", type=int, default=7)
    ap.add_argument("--forcar", action="store_true", help="apaga o histórico simulado anterior antes de gerar")
    ap.add_argument("--semente", type=int, default=42)
    args = ap.parse_args()

    con = sqlite3.connect(BANCO, timeout=30)
    con.executescript(CRIAR_TABELA)
    # guarda o intervalo gerado, para o --forcar saber exatamente o que apagar
    con.execute("CREATE TABLE IF NOT EXISTS historico_simulado (inicio INTEGER, fim INTEGER, gerado_em INTEGER)")

    anterior = con.execute("SELECT inicio, fim FROM historico_simulado").fetchall()
    if anterior and not args.forcar:
        print("Já existe histórico simulado no banco. Use --forcar para apagar e gerar de novo.")
        return
    for ini, fi in anterior:
        apagadas = con.execute("DELETE FROM leituras WHERE ts BETWEEN ? AND ?", (ini, fi)).rowcount
        print(f"apagadas {apagadas} linhas do histórico simulado anterior")
    con.execute("DELETE FROM historico_simulado")

    primeira_real = con.execute("SELECT MIN(ts) FROM leituras").fetchone()[0] or int(time.time())
    fim = primeira_real - INTERVALO_REGISTRO_S
    inicio = fim - args.dias * 86400
    linhas, falha, vedacao = gerar(inicio, fim, random.Random(args.semente))
    con.executemany("INSERT INTO leituras (ts, temp_int, luz, porta, rele, alarme) VALUES (?,?,?,?,?,?)", linhas)
    con.execute("INSERT INTO historico_simulado VALUES (?, ?, ?)", (inicio, fim, int(time.time())))
    con.commit()

    fmt = lambda s: datetime.fromtimestamp(s).strftime("%d/%m %H:%M")
    print(f"{len(linhas)} linhas gravadas, de {fmt(inicio)} a {fmt(fim)}")
    print(f"falha de resfriamento simulada: {fmt(falha[0])} a {fmt(falha[1])}")
    print(f"vedação ruim simulada:          {fmt(vedacao[0])} a {fmt(vedacao[1])}")
    con.close()


if __name__ == "__main__":
    main()
