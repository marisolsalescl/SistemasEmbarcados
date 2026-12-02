-- =====================================================================
-- Consultas úteis sobre a tabela leituras (SQLite)
--
-- Como rodar no terminal (dentro da pasta do projeto):
--     sqlite3 -header -column data/sqlite/leituras.db < sql/consultas.sql
--
-- Todas usam os últimos 7 dias:   WHERE ts >= strftime('%s', 'now', '-7 days')
-- No Grafana, essa linha vira:    WHERE ts BETWEEN $__from / 1000 AND $__to / 1000
-- ($__from e $__to são o intervalo do seletor de tempo, em milissegundos).
--
-- Horário: o banco guarda UTC; '-3 hours' converte para o horário de Recife
-- (sem horário de verão). Cada leitura representa 10 s de operação.
-- =====================================================================


-- 1) Tempo fora da faixa por dia
--    Minutos por dia com a temperatura interna abaixo de 2 °C ou acima de 8 °C.
SELECT strftime('%d/%m', ts, 'unixepoch', '-3 hours') AS dia,
       ROUND(SUM(CASE WHEN temp_int < 2 OR temp_int > 8 THEN 10 ELSE 0 END) / 60.0, 1) AS minutos_fora
FROM leituras
WHERE ts >= strftime('%s', 'now', '-7 days')
GROUP BY date(ts, 'unixepoch', '-3 hours')
ORDER BY MIN(ts);


-- 2) Aberturas de porta por turno
--    Uma abertura é a passagem da porta de 0 (fechada) para 1 (aberta);
--    LAG() compara cada leitura com a anterior.
WITH mudancas AS (
  SELECT ts, porta, LAG(porta) OVER (ORDER BY ts) AS anterior
  FROM leituras
  WHERE ts >= strftime('%s', 'now', '-7 days')
),
aberturas AS (
  SELECT CAST(strftime('%H', ts, 'unixepoch', '-3 hours') AS INTEGER) AS hora
  FROM mudancas
  WHERE porta = 1 AND anterior = 0
)
SELECT CASE WHEN hora BETWEEN 7 AND 12  THEN 'Manhã (7h-13h)'
            WHEN hora BETWEEN 13 AND 18 THEN 'Tarde (13h-19h)'
            ELSE 'Noite (19h-7h)' END AS turno,
       COUNT(*) AS aberturas
FROM aberturas
GROUP BY turno
ORDER BY MIN(CASE WHEN hora BETWEEN 7 AND 12 THEN 1 WHEN hora BETWEEN 13 AND 18 THEN 2 ELSE 3 END);


-- 3) Temperatura mínima, média e máxima por dia
SELECT strftime('%d/%m', ts, 'unixepoch', '-3 hours') AS dia,
       ROUND(MIN(temp_int), 1) AS minima,
       ROUND(AVG(temp_int), 1) AS media,
       ROUND(MAX(temp_int), 1) AS maxima
FROM leituras
WHERE ts >= strftime('%s', 'now', '-7 days')
GROUP BY date(ts, 'unixepoch', '-3 hours')
ORDER BY MIN(ts);


-- 4) Tempo com luz na câmara por dia (bônus, sensor LDR)
--    Minutos por dia com mais de 20 % de luz dentro da câmara (mesmo limite do
--    alarme "Luz com porta fechada" no ThingsBoard): porta aberta ou vedação ruim.
--    Importante para vacinas fotossensíveis.
--    Obs.: o histórico simulado de 23–30/11 foi gerado em lux; o limite em %
--    vale para as leituras do ESP32 real.
SELECT strftime('%d/%m', ts, 'unixepoch', '-3 hours') AS dia,
       ROUND(SUM(CASE WHEN luz > 20 THEN 10 ELSE 0 END) / 60.0, 1) AS minutos_com_luz
FROM leituras
WHERE ts >= strftime('%s', 'now', '-7 days')
GROUP BY date(ts, 'unixepoch', '-3 hours')
ORDER BY MIN(ts);


-- 5) Histórico para gráfico: média da temperatura a cada 5 minutos
--    (usada no painel de linha do Grafana; aqui, só as 12 últimas)
SELECT datetime((ts / 300) * 300, 'unixepoch', '-3 hours') AS horario,
       ROUND(AVG(temp_int), 1) AS temperatura
FROM leituras
WHERE ts >= strftime('%s', 'now', '-7 days')
GROUP BY (ts / 300)
ORDER BY (ts / 300) DESC
LIMIT 12;
