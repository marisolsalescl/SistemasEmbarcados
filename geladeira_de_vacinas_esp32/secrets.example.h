// Copie este arquivo para "secrets.h" e preencha com os seus dados.
// O secrets.h não vai para o repositório (ponha no .gitignore).
#pragma once

#define WIFI_SSID   "nome-da-rede"
#define WIFI_PASS   "senha-da-rede"

// IP do notebook na mesma rede do ESP32 (ipconfig > Wi-Fi > IPv4).
// Não use "localhost": para o ESP32, localhost é ele mesmo.
#define MQTT_HOST   "192.168.0.10"
#define MQTT_PORT   1884            // MQTT do ThingsBoard exposto no host (1883 é dentro do Docker)

// Access token do device geladeira-01 (ThingsBoard > Devices > Copy access token)
#define TB_TOKEN    "COLE_O_TOKEN_AQUI"
