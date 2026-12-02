/*
 * =====================================================================
 *  Monitor de geladeira de vacinas - ESP32
 *  Projeto final de Sistemas Embarcados (POLI/UPE)
 * =====================================================================
 *  Mesmo contrato do simulador do Node-RED (simulador-geladeira.json):
 *
 *  MQTT (broker do ThingsBoard, porta 1884 do notebook, usuário = token)
 *    v1/devices/me/telemetry   {temp_int, luz, porta, rele, alarme}
 *                              a cada 10 s e na hora em que porta, relé
 *                              ou alarme mudam
 *    v1/devices/me/attributes  {tmin, tmax, modo}
 *                              ao conectar, quando mudam e a cada 60 s
 *    v1/devices/me/rpc/request/+   setRele / setValue  (true|false, vai p/ manual)
 *                                  getRele / getValue
 *                                  setAuto
 *                                  setPorta (true|false) / getPorta
 *
 *  Bluetooth LE (serviço UART da Nordic: nRF Connect ou Serial Bluetooth
 *  Terminal). Os mesmos comandos também funcionam pelo Monitor Serial.
 *    SET:TMAX=<n>  SET:TMIN=<n>      -> OK:TMAX=8   | ERR:VAL
 *    RELE:ON  RELE:OFF  RELE:AUTO    -> OK:RELE=ON
 *    PORTA:ABRIR  PORTA:FECHAR       -> OK:PORTA=ABERTA | OK:PORTA=FECHADA
 *    GET:TEMP  GET:LUZ  GET:STATUS   -> TEMP:INT=5.2 | LUZ=0 | STATUS:...
 *    qualquer outro                  -> ERR:CMD
 *
 *  Porta: fica aberta se o sensor (botão/reed) indicar aberta OU se ela
 *  foi aberta remotamente (BLE/RPC). Fechar remotamente só desfaz a
 *  abertura remota; se o botão estiver apertado, ela continua aberta.
 *
 *  Pinos
 *    GPIO 35  NTC 10k interno (ADC)        3V3 - NTC - pino - 10k - GND
 *    GPIO 34  LDR (ADC, % de luz)          3V3 - LDR - pino - 10k - GND
 *    GPIO 27  porta (INTERRUPÇÃO)          pino - reed/botão - GND (INPUT_PULLUP)
 *    GPIO 14  botão silenciar              pino - botão - GND (INPUT_PULLUP)
 *    GPIO 23  "relé" do resfriamento       LED no lugar do relé
 *    GPIO 19  buzzer ativo                 via NPN
 *    GPIO 25  servo SG90 da porta (PWM)    segue a porta: 0° fechada, 90° aberta
 *    GPIO 26  LED de status (PWM)          fixo = OK, "respirando" = alarme
 *
 *  Placa: ESP32 Dev Module | Partition Scheme: Huge APP (Wi-Fi + BLE não
 *  cabem na partição padrão). Bibliotecas: PubSubClient, ArduinoJson 7.
 * =====================================================================
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <math.h>

#include "secrets.h"

// ------------------------------ pinos ------------------------------
const int PINO_NTC       = 35;
const int PINO_LDR       = 34;
const int PINO_REED      = 27;
const int PINO_BOTAO     = 14;
const int PINO_RELE      = 23;
const int PINO_BUZZER    = 19;
const int PINO_SERVO     = 25;
const int PINO_LED       = 26;

// --------------------------- constantes ----------------------------
// Sensores
const float VCC_MV          = 3300.0;
const float R_FIXO_NTC      = 10000.0;   // resistor de baixo do divisor do NTC
const float NTC_R0          = 10000.0;   // resistência a 25 °C
const float NTC_BETA        = 3950.0;    // confira no datasheet / calibre
const float NTC_T0_K        = 298.15;    // 25 °C em kelvin
const float NTC_OFFSET_C    = 0.0;       // ajuste fino após calibrar com termômetro
// Luz em %: 0 % = tensão com o LDR tampado, 100 % = tensão com luz forte.
const float LUZ_MV_ESCURO   = 1446.0;    // mV com o LDR tampado
const float LUZ_MV_CLARO    = 3145.0;    // mV com a lanterna do celular
const int   AMOSTRAS_ADC    = 16;        // média de amostras por leitura

// Regras 
const float TMIN_PADRAO           = 20;
const float TMAX_PADRAO           = 25;
const float HISTERESE_C           = 1.0;     // liga em TMAX-1, desliga em TMIN+1
const uint32_t PORTA_LIMITE_MS    = 60UL * 1000;   // alarme de porta aberta
const uint32_t SILENCIO_MS        = 300UL * 1000;  // botão silencia o buzzer por 5 min

// Tempos
const uint32_t PERIODO_CONTROLE_MS   = 1000;    // lê sensores e aplica a lógica
const uint32_t PERIODO_TELEMETRIA_MS = 10000;
const uint32_t PERIODO_ATRIBUTOS_MS  = 60000;
const uint32_t PERIODO_MQTT_RETRY_MS = 5000;
const uint32_t PERIODO_LOG_MS        = 5000;
const uint32_t DEBOUNCE_REED_MS      = 30;
const uint32_t DEBOUNCE_BOTAO_MS     = 50;

// PWM
const int PWM_FREQ_LED  = 5000;
const int PWM_BITS      = 8;       // 0..255
const int LED_BRILHO_OK = 200;

// Servo da porta: PWM de 50 Hz, pulso de 0,5 ms (0°) a 2,4 ms (180°)
const int   SERVO_FREQ        = 50;
const int   SERVO_BITS        = 14;       // 0..16383 em um período de 20 ms
const int   SERVO_PULSO_MIN   = 500;      // µs em 0°
const int   SERVO_PULSO_MAX   = 2400;     // µs em 180°
const float SERVO_FECHADA     = 0;        // ângulo com a porta fechada
const float SERVO_ABERTA      = 90;       // ângulo com a porta aberta
const float SERVO_VELOCIDADE  = 120;      // graus por segundo (movimento suave)

// MQTT
const char* TOPICO_TELEMETRIA = "v1/devices/me/telemetry";
const char* TOPICO_ATRIBUTOS  = "v1/devices/me/attributes";
const char* TOPICO_RPC_REQ    = "v1/devices/me/rpc/request/+";
const char* PREFIXO_RPC_REQ   = "v1/devices/me/rpc/request/";
const char* PREFIXO_RPC_RESP  = "v1/devices/me/rpc/response/";

// BLE: serviço UART da Nordic (NUS)
#define BLE_NOME        "Geladeira-01"
#define UUID_SERVICO    "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define UUID_RX         "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"   // celular escreve
#define UUID_TX         "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"   // ESP32 notifica

// ----------------------------- estado ------------------------------
struct Estado {
  float    tempInt   = NAN;   // °C
  float    luz       = 0;     // % (0 = escuro, 100 = luz forte)
  bool     sensorOk  = false;
  int      porta     = 0;     // 0 fechada, 1 aberta (sensor OU remota)
  bool     portaFisica = false;  // o que o botão/reed indica
  bool     portaRemota = false;  // aberta por BLE ou RPC
  int      rele      = 0;     // 0 desligado, 1 ligado
  int      alarme    = 0;     // 0 normal, 1 em alarme
  int      buzzer    = 0;
  bool     modoAuto  = true;
  float    tmin      = TMIN_PADRAO;
  float    tmax      = TMAX_PADRAO;
  uint32_t portaDesdeMs   = 0;
  uint32_t silenciadoAteMs = 0;
  bool     silenciado     = false;
} g;

WiFiClient   wifiClient;
PubSubClient mqtt(wifiClient);
Preferences  prefs;

// Interrupção do reed: a ISR só marca a flag; o debounce é no loop()
volatile bool reedMudou = false;
void IRAM_ATTR isrReed() { reedMudou = true; }

// Comandos BLE chegam na task do Bluetooth; passam por uma fila
// para serem tratados no loop() (sem disputa pelo estado)
const int TAM_CMD = 64;
QueueHandle_t filaBle;
BLECharacteristic* txChar = nullptr;
BLEServer*         bleServer = nullptr;
volatile bool      bleConectado = false;
volatile uint16_t  bleConnId = 0;

bool atributosPendentes = true;   // publica tmin/tmax/modo na próxima chance

// =====================================================================
//  Sensores
// =====================================================================
float lerMilivolts(int pino) {
  uint32_t soma = 0;
  for (int i = 0; i < AMOSTRAS_ADC; i++) soma += analogReadMilliVolts(pino);
  return soma / (float)AMOSTRAS_ADC;
}

// NTC em cima (3V3) e resistor fixo embaixo: R_ntc = R_fixo * (Vcc - V) / V
float lerTemperatura(bool& ok) {
  float mv = lerMilivolts(PINO_NTC);
  // < 300 mV seria abaixo de ~-20 °C: na geladeira isso é NTC solto/desligado
  // (pino flutuando lê ~150 mV), não temperatura de verdade
  if (mv < 300 || mv > VCC_MV - 50) { ok = false; return NAN; }   // aberto ou em curto
  float rNtc = R_FIXO_NTC * (VCC_MV - mv) / mv;
  float invT = 1.0 / NTC_T0_K + log(rNtc / NTC_R0) / NTC_BETA;   // equação Beta
  ok = true;
  return (1.0 / invT) - 273.15 + NTC_OFFSET_C;
}

// LDR em cima (3V3): mais luz -> menos resistência -> mais tensão.
// Converte a tensão em % entre os pontos de calibração (escuro e claro).
float luzMv = 0;   // última tensão lida, mostrada no log para calibrar

float lerLuz() {
  luzMv = lerMilivolts(PINO_LDR);
  float pct = (luzMv - LUZ_MV_ESCURO) * 100.0 / (LUZ_MV_CLARO - LUZ_MV_ESCURO);
  return constrain(pct, 0.0f, 100.0f);
}

// Sensor da porta no GPIO 27 (INPUT_PULLUP: contato fechado = LOW).
//  - Botão no lugar do reed (PORTA_POR_BOTAO = true): apertado = porta ABERTA.
//  - Reed NA de verdade (false): porta fechada = ímã perto = contato fechado.
//    Aí um fio rompido lê HIGH = "aberta" e alarma (falha segura).
const bool PORTA_POR_BOTAO = true;   // mude para false quando instalar o reed

bool lerPorta() {
  bool contatoFechado = digitalRead(PINO_REED) == LOW;
  if (PORTA_POR_BOTAO) return contatoFechado;
  return !contatoFechado;
}

// Porta aberta = sensor indica aberta OU foi aberta remotamente
void atualizarPorta(uint32_t agora) {
  int p = (g.portaFisica || g.portaRemota) ? 1 : 0;
  if (p != g.porta) {
    g.porta = p;
    if (p) g.portaDesdeMs = agora;
    Serial.printf("[porta] %s%s\n", p ? "aberta" : "fechada",
                  g.portaRemota && !g.portaFisica ? " (remota)" : "");
  }
}

// =====================================================================
//  Configuração persistente (sobrevive a reset)
// =====================================================================
void carregarConfig() {
  prefs.begin("geladeira", true);
  g.tmin     = prefs.getFloat("tmin", TMIN_PADRAO);
  g.tmax     = prefs.getFloat("tmax", TMAX_PADRAO);
  g.modoAuto = prefs.getBool("auto", true);
  g.rele     = prefs.getBool("rele", false) ? 1 : 0;
  prefs.end();
  if (g.tmin >= g.tmax) { g.tmin = TMIN_PADRAO; g.tmax = TMAX_PADRAO; }
}

void salvarConfig() {
  prefs.begin("geladeira", false);
  prefs.putFloat("tmin", g.tmin);
  prefs.putFloat("tmax", g.tmax);
  prefs.putBool("auto", g.modoAuto);
  prefs.putBool("rele", g.rele == 1);
  prefs.end();
  atributosPendentes = true;
}

// =====================================================================
//  Lógica
// =====================================================================
void aplicarControle(uint32_t agora) {
  bool ok;
  float t = lerTemperatura(ok);
  g.sensorOk = ok;
  if (ok) g.tempInt = t;
  g.luz = lerLuz();

  // Termostato com histerese, só no modo automático
  if (g.modoAuto && g.sensorOk) {
    if (g.tempInt >= g.tmax - HISTERESE_C)      g.rele = 1;
    else if (g.tempInt <= g.tmin + HISTERESE_C) g.rele = 0;
  }

  // Alarme: fora da faixa, sensor com defeito ou porta aberta há mais de 60 s
  bool foraDaFaixa = !g.sensorOk || g.tempInt < g.tmin || g.tempInt > g.tmax;
  // Conta com sinal: quando a porta abre por BLE/RPC, portaDesdeMs pode ser
  // alguns ms MAIOR que "agora" (lido no início do loop). Sem sinal, a
  // diferença negativa vira ~4 bilhões e o alarme dispara por um instante.
  bool portaDemais = g.porta && (int32_t)(agora - g.portaDesdeMs) > (int32_t)PORTA_LIMITE_MS;
  g.alarme = (foraDaFaixa || portaDemais) ? 1 : 0;

  if (!g.alarme) g.silenciado = false;     // próximo alarme volta a apitar
  if (g.silenciado && (int32_t)(agora - g.silenciadoAteMs) >= 0) g.silenciado = false;
  g.buzzer = (g.alarme && !g.silenciado) ? 1 : 0;
}

// Ângulo (0..180°) -> duty do PWM de 50 Hz
uint32_t servoDuty(float angulo) {
  float pulsoUs = SERVO_PULSO_MIN + (SERVO_PULSO_MAX - SERVO_PULSO_MIN) * constrain(angulo, 0.0f, 180.0f) / 180.0;
  return (uint32_t)(pulsoUs * ((1 << SERVO_BITS) - 1) / (1000000.0 / SERVO_FREQ));
}

void atualizarSaidas(uint32_t agora) {
  digitalWrite(PINO_RELE, g.rele ? HIGH : LOW);
  digitalWrite(PINO_BUZZER, g.buzzer ? HIGH : LOW);

  // Servo da porta: anda até o ângulo da porta (aberta/fechada) aos poucos,
  // sem delay(), na velocidade SERVO_VELOCIDADE
  static float angulo = -1;
  static uint32_t ultimo = 0;
  float alvo = g.porta ? SERVO_ABERTA : SERVO_FECHADA;
  if (angulo < 0) angulo = alvo;                      // primeira vez: vai direto
  float passo = SERVO_VELOCIDADE * (agora - ultimo) / 1000.0;
  ultimo = agora;
  if (fabs(alvo - angulo) <= passo) angulo = alvo;
  else angulo += (alvo > angulo) ? passo : -passo;
  ledcWrite(PINO_SERVO, servoDuty(angulo));

  // LED de status: fixo quando OK; "respirando" (rampa de 2 s) no alarme
  int brilho = LED_BRILHO_OK;
  if (g.alarme) {
    uint32_t fase = agora % 2000;
    brilho = fase < 1000 ? map(fase, 0, 999, 0, 255) : map(fase, 1000, 1999, 255, 0);
  }
  ledcWrite(PINO_LED, brilho);
}

// =====================================================================
//  Entradas digitais
// =====================================================================
void tratarReed(uint32_t agora) {
  static bool esperando = false;
  static uint32_t desde = 0;
  if (reedMudou) { reedMudou = false; esperando = true; desde = agora; }
  if (esperando && agora - desde >= DEBOUNCE_REED_MS) {
    esperando = false;
    g.portaFisica = lerPorta();
    atualizarPorta(agora);
  }
}

void tratarBotao(uint32_t agora) {
  static int ultimoLido = HIGH, estavel = HIGH;
  static uint32_t mudouEm = 0;
  int lido = digitalRead(PINO_BOTAO);
  if (lido != ultimoLido) { ultimoLido = lido; mudouEm = agora; }
  if (agora - mudouEm >= DEBOUNCE_BOTAO_MS && lido != estavel) {
    estavel = lido;
    if (estavel == LOW && g.alarme) {          // apertou durante um alarme
      g.silenciado = true;
      g.silenciadoAteMs = agora + SILENCIO_MS;
      Serial.println("[botao] buzzer silenciado por 5 min");
    }
  }
}

// Abertura/fechamento remoto (BLE e RPC)
void portaRemota(bool abrir) {
  g.portaRemota = abrir;
  atualizarPorta(millis());
}

// =====================================================================
//  Protocolo de comandos (BLE e Serial)
// =====================================================================
String fmt(float v) {                      // 8.0 -> "8", 2.5 -> "2.5"
  if (v == (int)v) return String((int)v);
  return String(v, 1);
}

String tratarComando(String cmd) {
  cmd.trim();
  cmd.toUpperCase();

  if (cmd.startsWith("SET:TMAX=") || cmd.startsWith("SET:TMIN=")) {
    bool ehMax = cmd.charAt(6) == 'A';
    String num = cmd.substring(9);
    char* fim;
    float v = strtof(num.c_str(), &fim);
    if (num.length() == 0 || *fim != '\0') return "ERR:VAL";
    if (ehMax && v <= g.tmin)  return "ERR:VAL";
    if (!ehMax && v >= g.tmax) return "ERR:VAL";
    if (ehMax) g.tmax = v; else g.tmin = v;
    salvarConfig();
    return String(ehMax ? "OK:TMAX=" : "OK:TMIN=") + fmt(v);
  }
  if (cmd == "RELE:ON")   { g.modoAuto = false; g.rele = 1; salvarConfig(); return "OK:RELE=ON"; }
  if (cmd == "RELE:OFF")  { g.modoAuto = false; g.rele = 0; salvarConfig(); return "OK:RELE=OFF"; }
  if (cmd == "RELE:AUTO") { g.modoAuto = true;              salvarConfig(); return "OK:RELE=AUTO"; }
  if (cmd == "PORTA:ABRIR")  { portaRemota(true);  return "OK:PORTA=ABERTA"; }
  if (cmd == "PORTA:FECHAR") {
    portaRemota(false);
    return g.porta ? "OK:PORTA=ABERTA (sensor)" : "OK:PORTA=FECHADA";
  }
  if (cmd == "GET:TEMP")  return g.sensorOk ? "TEMP:INT=" + String(g.tempInt, 1) : "TEMP:INT=ERRO";
  if (cmd == "GET:LUZ")   return "LUZ=" + String((int)roundf(g.luz));
  if (cmd == "GET:STATUS") {
    return "STATUS:PORTA=" + String(g.porta) + ";RELE=" + String(g.rele) +
           ";ALARME=" + String(g.alarme) + ";LUZ=" + String((int)roundf(g.luz)) +
           ";MODO=" + (g.modoAuto ? "AUTO" : "MANUAL") +
           ";TMIN=" + fmt(g.tmin) + ";TMAX=" + fmt(g.tmax);
  }
  return "ERR:CMD";
}

// =====================================================================
//  Bluetooth LE
// =====================================================================
class ServidorCb : public BLEServerCallbacks {
  void onConnect(BLEServer* s, esp_ble_gatts_cb_param_t* param) override {
    bleConnId = param->connect.conn_id;
    bleConectado = true;
    Serial.println("[ble] celular conectado");
  }
  void onDisconnect(BLEServer* s) override {
    bleConectado = false;
    Serial.println("[ble] celular desconectado");
    BLEDevice::startAdvertising();          // volta a ficar visível
  }
};

class RxCb : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* c) override {
    auto v = c->getValue();
    char buf[TAM_CMD] = {0};
    size_t n = v.length() < TAM_CMD - 1 ? v.length() : TAM_CMD - 1;
    memcpy(buf, v.c_str(), n);
    xQueueSend(filaBle, buf, 0);           // não bloqueia a task do BLE
  }
};

void bleEnviar(const String& resp) {
  if (!bleConectado || !txChar) return;
  String s = resp + "\n";
  // Notificação cabe em (MTU - 3) bytes; manda em pedaços se precisar
  size_t mtu = bleServer->getPeerMTU(bleConnId);
  size_t pedaco = (mtu > 3 ? mtu - 3 : 20);
  for (size_t i = 0; i < s.length(); i += pedaco) {
    String parte = s.substring(i, i + pedaco);
    txChar->setValue((uint8_t*)parte.c_str(), parte.length());
    txChar->notify();
  }
}

void iniciarBle() {
  filaBle = xQueueCreate(8, TAM_CMD);
  BLEDevice::init(BLE_NOME);
  BLEDevice::setMTU(185);
  bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(new ServidorCb());
  BLEService* serv = bleServer->createService(UUID_SERVICO);

  txChar = serv->createCharacteristic(UUID_TX, BLECharacteristic::PROPERTY_NOTIFY);
  txChar->addDescriptor(new BLE2902());

  BLECharacteristic* rx = serv->createCharacteristic(
      UUID_RX, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new RxCb());

  serv->start();
  BLEAdvertising* adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(UUID_SERVICO);
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
  Serial.println("[ble] anunciando como " BLE_NOME);
}

void tratarComandosPendentes() {
  char buf[TAM_CMD];
  while (xQueueReceive(filaBle, buf, 0) == pdTRUE) {
    String resp = tratarComando(String(buf));
    Serial.printf("[ble] %s -> %s\n", buf, resp.c_str());
    bleEnviar(resp);
  }
  // Mesmo protocolo pelo Monitor Serial (útil para testar sem celular)
  static String linha;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (linha.length()) {
        Serial.printf("[serial] %s -> %s\n", linha.c_str(), tratarComando(linha).c_str());
        linha = "";
      }
    } else if (linha.length() < TAM_CMD) {
      linha += c;
    }
  }
}

// =====================================================================
//  MQTT / ThingsBoard
// =====================================================================
void publicarTelemetria() {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  if (g.sensorOk) doc["temp_int"] = roundf(g.tempInt * 10) / 10.0;
  else            doc["temp_int"] = nullptr;
  doc["luz"]    = (int)roundf(g.luz);
  doc["porta"]  = g.porta;
  doc["rele"]   = g.rele;
  doc["alarme"] = g.alarme;
  char buf[160];
  size_t n = serializeJson(doc, buf);
  mqtt.publish(TOPICO_TELEMETRIA, buf, n);
}

void publicarAtributos() {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["tmin"] = g.tmin;
  doc["tmax"] = g.tmax;
  doc["modo"] = g.modoAuto ? "auto" : "manual";
  char buf[96];
  size_t n = serializeJson(doc, buf);
  if (mqtt.publish(TOPICO_ATRIBUTOS, buf, n)) atributosPendentes = false;
}

bool ligar(JsonVariantConst p) {
  if (p.is<bool>()) return p.as<bool>();
  if (p.is<int>())  return p.as<int>() != 0;
  if (p.is<const char*>()) {
    String s = p.as<const char*>();
    s.toLowerCase();
    return s == "true" || s == "on" || s == "1";
  }
  return false;
}

void aoReceberMqtt(char* topico, byte* payload, unsigned int len) {
  if (strncmp(topico, PREFIXO_RPC_REQ, strlen(PREFIXO_RPC_REQ)) != 0) return;
  const char* id = topico + strlen(PREFIXO_RPC_REQ);

  JsonDocument pedido;
  if (deserializeJson(pedido, payload, len)) return;
  String metodo = pedido["method"] | "";

  JsonDocument resp;
  if (metodo == "setRele" || metodo == "setValue") {
    g.modoAuto = false;
    g.rele = ligar(pedido["params"]) ? 1 : 0;
    salvarConfig();
    resp.set(g.rele == 1);
  } else if (metodo == "getRele" || metodo == "getValue") {
    resp.set(g.rele == 1);
  } else if (metodo == "setAuto") {
    g.modoAuto = true;
    salvarConfig();
    resp["modo"] = "auto";
  } else if (metodo == "setPorta") {
    portaRemota(ligar(pedido["params"]));
    resp.set(g.porta == 1);
  } else if (metodo == "getPorta") {
    resp.set(g.porta == 1);
  } else {
    resp["erro"] = "metodo desconhecido: " + metodo;
  }

  char buf[96];
  size_t n = serializeJson(resp, buf);
  String topicoResp = String(PREFIXO_RPC_RESP) + id;
  mqtt.publish(topicoResp.c_str(), buf, n);
  Serial.printf("[rpc] %s -> %s\n", metodo.c_str(), buf);
  // O estado muda aqui; o loop() percebe e publica a telemetria na hora
}

// Reconexão sem travar o loop: uma tentativa a cada 5 s
void manterMqtt(uint32_t agora) {
  static uint32_t ultimaTentativa = 0;
  static bool estavaConectado = false;

  if (mqtt.connected()) { mqtt.loop(); return; }
  if (estavaConectado) { estavaConectado = false; Serial.println("[mqtt] caiu"); }
  if (WiFi.status() != WL_CONNECTED) return;          // o Wi-Fi reconecta sozinho
  if (agora - ultimaTentativa < PERIODO_MQTT_RETRY_MS && ultimaTentativa != 0) return;
  ultimaTentativa = agora;

  Serial.printf("[mqtt] conectando em %s:%d ... ", MQTT_HOST, MQTT_PORT);
  String clientId = "esp32-geladeira-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  if (mqtt.connect(clientId.c_str(), TB_TOKEN, nullptr)) {
    Serial.println("ok");
    estavaConectado = true;
    mqtt.subscribe(TOPICO_RPC_REQ);
    atributosPendentes = true;
    publicarTelemetria();
  } else {
    Serial.printf("falhou (estado %d)\n", mqtt.state());
  }
}

void aoMudarWifi(WiFiEvent_t ev) {
  if (ev == ARDUINO_EVENT_WIFI_STA_GOT_IP)
    Serial.printf("[wifi] conectado, IP %s\n", WiFi.localIP().toString().c_str());
  else if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    Serial.println("[wifi] desconectado, tentando de novo...");
}

// =====================================================================
//  setup / loop
// =====================================================================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Geladeira de vacinas - ESP32 ===");

  pinMode(PINO_RELE, OUTPUT);
  pinMode(PINO_BUZZER, OUTPUT);
  digitalWrite(PINO_BUZZER, LOW);
  pinMode(PINO_REED, INPUT_PULLUP);
  pinMode(PINO_BOTAO, INPUT_PULLUP);
  analogSetPinAttenuation(PINO_NTC, ADC_11db);
  analogSetPinAttenuation(PINO_LDR, ADC_11db);
  ledcAttach(PINO_SERVO, SERVO_FREQ, SERVO_BITS);
  ledcAttach(PINO_LED, PWM_FREQ_LED, PWM_BITS);

  carregarConfig();
  g.portaFisica = lerPorta();
  g.porta = g.portaFisica ? 1 : 0;
  if (g.porta) g.portaDesdeMs = millis();
  attachInterrupt(digitalPinToInterrupt(PINO_REED), isrReed, CHANGE);

  aplicarControle(millis());
  atualizarSaidas(millis());

  iniciarBle();

  WiFi.mode(WIFI_STA);
  WiFi.onEvent(aoMudarWifi);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(aoReceberMqtt);
  mqtt.setBufferSize(512);
  mqtt.setSocketTimeout(3);
}

void loop() {
  uint32_t agora = millis();
  static uint32_t tControle = 0, tTelemetria = 0, tAtributos = 0, tLog = 0;
  static int portaAnt = -1, releAnt = -1, alarmeAnt = -1;

  // Entradas e comandos: rodam a cada volta
  tratarReed(agora);
  tratarBotao(agora);
  tratarComandosPendentes();
  manterMqtt(agora);

  // Sensores + lógica a 1 Hz (porta e comandos não esperam por isso)
  if (agora - tControle >= PERIODO_CONTROLE_MS) {
    tControle = agora;
    aplicarControle(agora);
  }
  atualizarSaidas(agora);   // servo e LED se movem suave, por isso a cada volta

  // Telemetria a cada 10 s OU na hora em que porta, relé ou alarme mudam
  bool mudou = g.porta != portaAnt || g.rele != releAnt || g.alarme != alarmeAnt;
  if (mudou || agora - tTelemetria >= PERIODO_TELEMETRIA_MS) {
    // O alarme de porta depende do tempo; reavalia antes de publicar a mudança
    if (mudou) aplicarControle(agora);
    portaAnt = g.porta; releAnt = g.rele; alarmeAnt = g.alarme;
    tTelemetria = agora;
    publicarTelemetria();
  }

  if (atributosPendentes || agora - tAtributos >= PERIODO_ATRIBUTOS_MS) {
    tAtributos = agora;
    publicarAtributos();
  }

  if (agora - tLog >= PERIODO_LOG_MS) {
    tLog = agora;
    Serial.printf("[estado] %s °C | luz %d %% (%d mV) | porta %s%s | rele %d (%s) | alarme %d%s | wifi %s | mqtt %s\n",
                  g.sensorOk ? String(g.tempInt, 1).c_str() : "ERRO", (int)roundf(g.luz), (int)luzMv,
                  g.porta ? "aberta" : "fechada", g.portaRemota ? " (remota)" : "",
                  g.rele, g.modoAuto ? "auto" : "manual",
                  g.alarme, g.silenciado ? " (silenciado)" : "",
                  WiFi.status() == WL_CONNECTED ? "ok" : "--", mqtt.connected() ? "ok" : "--");
  }
}
