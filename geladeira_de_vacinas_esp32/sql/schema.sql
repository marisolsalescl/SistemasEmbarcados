-- =====================================================================
-- Banco do Monitor Inteligente para Geladeira de Vacinas (SQLite)
-- Arquivo: data/sqlite/leituras.db
-- Quem grava: Node-RED (fluxo "Banco de dados"), a partir da telemetria
--             encaminhada pelo ThingsBoard (nó REST API Call da Root Rule Chain).
-- Quem lê:    Grafana (plugin frser-sqlite-datasource, somente leitura).
-- =====================================================================

CREATE TABLE IF NOT EXISTS leituras (
  id        INTEGER PRIMARY KEY AUTOINCREMENT, -- identificador da leitura
  ts        INTEGER NOT NULL,                  -- instante da leitura, em segundos Unix (UTC)
  temp_int  REAL,                              -- temperatura dentro da câmara, em °C (NTC 10k, GPIO 35); NULL = sensor desligado
  luz       REAL,                              -- luminosidade dentro da câmara, em % (LDR, GPIO 34; 0 = escuro, 100 = luz forte)
  porta     INTEGER,                           -- 0 = fechada, 1 = aberta (botão/reed no GPIO 27, ou abertura remota)
  rele      INTEGER,                           -- 0 = resfriamento desligado, 1 = ligado (LED no GPIO 23)
  alarme    INTEGER                            -- 0 = normal, 1 = em alarme (fora de TMIN–TMAX, sensor desligado ou porta aberta > 60 s)
);

-- Todas as consultas filtram por intervalo de tempo: o índice em ts as deixa rápidas.
CREATE INDEX IF NOT EXISTS idx_leituras_ts ON leituras(ts);
