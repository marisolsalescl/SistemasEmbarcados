# Monitor IoT para geladeira de vacinas

Projeto final de **Sistemas Embarcados e Prototipação** (POLI/UPE, 2026.2, Prof. Emmanuel Andrade).

Um ESP32 vigia a temperatura, a luminosidade e a porta de uma geladeira de vacinas, aciona o resfriamento, dispara alarmes locais e avisa pelo celular (Bluetooth) e pela nuvem local (ThingsBoard). Cada leitura é guardada em SQLite e mostrada no Grafana.

- **Problema:** vacinas precisam ficar entre 2 e 8 °C. Uma porta mal fechada ou uma falha no resfriamento pode estragar o estoque sem ninguém perceber, e algumas vacinas também são sensíveis à luz.
- **Usuário:** o técnico de enfermagem responsável pela sala de vacinas de uma UBS.

**Integrantes:** José Lucas, Marisol Sales

## Arquitetura

```mermaid
flowchart LR
    cel[Celular<br/>app BLE] <-->|BLE| esp[ESP32<br/>sensores e lógica local]
    esp <-->|MQTT 1884| tb[ThingsBoard<br/>alarmes, RPC, painel]
    tb -->|REST POST /leituras| nr[Node-RED]
    nr -->|INSERT| db[(SQLite<br/>leituras.db)]
    db -->|SQL| gf[Grafana<br/>histórico]
```

ThingsBoard, Node-RED e Grafana rodam em Docker (WSL, `docker-compose.yml`). A decisão crítica fica no ESP32: se a rede cair, o resfriamento e o alarme local continuam funcionando.

## Estrutura do repositório

| Caminho | Conteúdo |
|---|---|
| `geladeira_de_vacinas_esp32.ino` | Firmware principal do ESP32 |
| `secrets.example.h` | Modelo das credenciais do firmware (copie para `secrets.h`) |
| `docker-compose.yml` | ThingsBoard 4.4, Postgres, Node-RED e Grafana |
| `.env.example` | Modelo das senhas do Docker (copie para `.env`) |
| `nodered/banco-de-dados.json` | Fluxo que recebe as leituras do ThingsBoard e grava no SQLite |
| `nodered/simulador-geladeira.json` | Simulador do ESP32 (mesmo contrato MQTT/BLE), para testar sem a placa |
| `sql/schema.sql` | Criação da tabela `leituras` |
| `sql/consultas.sql` | Consultas SQL sobre o histórico |
| `scripts/gerar_historico.py` | Gera 7 dias de histórico simulado no SQLite |
| `grafana/dashboard-geladeira.json` | Export do painel do Grafana |
| `thingsboard/` | Exports do ThingsBoard: dashboard, Root Rule Chain e perfil do device |

## Hardware

Placa **ESP32 DevKit**. As entradas analógicas usam só o ADC1 (GPIO 32–39), que funciona com o Wi-Fi ligado, e nenhum *strapping pin* é usado.

| Componente | Pino | Tipo | Função |
|---|---|---|---|
| Botão da porta (representa um reed switch) | GPIO 27 | Entrada digital, **interrupção** | Porta aberta ou fechada |
| Botão silenciar | GPIO 14 | Entrada digital | Cala o buzzer por 5 min |
| LED do relé | GPIO 23 | Saída digital | Resfriamento ligado |
| Buzzer ativo (via NPN) | GPIO 19 | Saída digital | Alarme sonoro local |
| NTC 10 kΩ (β ≈ 3950) | GPIO 35 | Entrada ADC | Temperatura interna (°C) |
| LDR | GPIO 34 | Entrada ADC | Luz na câmara (%) |
| LED de alarme | GPIO 26 | Saída PWM (5 kHz) | Fixo = normal, brilho variando = alarme |
| Servo SG90 | GPIO 25 | Saída PWM (50 Hz) | Trava/abertura da porta (0° fechada, 90° aberta) |

### Esquema de ligação

```
3V3 ── NTC 10k ──┬── GPIO 35          3V3 ── LDR ──┬── GPIO 34
                 └── 10k ── GND                     └── 10k ── GND

GPIO 27 ── botão da porta ── GND      (INPUT_PULLUP)
GPIO 14 ── botão silenciar ── GND     (INPUT_PULLUP)

GPIO 23 ── 220 Ω ── LED do relé ── GND
GPIO 26 ── 220 Ω ── LED de alarme ── GND
GPIO 19 ── 1 kΩ ── base do NPN (BC547); coletor ── buzzer (−); buzzer (+) ── 5 V; emissor ── GND

Servo SG90: marrom ── GND · vermelho ── 5 V (VIN) · laranja ── GPIO 25
```

