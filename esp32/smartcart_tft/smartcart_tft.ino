/*
 * SmartCart — display do total no ESP32 + TFT ST7789 1.14"
 *
 * Fluxo:
 *   Site (celular) publica o total → broker HiveMQ → este ESP32 desenha no TFT
 *
 * Bibliotecas (Arduino Library Manager):
 *   - PubSubClient (Nick O'Leary)
 *   - Adafruit GFX Library
 *   - Adafruit ST7789 Library
 *   - Adafruit BusIO (dependência da ST7789)
 *
 * Placa: ESP32 Dev Module
 * Display: TFT IPS 1.14" ST7789 — 135 x 240 px (RGB, 240 linhas)
 *
 * Ligações (módulo SPI com pinos VCC/GND/SCL/SDA/RES/DC/CS/BLK):
 *   TFT VCC  -> 3.3V
 *   TFT GND  -> GND
 *   TFT SCL  -> GPIO 18  (SCK / CLK)
 *   TFT SDA  -> GPIO 23  (MOSI / DIN)
 *   TFT RES  -> GPIO 17  (RST)
 *   TFT DC   -> GPIO 16  (RS)
 *   TFT CS   -> GPIO 5
 *   TFT BLK  -> GPIO 4   (backlight; ou 3.3V fixo se o módulo não tiver BLK)
 *
 * Observação: este painel é RETANGULAR (não redondo). A UI usa 240x135
 * em paisagem para o valor caber grande; troque TFT_ROTATION para 0 se
 * preferir retrato 135x240.
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>
#include <cstring>
#include <math.h>

// ========== AJUSTE AQUI ==========
const char* WIFI_SSID       = "SUA_REDE_WIFI";
const char* WIFI_SENHA      = "SUA_SENHA_WIFI";
const char* CODIGO_CARRINHO = "demo"; // MESMO código do site

const char* MQTT_HOST = "broker.hivemq.com";
const uint16_t MQTT_PORT = 1883;

// 0 ou 2 = retrato 135x240 | 1 ou 3 = paisagem 240x135 (recomendado)
#define TFT_ROTATION 1
// =================================

#define TFT_CS   5
#define TFT_DC   16
#define TFT_RST  17
#define TFT_BL   4

// Dimensões nativas do painel ST7789 1.14"
#define PAINEL_W 135
#define PAINEL_H 240

#define COR_FUNDO     0x10A3  // azul-noite (#152447-ish)
#define COR_HEADER    0x2A57  // azul marca
#define COR_BRANCO    0xFFFF
#define COR_AMARELO   0xFE60  // accent scanner
#define COR_CIANO     0x7D7C
#define COR_VERMELHO  0xF800
#define COR_LILAS     0x9CDF  // periwinkle do ícone
#define COR_CINZA     0xAD55
#define COR_CINZA_ESC 0x528A

Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_RST);
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

float totalAtual = 0.0f;
int   itensAtual = 0;
bool  mqttOk = false;
bool  wifiOk = false;

int telaW = 240;
int telaH = 135;

char topicoTotal[80];
char topicoItens[80];

unsigned long ultimoWifiMs = 0;
unsigned long ultimoMqttMs = 0;

void atualizarGeometria() {
  if (TFT_ROTATION == 0 || TFT_ROTATION == 2) {
    telaW = PAINEL_W;
    telaH = PAINEL_H;
  } else {
    telaW = PAINEL_H;
    telaH = PAINEL_W;
  }
}

void formatarReais(float valor, char* saida, size_t tam) {
  if (valor < 0) valor = 0;
  long centavosTotais = (long)(valor * 100.0f + 0.5f);
  long reais = centavosTotais / 100;
  int centavos = (int)(centavosTotais % 100);
  snprintf(saida, tam, "R$ %ld,%02d", reais, centavos);
}

int larguraTexto(const char* texto, uint8_t tamanho) {
  return (int)strlen(texto) * 6 * (int)tamanho;
}

int alturaTexto(uint8_t tamanho) {
  return 8 * (int)tamanho;
}

void textoEm(int x, int y, const char* texto, uint8_t tamanho, uint16_t cor) {
  tft.setTextSize(tamanho);
  tft.setTextColor(cor);
  tft.setCursor(x, y);
  tft.print(texto);
}

void textoCentralizado(const char* texto, int y, uint8_t tamanho, uint16_t cor) {
  int x = (telaW - larguraTexto(texto, tamanho)) / 2;
  if (x < 2) x = 2;
  textoEm(x, y, texto, tamanho, cor);
}

uint8_t tamanhoQueCabe(const char* texto, int larguraMax, uint8_t maxSize) {
  for (uint8_t s = maxSize; s >= 1; s--) {
    if (larguraTexto(texto, s) <= larguraMax) return s;
  }
  return 1;
}

void desenharTela() {
  tft.fillScreen(COR_FUNDO);

  const bool paisagem = (telaW > telaH);
  const int margem = 4;
  const int headerH = paisagem ? 22 : 28;

  // Faixa superior da marca
  tft.fillRect(0, 0, telaW, headerH, COR_HEADER);
  tft.drawFastHLine(0, headerH, telaW, COR_LILAS);

  textoEm(margem + 2, (headerH - 8) / 2, "SmartCart", 1, COR_LILAS);

  const char* statusTxt;
  uint16_t statusCor;
  if (!wifiOk) {
    statusTxt = "WiFi";
    statusCor = COR_VERMELHO;
  } else if (!mqttOk) {
    statusTxt = "MQTT";
    statusCor = COR_AMARELO;
  } else {
    statusTxt = "ON";
    statusCor = COR_CIANO;
  }
  int statusX = telaW - margem - 2 - larguraTexto(statusTxt, 1);
  textoEm(statusX, (headerH - 8) / 2, statusTxt, 1, statusCor);

  // Área do total
  int areaTop = headerH + (paisagem ? 4 : 18);
  int areaBottom = telaH - (paisagem ? 28 : 40);
  int areaH = areaBottom - areaTop;

  textoCentralizado("TOTAL", areaTop, 1, COR_CINZA);

  char texto[28];
  formatarReais(totalAtual, texto, sizeof(texto));
  uint8_t tamPreco = tamanhoQueCabe(texto, telaW - 8, paisagem ? 3 : 2);
  int yPreco = areaTop + 12 + (areaH - 12 - alturaTexto(tamPreco)) / 2;
  if (yPreco < areaTop + 12) yPreco = areaTop + 12;
  textoCentralizado(texto, yPreco, tamPreco, COR_AMARELO);

  // Rodapé: itens + id
  char linhaItens[32];
  if (itensAtual <= 0 && totalAtual <= 0.001f) {
    snprintf(linhaItens, sizeof(linhaItens), "Aguardando...");
  } else if (itensAtual == 1) {
    snprintf(linhaItens, sizeof(linhaItens), "1 item");
  } else {
    snprintf(linhaItens, sizeof(linhaItens), "%d itens", itensAtual);
  }

  int yRodape = telaH - (paisagem ? 22 : 32);
  tft.drawFastHLine(margem, yRodape - 4, telaW - margem * 2, COR_CINZA_ESC);
  textoCentralizado(linhaItens, yRodape, 1, COR_BRANCO);

  char linhaCodigo[40];
  snprintf(linhaCodigo, sizeof(linhaCodigo), "id:%s", CODIGO_CARRINHO);
  textoCentralizado(linhaCodigo, yRodape + (paisagem ? 10 : 14), 1, COR_CINZA_ESC);
}

void aoReceberMqtt(char* topic, byte* payload, unsigned int length) {
  char msg[64];
  if (length >= sizeof(msg)) length = sizeof(msg) - 1;
  memcpy(msg, payload, length);
  msg[length] = '\0';

  bool mudou = false;

  if (strcmp(topic, topicoTotal) == 0) {
    float novo = atof(msg);
    if (novo < 0) novo = 0;
    if (fabsf(novo - totalAtual) > 0.001f) {
      totalAtual = novo;
      mudou = true;
    }
  } else if (strcmp(topic, topicoItens) == 0) {
    int novo = atoi(msg);
    if (novo < 0) novo = 0;
    if (novo != itensAtual) {
      itensAtual = novo;
      mudou = true;
    }
  }

  if (mudou) {
    Serial.print("Update total=");
    Serial.print(totalAtual);
    Serial.print(" itens=");
    Serial.println(itensAtual);
    desenharTela();
  }
}

bool tentarWifi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiOk) {
      wifiOk = true;
      desenharTela();
    }
    return true;
  }

  wifiOk = false;
  mqttOk = false;

  Serial.println("Conectando WiFi...");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true, true);
  delay(100);
  WiFi.begin(WIFI_SSID, WIFI_SENHA);

  unsigned long inicio = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - inicio < 12000) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();

  wifiOk = (WiFi.status() == WL_CONNECTED);
  if (wifiOk) {
    Serial.print("WiFi OK: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("Falha WiFi");
  }
  desenharTela();
  return wifiOk;
}

bool tentarMqtt() {
  if (!wifiOk) return false;
  if (mqtt.connected()) {
    mqttOk = true;
    return true;
  }

  mqttOk = false;
  String clientId = "smartcart-tft-";
  clientId += String((uint32_t)ESP.getEfuseMac(), HEX);

  Serial.print("MQTT...");
  if (mqtt.connect(clientId.c_str())) {
    Serial.println(" ok");
    mqtt.subscribe(topicoTotal);
    mqtt.subscribe(topicoItens);
    mqttOk = true;
    desenharTela();
    return true;
  }

  Serial.print(" falhou rc=");
  Serial.println(mqtt.state());
  mqttOk = false;
  desenharTela();
  return false;
}

void setup() {
  Serial.begin(115200);
  delay(200);

  snprintf(topicoTotal, sizeof(topicoTotal), "smartcart/%s/total", CODIGO_CARRINHO);
  snprintf(topicoItens, sizeof(topicoItens), "smartcart/%s/itens", CODIGO_CARRINHO);

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  // ST7789 1.14": init com resolução nativa do painel
  tft.init(PAINEL_W, PAINEL_H);
  tft.setRotation(TFT_ROTATION);
  atualizarGeometria();
  tft.setSPISpeed(40000000);

  Serial.print("TFT ST7789 ");
  Serial.print(telaW);
  Serial.print("x");
  Serial.println(telaH);

  desenharTela();

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(aoReceberMqtt);
  mqtt.setBufferSize(256);
  mqtt.setKeepAlive(30);

  tentarWifi();
  if (wifiOk) tentarMqtt();
}

void loop() {
  unsigned long agora = millis();

  if (WiFi.status() != WL_CONNECTED) {
    wifiOk = false;
    mqttOk = false;
    if (agora - ultimoWifiMs > 8000) {
      ultimoWifiMs = agora;
      tentarWifi();
    }
  } else {
    wifiOk = true;
    if (!mqtt.connected()) {
      mqttOk = false;
      if (agora - ultimoMqttMs > 4000) {
        ultimoMqttMs = agora;
        tentarMqtt();
      }
    } else {
      mqttOk = true;
      mqtt.loop();
    }
  }
}