Os divisores do NTC e do LDR são ligados no **3V3**, nunca no 5 V: nenhum pino do ESP32 aceita 5 V. [Inserir aqui a imagem do esquema elétrico.]

## Firmware

Arduino-ESP32 3.3, bibliotecas **PubSubClient** e **ArduinoJson 7**. Sem `delay()` no laço principal.

- **Termostato com histerese:** no modo automático, liga o resfriamento em TMAX − 1 °C e desliga em TMIN + 1 °C.
- **Alarme local:** temperatura fora de TMIN–TMAX, NTC desligado ou porta aberta há mais de 60 s → buzzer e LED de alarme variando o brilho. O botão silencia o buzzer por 5 min.
- **Porta:** lida por interrupção (a ISR só marca uma flag; o *debounce* é no laço). Abre também remotamente, e o servo acompanha o estado.
- **Leituras analógicas:** média de 16 amostras. Temperatura pela equação Beta; luz em % entre dois pontos calibrados. Abaixo de 300 mV no NTC = sensor desligado.
- **Rede:** Wi-Fi com reconexão automática; MQTT tenta de novo a cada 5 s, sem travar o laço.
- **Persistência:** TMIN, TMAX, modo e relé ficam na flash e sobrevivem a um reset.

### Protocolo Bluetooth (BLE, serviço UART da Nordic)

O celular escreve na característica RX (`6E400002-…`) e recebe a resposta por notificação na TX (`6E400003-…`). Testado com o app Serial Bluetooth Terminal. Os mesmos comandos funcionam pelo Monitor Serial (115200, fim de linha "New Line").

| Comando | Resposta | Tipo |
|---|---|---|
| `SET:TMAX=<n>` / `SET:TMIN=<n>` | `OK:TMAX=8` ou `ERR:VAL` se TMIN ≥ TMAX | Altera configuração |
| `RELE:ON` / `RELE:OFF` | `OK:RELE=ON` / `OK:RELE=OFF` (modo manual) | Altera saída |
| `RELE:AUTO` | `OK:RELE=AUTO` | Altera configuração |
| `PORTA:ABRIR` / `PORTA:FECHAR` | `OK:PORTA=ABERTA` / `OK:PORTA=FECHADA` | Altera saída |
| `GET:TEMP` | `TEMP:INT=5.2` ou `TEMP:INT=ERRO` | Consulta |
| `GET:LUZ` | `LUZ=3` | Consulta |
| `GET:STATUS` | `STATUS:PORTA=0;RELE=1;ALARME=0;LUZ=3;MODO=AUTO;TMIN=2;TMAX=8` | Consulta |
| qualquer outro | `ERR:CMD` | Erro |

### Tópicos MQTT (broker do ThingsBoard; usuário = access token do device)

| Tópico | Sentido | Conteúdo |
|---|---|---|
| `v1/devices/me/telemetry` | ESP32 → ThingsBoard | `{temp_int, luz, porta, rele, alarme}` a cada 10 s e quando porta, relé ou alarme mudam |
| `v1/devices/me/attributes` | ESP32 → ThingsBoard | `{tmin, tmax, modo}` ao conectar, quando mudam e a cada 60 s |
| `v1/devices/me/rpc/request/+` | ThingsBoard → ESP32 | `setRele`, `getRele`, `setAuto`, `setPorta`, `getPorta` |
| `v1/devices/me/rpc/response/<id>` | ESP32 → ThingsBoard | Resposta de cada RPC |

Exemplo de telemetria: `{"temp_int":5.2,"luz":3,"porta":0,"rele":1,"alarme":0}`

## ThingsBoard

Device `geladeira-01`, perfil "Geladeira de Vacinas".

| Alarme | Disparo | Limpeza | Severidade |
|---|---|---|---|
| Temperatura fora da faixa | `temp_int < tmin` ou `> tmax` (atributos enviados pelo ESP32) | volta para dentro da faixa | Crítico |
| Porta aberta há mais de 60 s | `porta = 1` por 60 s | `porta = 0` | Maior |
| Luz com porta fechada (vedação ruim) | `luz > 20 %` e `porta = 0` por 30 s | `luz < 20 %` | Aviso |

O painel tem dois controles RPC: resfriamento (`setRele`) e abertura da porta (`setPorta`). Um nó **REST API Call** na Root Rule Chain encaminha cada telemetria ao Node-RED.

## Banco de dados

SQLite em `data/sqlite/leituras.db`, gravado pelo Node-RED e lido pelo Grafana.

| Coluna | Tipo | Descrição |
|---|---|---|
| `id` | INTEGER | Chave primária, autoincremento |
| `ts` | INTEGER | Instante em segundos Unix (UTC), com índice |
| `temp_int` | REAL | Temperatura interna, °C |
| `luz` | REAL | Luminosidade na câmara, % |
| `porta` | INTEGER | 0 = fechada, 1 = aberta |
| `rele` | INTEGER | 0 = desligado, 1 = ligado |
| `alarme` | INTEGER | 0 = normal, 1 = em alarme |

Consultas em `sql/consultas.sql`: minutos fora da faixa por dia, aberturas de porta por turno, mínima/média/máxima por dia, tempo com luz na câmara e média a cada 5 min. Para rodar:

```bash
sqlite3 -header -column data/sqlite/leituras.db < sql/consultas.sql
```

## Como reproduzir

### 1. Servidor (Docker no WSL/Linux)

```bash
cp .env.example .env          # preencha as senhas
mkdir -p data/sqlite
docker compose up -d
```

| Serviço | Endereço |
|---|---|
| ThingsBoard | http://localhost:8080 (MQTT na porta **1884** do host) |
| Node-RED | http://localhost:1881 |
| Grafana | http://localhost:3000 |

### 2. ThingsBoard

1. Importe o perfil `thingsboard/perfil_geladeira_de_vacinas.json` (Perfis → Perfis de dispositivo → importar).
2. Crie o device `geladeira-01` com esse perfil e copie o **access token**.
3. Importe os três alarmes de `thingsboard/alarmes/` na aba **Regras de alarme** do device.
4. Importe `thingsboard/root_rule_chain.json` (Cadeias de regras → importar) e marque-a como raiz. Ela já traz o nó **REST API Call** que faz `POST http://node-red:1880/leituras?ts=${ts}&device=${deviceName}`.
5. Importe `thingsboard/dashboard_geladeira_de_vacinas.json` (Dashboards → importar). O dashboard aponta para o ID do device original: abra o dashboard → modo de edição → **Aliases de entidade** → alias **Geladeira** → escolha o seu `geladeira-01`.

### 3. Node-RED

Em http://localhost:1881 → menu ☰ → **Import** → selecione `nodered/banco-de-dados.json` → **Deploy**. Ele cria a tabela no SQLite ao iniciar. Para testar sem a placa, importe também `nodered/simulador-geladeira.json` e informe o token do device no nó do broker. **Desative o simulador quando o ESP32 estiver ligado** (os dois usam o mesmo token).

### 4. Grafana

Instale a fonte de dados SQLite (já pré-instalada pelo compose) apontando para `/data/sqlite/leituras.db` e importe `grafana/dashboard-geladeira.json` (Dashboards → New → Import). Opcional: `python3 scripts/gerar_historico.py` gera 7 dias de dados simulados.

### 5. Firmware

1. Copie `secrets.example.h` para `secrets.h` e preencha Wi-Fi, IP do computador (`MQTT_HOST`), porta `1884` e o token do device.
2. No Arduino IDE: placa **ESP32 Dev Module** e **Tools → Partition Scheme → Huge APP** (Wi-Fi + BLE não cabem na partição padrão).
3. Instale as bibliotecas PubSubClient e ArduinoJson e grave.
4. Se aparecer "Wrong boot mode", segure o botão **BOOT** durante o `Connecting...`.

**Calibração:** as constantes ficam no topo de `geladeira_de_vacinas_esp32.ino`. Para a luz, anote no Monitor Serial a tensão do LDR tampado e sob uma lanterna e coloque em `LUZ_MV_ESCURO` e `LUZ_MV_CLARO`. Para a temperatura, compare com um termômetro de referência e ajuste `NTC_BETA` e `NTC_OFFSET_C`.

## Créditos

Partes da configuração do ThingsBoard e do MQTT partiram do material das aulas da disciplina (tutorial do ThingsBoard local para a aula de MQTT com ESP32).
