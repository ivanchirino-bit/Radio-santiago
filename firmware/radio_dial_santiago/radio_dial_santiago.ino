
/*
  Dial Santiago — Radio portátil HÍBRIDA (FM por el aire + Internet)
  Placa: ESP32-S3 N16R8

  Arduino IDE → Herramientas:
    Placa:            ESP32S3 Dev Module
    Flash Size:       16MB
    PSRAM:            OPI PSRAM
    USB CDC On Boot:  Enabled   (para ver el Monitor Serie)

  Librerías: "ESP32-audioI2S" de schreibfaul1
             "GFX Library for Arduino" de Moon On Our Nation
             "WiFiManager" de tzapu
             "PU2CLR RDA5807" de Ricardo Lima Caratti   ← NUEVA

  Cómo funciona:
    · Cada emisora suena por FM (en vivo, sin demora ni cortes, sin WiFi).
    · Si la señal FM está débil, pasa sola a Internet (si hay WiFi).
    · Si se corta el WiFi escuchando por Internet, vuelve a FM.
    · Si el módulo FM no está conectado, la radio funciona como antes (solo Internet).
    · En FM la pantalla muestra el texto RDS (nombre de la radio / canción).

  WiFi: se configura desde el celular. Si la radio no encuentra una red
  conocida, crea la red "DialSantiago": conéctate a ella y elige tu WiFi.

  Cableado:
    MAX98357  BCLK=15  LRC=16  DIN=17  VIN=5V  GND=GND
    Pantalla  SCL=12  SDA=11  DC=9  CS=10  RST=14  BLK=21  VCC=3V3
    INMP441   pines 39-42 (se usa en una etapa siguiente)
    RDA5807M  SDA=1  SCL=2  VCC=3V3  GND  ANT=cable de 75 cm
              Salida de audio L/R → entrada LIN/RIN del PCM1808
    PCM1808   BCK=15  LRC=16 (compartidos con el MAX98357)  OUT=18  SCK=47
              FMT, MD0, MD1 → GND   3.3V y 5V según el módulo, GND

  Control con el botón BOOT de la placa (GPIO 0):
    1 toque          → siguiente emisora
    2 toques rápidos → emisora anterior
    3 toques rápidos → cambiar FM ⇄ Internet
    mantener >1 s    → play / pausa
    mantener >5 s    → olvidar el WiFi y volver a configurarlo
  Los 5 botones externos (GPIO 4-8) siguen disponibles si los conectas.
*/

#include <WiFi.h>
#include <Preferences.h>
#include "Audio.h"
#include <Arduino_GFX_Library.h>
#include <WiFiManager.h>
#include <Wire.h>
#include <RDA5807.h>
#include "driver/i2s_std.h"
// Generador de QR del ESP32 (va aquí arriba para que el IDE lo conozca desde el inicio)
#if __has_include("qrcode.h")
#include "qrcode.h"
#define HAY_QR 1
#else
#define HAY_QR 0
#endif

// ---------- Pantalla: 1 = redonda GC9A01, 0 = cuadrada ST7789 ----------
#define PANTALLA_REDONDA 0


// ---------- Pines ----------
#define I2S_BCLK 15
#define I2S_LRC  16
#define I2S_DOUT 17

#define TFT_SCK  12
#define TFT_MOSI 11
#define TFT_DC   9
#define TFT_CS   10
#define TFT_RST  14
#define TFT_BLK  21

// Receptor FM RDA5807M (I2C) y convertidor PCM1808 (I2S)
#define FM_SDA    1
#define FM_SCL    2
#define PCM_DOUT 18   // datos del PCM1808 → ESP32
#define PCM_MCLK 47   // reloj maestro del PCM1808 (SCK)

#define BTN_BOOT 0

#define BTN_PREV 4
#define BTN_PLAY 5
#define BTN_NEXT 6
#define BTN_VOLD 7
#define BTN_VOLU 8

// ---------- Emisoras (orden del dial) ----------
#define ST "https://playerservices.streamtheworld.com/api/livestream-redirect/"

struct Station {
  const char* freq;
  const char* name;
  const char* url;
  const char* backup;   // nullptr si no tiene
};

const Station STATIONS[] = {
  // StreamTheWorld: el MP3 128 kbps (_SC) va primero. El AAC de Triton es HE-AAC v2
  // (el más pesado de decodificar) y con 56 kbps la librería avisa "slow stream" antes.
  // Por eso el AAC queda solo de respaldo.
  { "88.1",  "Radio Imagina",     ST "IMAGINA_SC",      ST "IMAGINAAAC.aac" },
  { "88.5",  "Radio Concierto",   ST "CONCIERTO_SC",    ST "CONCIERTOAAC.aac" },
  { "88.9",  "Radio Futuro",      ST "FUTURO_SC",       ST "FUTUROAAC.aac" },
  { "89.7",  "Radio Duna",        "https://mdstrm.com/audio/67f42f96e464d19a6eda3c7d/icecast.audio", nullptr },
  { "90.5",  "Radio Pudahuel",    ST "PUDAHUEL_SC",     ST "PUDAHUELAAC.aac" },
  { "91.7",  "ADN Radio",         ST "ADN_SC",          ST "ADNAAC.aac" },
  { "92.5",  "Radio Activa",      ST "ACTIVA_SC",       nullptr },
  { "92.9",  "Radio La Clave",    "https://redirector.dps.live/laclave/aac/icecast.audio",
                                  "https://unlimited3-cl.dps.live/laclave/aac/icecast.audio" },
  { "93.3",  "Cooperativa",       "https://redirector.dps.live/cooperativafm/aac/icecast.audio",
                                  "https://redirector.dps.live/cooperativafm/mp3/icecast.audio" },
  { "94.1",  "Rock & Pop",        ST "ROCK_AND_POP_SC", nullptr },
  { "98.1",  "Radio Carabineros", "https://streaming.prositel.cl/8374/stream", nullptr },
  { "98.5",  "Radio FMDOS",       ST "FMDOS_SC",        nullptr },
  { "99.3",  "Radio Carolina",    "https://mdstrm.com/audio/63a06468117f42713374addd/icecast.audio",
                                  "https://mdstrm.com/audio/637f68ddce4b1208597d8a86/icecast.audio" },
  { "99.7",  "Radio Bio Bio",     "https://redirector.dps.live/biobiosantiago/mp3/icecast.audio",
                                  "https://unlimited3-cl.dps.live/biobiosantiago/mp3/icecast.audio" },
  { "101.3", "Radio Corazon",     ST "CORAZON_SC",      nullptr },
  { "101.7", "Los 40",            ST "LOS40_CHILE_SC",  nullptr },
  { "103.3", "Tele13 Radio",      "https://mdstrm.com/audio/5c915613519bce27671c4caa/icecast.audio", nullptr },
  { "104.1", "Radio Romantica",   "https://mdstrm.com/audio/639b78f7ff35df084fa7f964/icecast.audio", nullptr },
};
const int N_STATIONS = sizeof(STATIONS) / sizeof(STATIONS[0]);

// Color de marca de cada emisora (mismo orden que STATIONS, como en la app web)
#define HEX565(h) RGB565(((h) >> 16) & 0xFF, ((h) >> 8) & 0xFF, (h) & 0xFF)
const uint16_t COLORS[] = {
  HEX565(0xAD1457), HEX565(0x00796B), HEX565(0xFF6F00), HEX565(0x5D4037),
  HEX565(0x7B1FA2), HEX565(0xC2185B), HEX565(0xE65100), HEX565(0xE4002B),
  HEX565(0xD84315), HEX565(0x283593), HEX565(0x33691E), HEX565(0xC2185B),
  HEX565(0xFF5722), HEX565(0x0D47A1), HEX565(0xE91E63), HEX565(0x0097A7),
  HEX565(0x1E4FD8), HEX565(0x880E4F),
};

// ---------- Pantalla ----------
Arduino_DataBus* bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI);
#if PANTALLA_REDONDA
Arduino_GFX* gfx = new Arduino_GC9A01(bus, TFT_RST, 0, true);
#else
Arduino_GFX* gfx = new Arduino_ST7789(bus, TFT_RST, 0, true, 240, 240, 0, 0, 0, 80);
#endif
bool screenOk = false;

const uint16_t C_BG   = HEX565(0x0D1A3A);
const uint16_t C_INK  = HEX565(0xEEF3FF);
const uint16_t C_SOFT = HEX565(0xA3B3DA);
const uint16_t C_LINE = HEX565(0x33446F);
const uint16_t C_RED  = HEX565(0xF0432F);

// ---------- Estado ----------
// La librería de Internet se crea solo cuando se usa: en modo FM se borra para
// dejar libre el I2S, que pasa a llevar el audio del PCM1808 al MAX98357.
Audio* audio = nullptr;
Preferences prefs;

// ---------- FM ----------
RDA5807 radio;
bool fmOk = false;          // true si el módulo RDA5807M respondió al arrancar
bool preferFm = true;       // preferencia del usuario (3 toques cambia)
enum Source { SRC_NONE, SRC_FM, SRC_NET };
Source src = SRC_NONE;      // por dónde está sonando ahora

// I2S en modo dúplex: entra el audio del PCM1808 y sale al MAX98357
i2s_chan_handle_t fmTx = nullptr, fmRx = nullptr;
volatile bool fmActive = false;
volatile float fmGain = 0.3f;
const uint32_t FM_RATE = 48000;
int32_t fmBuf[256 * 2];     // 256 muestras estéreo de 32 bits

const int FM_WEAK_RSSI = 18;                  // por debajo de esto la señal es débil
const unsigned long FM_WEAK_TIME = 6000;      // ms débil seguidos → pasar a Internet
unsigned long fmWeakSince = 0, fmTunedAt = 0;
int fmRssi = 0;

// El audio corre en su propia tarea (núcleo 0). Este candado evita que
// el resto del programa toque la librería al mismo tiempo.
SemaphoreHandle_t audioMux;
#define AUDIO_LOCK()   xSemaphoreTake(audioMux, portMAX_DELAY)
#define AUDIO_UNLOCK() xSemaphoreGive(audioMux)

int  current   = 13;     // Bío Bío por defecto
int  volume    = 12;     // 0..21
bool playing   = false;
bool usingBackup = false;
unsigned long connectStart = 0;
const unsigned long CONNECT_TIMEOUT = 12000;  // ms sin sonido → probar respaldo

// Detector de silencio: si el buffer queda vacío mientras suena, reconecta
unsigned long lastDataAt = 0;
int stallRetries = 0;
const unsigned long STALL_TIMEOUT = 4000;     // ms con el buffer vacío

// ---------- Botones ----------
struct Button {
  uint8_t pin;
  bool last;
  unsigned long changed;
};
Button buttons[] = {
  { BTN_PREV, HIGH, 0 }, { BTN_PLAY, HIGH, 0 }, { BTN_NEXT, HIGH, 0 },
  { BTN_VOLD, HIGH, 0 }, { BTN_VOLU, HIGH, 0 },
};
const int N_BUTTONS = sizeof(buttons) / sizeof(buttons[0]);

// Devuelve true una vez cuando el botón se aprieta (con antirrebote)
bool pressed(Button& b) {
  bool now = digitalRead(b.pin);
  if (now != b.last && millis() - b.changed > 40) {
    b.changed = millis();
    b.last = now;
    return now == LOW;
  }
  return false;
}

// ---------- Dibujo de la pantalla ----------
void drawCentered(const char* t, int y, uint8_t size, uint16_t col) {
  int16_t x1, y1; uint16_t w, h;
  gfx->setTextSize(size);
  gfx->getTextBounds(t, 0, 0, &x1, &y1, &w, &h);
  gfx->setTextColor(col);
  gfx->setCursor((240 - (int)w) / 2, y);
  gfx->print(t);
}

void drawSplash(const char* msg) {
  if (!screenOk) return;
  gfx->fillScreen(C_BG);
  drawCentered("DIAL SANTIAGO", 100, 2, C_INK);
  drawCentered(msg, 130, 1, C_SOFT);
}

#if PANTALLA_REDONDA
const int STATUS_Y = 40 + 96;
#else
const int STATUS_Y = 22 + 96;
#endif
int drawnStation = -1;   // emisora que está dibujada ahora en la pantalla
int drawnBars = -1;      // barras de señal WiFi dibujadas

// Señal WiFi en barras: -55 dBm o más = 4, -65 = 3, -75 = 2, -85 = 1
int wifiBars(int rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -65) return 3;
  if (rssi >= -75) return 2;
  if (rssi >= -85) return 1;
  return 0;
}

// Señal FM (RSSI del RDA5807, escala 0..63 aprox.) en barras
int fmBars(int rssi) {
  if (rssi >= 40) return 4;
  if (rssi >= 30) return 3;
  if (rssi >= 22) return 2;
  if (rssi >= FM_WEAK_RSSI) return 1;
  return 0;
}

// Cuatro barritas de señal (arriba a la derecha en la cuadrada, arriba al centro en la redonda)
// En FM muestran la señal de radio; en Internet, la del WiFi. Al lado va "FM" o "WEB".
Source drawnSrc = SRC_NONE;
void drawWifi(bool force) {
  if (!screenOk) return;
  int bars;
  if (src == SRC_FM) bars = fmBars(fmRssi);
  else bars = (WiFi.status() == WL_CONNECTED) ? wifiBars(WiFi.RSSI()) : 0;
  if (!force && bars == drawnBars && src == drawnSrc) return;
  drawnBars = bars;
  drawnSrc = src;
#if PANTALLA_REDONDA
  const int x0 = 108, yb = 30;
#else
  const int x0 = 206, yb = 22;
#endif
  gfx->fillRect(x0 - 22, yb - 13, 48, 14, C_BG);
  for (int i = 0; i < 4; i++) {
    int h = 4 + i * 3;
    gfx->fillRect(x0 + i * 7, yb - h, 4, h, i < bars ? C_INK : C_LINE);
  }
  const char* tag = src == SRC_FM ? "FM" : (src == SRC_NET ? "WEB" : "");
  gfx->setTextSize(1);
  gfx->setTextColor(C_SOFT);
  gfx->setCursor(x0 - 4 - (int)strlen(tag) * 6, yb - 8);
  gfx->print(tag);
}

// ---------- Canción que está sonando ----------
// La librería avisa el título desde el núcleo del audio; aquí se guarda y la
// pantalla lo dibuja desde el núcleo principal.
portMUX_TYPE titleMux = portMUX_INITIALIZER_UNLOCKED;
char pendingTitle[128] = "";
volatile bool titleChanged = false;
char songTitle[128] = "";
int titleScroll = 0;

#if PANTALLA_REDONDA
const int TITLE_Y = 40, TITLE_SIZE = 1, TITLE_CHARS = 26;   // reemplaza "DIAL SANTIAGO"
#else
const int TITLE_Y = STATUS_Y + 26, TITLE_SIZE = 2, TITLE_CHARS = 20;  // bajo el estado
#endif

// La fuente de la pantalla no tiene tildes: "Canción" → "Cancion"
void toAscii(const char* in, char* out, size_t n) {
  size_t j = 0;
  for (size_t i = 0; in[i] && j < n - 1; i++) {
    unsigned char c = in[i];
    if (c < 0x80) { out[j++] = c; continue; }
    if (c == 0xC3 && in[i + 1]) {
      unsigned char d = in[++i];
      const char* from = "\xA1\xA9\xAD\xB3\xBA\xB1\xBC\x81\x89\x8D\x93\x9A\x91\x9C\xA0\xA8\xB2\xB9";
      const char* to   = "aeiounuAEIOUNUaeou";
      for (int k = 0; from[k]; k++) if ((unsigned char)from[k] == d) { out[j++] = to[k]; break; }
    } else if (c == 0xE2 && (unsigned char)in[i + 1] == 0x80 && in[i + 2]) {
      unsigned char d = in[i + 2]; i += 2;            // guiones y comillas tipográficas
      if (d == 0x93 || d == 0x94) out[j++] = '-';
      else if (d == 0x98 || d == 0x99) out[j++] = '\'';
      else if (d == 0x9C || d == 0x9D) out[j++] = '"';
    }
    // otros caracteres especiales se omiten
  }
  out[j] = 0;
}

void drawTitle() {
  if (!screenOk || drawnStation < 0) return;
  int len = strlen(songTitle);
  gfx->setTextWrap(false);
  gfx->setTextSize(TITLE_SIZE);
#if PANTALLA_REDONDA
  gfx->fillRect(40, TITLE_Y, 160, 8, C_BG);
  if (len == 0) { drawCentered("DIAL SANTIAGO", TITLE_Y, 1, C_SOFT); return; }
#else
  gfx->fillRect(0, TITLE_Y, 240, 16, C_BG);
  if (len == 0) return;
#endif
  if (len <= TITLE_CHARS) { drawCentered(songTitle, TITLE_Y, TITLE_SIZE, C_SOFT); return; }

  // Título largo: se desplaza como marquesina
  char buf[TITLE_CHARS + 1];
  for (int i = 0; i < TITLE_CHARS; i++) {
    int idx = (titleScroll + i) % (len + 3);
    buf[i] = idx < len ? songTitle[idx] : ' ';
  }
  buf[TITLE_CHARS] = 0;
  gfx->setTextColor(C_SOFT, C_BG);
  gfx->setCursor((240 - TITLE_CHARS * 6 * TITLE_SIZE) / 2, TITLE_Y);
  gfx->print(buf);
}

// Revisa si llegó un título nuevo y mueve la marquesina (se llama desde loop)
void updateTitle() {
  if (titleChanged) {
    char raw[128];
    taskENTER_CRITICAL(&titleMux);
    memcpy(raw, pendingTitle, sizeof(raw));
    titleChanged = false;
    taskEXIT_CRITICAL(&titleMux);
    toAscii(raw, songTitle, sizeof(songTitle));
    titleScroll = 0;
    Serial.printf("♪ %s\n", songTitle);
    drawTitle();
  }
  static unsigned long lastScroll = 0;
  if ((int)strlen(songTitle) > TITLE_CHARS && millis() - lastScroll > 350) {
    lastScroll = millis();
    titleScroll++;
    drawTitle();
  }
}

// Solo la línea de estado (se borra y se vuelve a escribir, sin tocar el resto)
void drawStatus(const char* status, uint16_t dot) {
  gfx->fillRect(20, STATUS_Y - 2, 200, 20, C_BG);
  int16_t x1, y1; uint16_t w, h;
  gfx->setTextSize(2);
  gfx->getTextBounds(status, 0, 0, &x1, &y1, &w, &h);
  int sx = (240 - (int)w) / 2 + 8;
  gfx->fillCircle(sx - 12, STATUS_Y + 7, 5, dot);
  gfx->setTextColor(C_INK);
  gfx->setCursor(sx, STATUS_Y);
  gfx->print(status);
}

// status: texto de estado; dot: color del punto (el de la radio cuando está en vivo)
// La pantalla completa solo se redibuja al cambiar de emisora; si no, solo el estado.
void drawScreen(const char* status, uint16_t dot) {
  if (!screenOk) return;
  if (current == drawnStation) { drawStatus(status, dot); return; }
  drawnStation = current;

  const Station& s = STATIONS[current];
  uint16_t col = COLORS[current];

  gfx->fillScreen(C_BG);
#if PANTALLA_REDONDA
  gfx->fillArc(120, 120, 119, 113, 200, 340, col);   // arco de color arriba
  const int top = 40, dl = 40, dr = 200, dy = 190;
#else
  gfx->fillRect(0, 0, 240, 5, col);                   // franja de color arriba
  const int top = 22, dl = 16, dr = 224, dy = 200;
#endif

  drawWifi(true);
  drawCentered("DIAL SANTIAGO", top, 1, C_SOFT);
  drawCentered(s.freq, top + 16, 6, C_INK);
  drawCentered(s.name, top + 72, 2, C_INK);

  // Estado con punto de color
  drawStatus(status, dot);

  // Dial 88–108 con marcas por emisora y aguja roja
  auto fx = [&](float f) { return dl + (int)((f - 88.0f) / 20.0f * (dr - dl)); };
  for (int f = 88; f <= 108; f++) {
    int hgt = (f % 2 == 0) ? 10 : 5;
    gfx->drawFastVLine(fx(f), dy - hgt, hgt, (f % 2 == 0) ? C_SOFT : C_LINE);
  }
  gfx->setTextSize(1);
  gfx->setTextColor(C_SOFT);
  for (int f = 88; f <= 108; f += 4) {
    char lbl[4]; snprintf(lbl, sizeof(lbl), "%d", f);
    gfx->setCursor(fx(f) - (f >= 100 ? 9 : 6), dy + 4);
    gfx->print(lbl);
  }
  for (int i = 0; i < N_STATIONS; i++) {
    int x = fx(atof(STATIONS[i].freq));
    int hgt = (i == current) ? 18 : 10;
    gfx->fillRect(x - 1, dy - 12 - hgt, 3, hgt, COLORS[i]);
  }
  int nx = fx(atof(s.freq));
  gfx->drawFastVLine(nx, dy - 34, 34, C_RED);
  gfx->fillCircle(nx, dy - 34, 3, C_RED);

  drawTitle();
}

// Instrucciones en pantalla mientras está abierta la red "DialSantiago"
// Código QR para unirse a la red "DialSantiago" con la cámara del celular.
// Usa el generador de QR que ya trae el ESP32 (el mismo de WiFiProv).
#if HAY_QR
const char* QR_WIFI = "WIFI:T:nopass;S:DialSantiago;;";
const int QR_TOP = 32, QR_MAX = 132;   // posición y tamaño máximo en píxeles

void drawQr(esp_qrcode_handle_t q) {
  int n = esp_qrcode_get_size(q);
  int px = max(1, QR_MAX / (n + 4));         // tamaño de cada cuadradito
  int side = (n + 4) * px;                   // con margen blanco de 2 módulos
  int x0 = (240 - side) / 2, y0 = QR_TOP;
  gfx->fillRect(x0, y0, side, side, RGB565(255, 255, 255));
  for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++)
      if (esp_qrcode_get_module(q, x, y))
        gfx->fillRect(x0 + (x + 2) * px, y0 + (y + 2) * px, px, px, RGB565(0, 0, 0));
}
#endif

// Pantalla de bienvenida mientras está abierta la red "DialSantiago"
void drawPortal(WiFiManager*) {
  Serial.println("Portal WiFi abierto: conectate a la red DialSantiago");
  if (!screenOk) return;
  gfx->fillScreen(C_BG);
#if HAY_QR
  drawCentered("CONFIGURAR WIFI", 8, 2, C_INK);
  esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
  cfg.display_func = drawQr;
  cfg.max_qrcode_version = 6;
  cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
  esp_qrcode_generate(&cfg, QR_WIFI);
  drawCentered("1. Escanea con la camara", 172, 1, C_SOFT);
  drawCentered("   o conectate a DialSantiago", 186, 1, C_SOFT);
  drawCentered("2. Elige tu red y escribe su clave", 204, 1, C_SOFT);
  drawCentered("(si no se abre sola: 192.168.4.1)", 222, 1, C_SOFT);
#else
  drawCentered("CONFIGURAR WIFI", 40, 2, C_INK);
  drawCentered("1. En tu celular, conectate", 80, 1, C_SOFT);
  drawCentered("a la red WiFi:", 94, 1, C_SOFT);
  drawCentered("DialSantiago", 112, 2, C_INK);
  drawCentered("2. Elige tu red y escribe", 144, 1, C_SOFT);
  drawCentered("su clave", 158, 1, C_SOFT);
  drawCentered("(si no se abre sola: 192.168.4.1)", 184, 1, C_SOFT);
#endif
}

// Olvida el WiFi guardado y reinicia: al volver a encender se abre el portal
void forgetWifi() {
  Serial.println("Olvidando el WiFi guardado...");
  stopSound();
  drawSplash("WiFi olvidado. Reiniciando...");
  WiFiManager wm;
  wm.resetSettings();
  delay(1500);
  ESP.restart();
}

// ---------- Botón BOOT: toque, doble toque y mantener ----------
const unsigned long LONG_PRESS   = 1000;  // ms
const unsigned long DOUBLE_GAP   = 350;   // ms máx. entre dos toques
const unsigned long WIFI_RESET_PRESS = 5000;  // ms para olvidar el WiFi
bool bootDown = false, bootLongFired = false, bootWifiFired = false;
unsigned long bootPressAt = 0, bootReleaseAt = 0;
int bootTaps = 0;

// Devuelve: 0 nada, 1 toque, 2 doble toque, 3 mantener, 4 mantener 5 s, 5 triple toque
int readBoot() {
  bool down = digitalRead(BTN_BOOT) == LOW;
  unsigned long now = millis();

  if (down && !bootDown && now - bootReleaseAt > 30) {          // se apretó
    bootDown = true; bootLongFired = false; bootWifiFired = false; bootPressAt = now;
  }
  if (down && bootDown && !bootWifiFired && now - bootPressAt > WIFI_RESET_PRESS) {
    bootWifiFired = true;                                        // mantener 5 s
    return 4;
  }
  if (down && bootDown && !bootLongFired && now - bootPressAt > LONG_PRESS) {
    bootLongFired = true; bootTaps = 0;                          // mantener
    return 3;
  }
  if (!down && bootDown && now - bootPressAt > 30) {             // se soltó
    bootDown = false; bootReleaseAt = now;
    if (!bootLongFired) bootTaps++;
    if (bootTaps >= 3) { bootTaps = 0; return 5; }
  }
  // Se espera un momento después de soltar para saber si vienen más toques
  if (!bootDown && bootTaps > 0 && now - bootReleaseAt > DOUBLE_GAP) {
    int taps = bootTaps; bootTaps = 0;
    return taps == 1 ? 1 : 2;
  }
  return 0;
}

// ---------- Audio por Internet (librería ESP32-audioI2S) ----------
// Estas funciones se llaman con AUDIO_LOCK tomado.
void netStart() {
  if (audio) return;
  audio = new Audio();
  audio->setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
  audio->setVolume(volume);
  audio->setConnectionTimeout(500, 4000);   // más tiempo para el saludo TLS (Triton es solo HTTPS)
}
void netRelease() {
  if (!audio) return;
  delete audio;            // libera el I2S para el modo FM
  audio = nullptr;
}

// ---------- Audio FM (PCM1808 → ESP32 → MAX98357) ----------
// Volumen 0..21 igual que en Internet; curva cuadrática para que suene natural
void updateFmGain() {
  float v = volume / 21.0f;
  fmGain = v * v;
}
void fmStart() {
  if (fmActive) return;
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.dma_desc_num = 6;
  cc.dma_frame_num = 240;
  cc.auto_clear = true;
  if (i2s_new_channel(&cc, &fmTx, &fmRx) != ESP_OK) {
    Serial.println("FM: no se pudo abrir el I2S");
    return;
  }
  i2s_std_config_t sc = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(FM_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = (gpio_num_t)PCM_MCLK,
      .bclk = (gpio_num_t)I2S_BCLK,
      .ws   = (gpio_num_t)I2S_LRC,
      .dout = (gpio_num_t)I2S_DOUT,
      .din  = (gpio_num_t)PCM_DOUT,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;   // el PCM1808 necesita 256 × 48 kHz
  i2s_channel_init_std_mode(fmTx, &sc);
  i2s_channel_init_std_mode(fmRx, &sc);
  i2s_channel_enable(fmTx);
  i2s_channel_enable(fmRx);
  fmActive = true;
}
void fmRelease() {
  if (!fmTx && !fmRx) return;
  fmActive = false;
  if (fmTx) { i2s_channel_disable(fmTx); i2s_del_channel(fmTx); fmTx = nullptr; }
  if (fmRx) { i2s_channel_disable(fmRx); i2s_del_channel(fmRx); fmRx = nullptr; }
}

// Copia el audio del PCM1808 al amplificador aplicando el volumen
void fmPump() {
  size_t got = 0, sent = 0;
  if (i2s_channel_read(fmRx, fmBuf, sizeof(fmBuf), &got, 20) != ESP_OK || got == 0) return;
  float g = fmGain;
  int n = got / sizeof(int32_t);
  for (int i = 0; i < n; i++) {
    int64_t s = (int64_t)((float)fmBuf[i] * g);
    if (s > INT32_MAX) s = INT32_MAX;
    if (s < INT32_MIN) s = INT32_MIN;
    fmBuf[i] = (int32_t)s;
  }
  i2s_channel_write(fmTx, fmBuf, got, &sent, 20);
}

// Detiene lo que esté sonando (FM o Internet)
void stopSound() {
  AUDIO_LOCK();
  if (audio) audio->stopSong();
  fmRelease();
  AUDIO_UNLOCK();
  if (fmOk) radio.setMute(true);
}

// ---------- Texto RDS (FM) ----------
char rdsCandidate[70] = "";
unsigned long rdsCandidateAt = 0;

// Deja solo caracteres imprimibles y quita espacios repetidos o sobrantes
void cleanRds(const char* in, char* out, size_t n) {
  size_t j = 0;
  bool space = true;
  for (size_t i = 0; in && in[i] && j < n - 1; i++) {
    char c = in[i];
    if (c < 32 || c > 126) c = ' ';
    if (c == ' ') { if (space) continue; space = true; }
    else space = false;
    out[j++] = c;
  }
  while (j > 0 && out[j - 1] == ' ') j--;
  out[j] = 0;
}

// Lee el RDS; un texto se muestra solo si llega igual dos veces (evita basura)
void checkRds() {
  if (src != SRC_FM || !playing) return;
  static unsigned long last = 0;
  if (millis() - last < 300) return;
  last = millis();
  if (!radio.getRdsReady() || !radio.hasRdsInfo()) return;

  char text[70];
  cleanRds(radio.getRdsProgramInformation(), text, sizeof(text));   // texto (canción)
  if (strlen(text) < 4) cleanRds(radio.getRdsStationName(), text, sizeof(text));  // nombre
  if (strlen(text) < 3) return;

  if (strcmp(text, rdsCandidate) != 0) {
    strncpy(rdsCandidate, text, sizeof(rdsCandidate) - 1);
    rdsCandidateAt = millis();
    return;
  }
  if (millis() - rdsCandidateAt < 1500 || strcmp(text, songTitle) == 0) return;
  strncpy(songTitle, text, sizeof(songTitle) - 1);
  songTitle[sizeof(songTitle) - 1] = 0;
  titleScroll = 0;
  Serial.printf("RDS: %s\n", songTitle);
  drawTitle();
}

// ---------- Radio ----------
bool wifiUp() { return WiFi.status() == WL_CONNECTED; }

// Sintoniza una emisora. forceNet = usar Internet aunque haya FM.
void tune(int index, bool backup = false, bool retry = false, bool forceNet = false) {
  current = (index + N_STATIONS) % N_STATIONS;
  const Station& s = STATIONS[current];
  usingBackup = backup;
  if (!retry) { stallRetries = 0; songTitle[0] = 0; titleScroll = 0; rdsCandidate[0] = 0; }
  lastDataAt = millis();
  prefs.putInt("station", current);

  // FM si es la preferencia, o si no hay WiFi (aunque se prefiera Internet)
  bool useFm = fmOk && !forceNet && (preferFm || !wifiUp());

  if (useFm) {
    Serial.printf("\n>> %s FM  %s  (por el aire)\n", s.freq, s.name);
    AUDIO_LOCK();
    netRelease();
    fmStart();
    AUDIO_UNLOCK();
    radio.setFrequency((uint16_t)lroundf(atof(s.freq) * 100));   // 99.7 → 9970
    radio.clearRdsBuffer();
    radio.setMute(false);
    src = SRC_FM;
    playing = true;
    connectStart = 0;
    fmWeakSince = 0;
    fmTunedAt = millis();
    fmRssi = radio.getRssi();
    drawScreen("En vivo FM", COLORS[current]);
    drawWifi(true);
    drawTitle();
    return;
  }

  // Por Internet
  if (fmOk) radio.setMute(true);
  if (!wifiUp()) {
    Serial.println("Sin WiFi para escuchar por Internet");
    AUDIO_LOCK(); fmRelease(); AUDIO_UNLOCK();
    src = SRC_NET;
    playing = false;
    drawScreen("Sin WiFi", C_RED);
    drawWifi(true);
    return;
  }
  const char* url = backup ? s.backup : s.url;
  Serial.printf("\n>> %s FM  %s  (Internet%s)\n", s.freq, s.name, backup ? ", respaldo" : "");
  src = SRC_NET;
  drawScreen("Conectando", C_SOFT);
  drawWifi(true);
  AUDIO_LOCK();
  fmRelease();
  netStart();
  audio->stopSong();
  // URL a conectar (StreamTheWorld recibe User-Agent sin "Chrome" desde la librería parcheada)
  String u = url;
  audio->connecttohost(u.c_str());
  AUDIO_UNLOCK();
  playing = true;
  connectStart = millis();
}

void togglePlay() {
  if (playing) {
    stopSound();
    playing = false;
    Serial.println("|| En pausa");
    drawScreen("En pausa", C_LINE);
  } else {
    tune(current);   // vuelve al directo
  }
}

// 3 toques: alterna entre FM e Internet
void toggleSource() {
  if (!fmOk) {
    Serial.println("No hay módulo FM conectado: solo Internet");
    drawScreen("Sin modulo FM", C_RED);
    return;
  }
  preferFm = !preferFm;
  prefs.putBool("fm", preferFm);
  Serial.println(preferFm ? "Modo: FM (por el aire)" : "Modo: Internet");
  tune(current);
}

void setVolume(int v) {
  volume = constrain(v, 0, 21);
  updateFmGain();
  AUDIO_LOCK(); if (audio) audio->setVolume(volume); AUDIO_UNLOCK();
  prefs.putInt("volume", volume);
  Serial.printf("Volumen: %d/21\n", volume);
}

// En FM: mide la señal; si queda débil un rato y hay WiFi, pasa a Internet
void checkFm() {
  if (src != SRC_FM || !playing) return;
  static unsigned long last = 0;
  if (millis() - last < 500) return;
  last = millis();
  fmRssi = radio.getRssi();
  drawWifi(false);
  if (millis() - fmTunedAt < 2000) return;          // recién sintonizada: esperar
  if (fmRssi >= FM_WEAK_RSSI) { fmWeakSince = 0; return; }
  if (fmWeakSince == 0) fmWeakSince = millis();
  if (millis() - fmWeakSince > FM_WEAK_TIME && wifiUp()) {
    Serial.printf("Señal FM débil (%d). Paso a Internet\n", fmRssi);
    tune(current, false, false, true);
  }
}

// Si no arranca el sonido a tiempo, prueba el respaldo y luego avisa
void checkConnection() {
  if (src != SRC_NET || !playing || connectStart == 0) return;
  AUDIO_LOCK(); bool running = audio && audio->isRunning(); AUDIO_UNLOCK();
  if (running) {
    connectStart = 0; lastDataAt = millis();
    Serial.println("● En vivo (Internet)");
    drawScreen("En vivo WEB", COLORS[current]);
    return;
  }
  if (millis() - connectStart < CONNECT_TIMEOUT) return;

  const Station& s = STATIONS[current];
  if (!usingBackup && s.backup) {
    Serial.println("Sin señal, probando respaldo...");
    tune(current, true, false, true);
  } else {
    Serial.printf("No se pudo conectar con %s\n", s.name);
    stopSound();
    playing = false;
    drawScreen("Sin senal", C_RED);
    connectStart = 0;
  }
}

// Ya conectada por Internet: si el audio deja de llegar, reintenta y luego usa el respaldo
void checkStall() {
  if (src != SRC_NET || !playing || connectStart != 0) return;
  AUDIO_LOCK(); uint32_t filled = audio ? audio->inBufferFilled() : 0; AUDIO_UNLOCK();
  if (filled > 0) { lastDataAt = millis(); return; }
  if (millis() - lastDataAt < STALL_TIMEOUT) return;

  const Station& s = STATIONS[current];
  if (stallRetries == 0) {
    stallRetries++;
    Serial.println("Se cortó el audio, reconectando...");
    tune(current, usingBackup, true, true);
  } else if (!usingBackup && s.backup) {
    Serial.println("Se volvió a cortar, probando respaldo...");
    tune(current, true, false, true);
  } else {
    Serial.printf("La señal de %s se sigue cortando. Pasa a otra radio.\n", s.name);
    stopSound();
    playing = false;
    drawScreen("Sin senal", C_RED);
  }
}

// Mensajes de la librería (formato, bitrate, errores) en el Monitor Serie
void my_audio_info(Audio::msg_t m) {
  if (m.msg) Serial.printf("   [audio] %s\n", m.msg);
  if (m.e == Audio::evt_streamtitle && m.msg) {
    taskENTER_CRITICAL(&titleMux);
    strncpy(pendingTitle, m.msg, sizeof(pendingTitle) - 1);
    pendingTitle[sizeof(pendingTitle) - 1] = 0;
    titleChanged = true;
    taskEXIT_CRITICAL(&titleMux);
  }
}

// Tarea dedicada al audio, en el núcleo 1 con prioridad sobre loop().
// En Internet, audio->loop() descarga el stream; la librería ya decodifica
// en su propia tarea del núcleo 0 (junto al WiFi). Antes las dos iban en el
// núcleo 0 y competían con el WiFi: esa era la causa probable del "slow stream".
// En FM copia el audio del PCM1808 al amplificador.
void audioTask(void*) {
  for (;;) {
    AUDIO_LOCK();
    bool fm = fmActive;
    if (fm) fmPump();
    else if (audio) audio->loop();
    AUDIO_UNLOCK();
    if (fm) taskYIELD();     // la lectura del I2S ya espera por los datos
    else vTaskDelay(1);
  }
}

// ---------- Módulo FM ----------
bool fmDetect() {
  Wire.begin(FM_SDA, FM_SCL);
  Wire.beginTransmission(I2C_ADDR_FULL_ACCESS);
  if (Wire.endTransmission() != 0) return false;
  radio.setup();                     // usa el Wire ya iniciado en los pines 1 y 2
  radio.setBand(RDA_FM_BAND_USA_EU); // 87.5–108 MHz
  radio.setSpace(0);                 // pasos de 100 kHz
  radio.setFmDeemphasis(0);          // 75 µs (América)
  radio.setVolume(15);               // salida al máximo; el volumen se maneja en el ESP32
  radio.setMono(false);
  radio.setSoftmute(true);
  radio.setAFC(true);
  radio.setRDS(true);
  radio.setRdsFifo(true);
  radio.setMute(true);
  return true;
}

// ---------- Arranque ----------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Dial Santiago (FM + Internet) ===");
  audioMux = xSemaphoreCreateMutex();

  for (int i = 0; i < N_BUTTONS; i++) pinMode(buttons[i].pin, INPUT_PULLUP);
  pinMode(BTN_BOOT, INPUT_PULLUP);

  // Pantalla
  pinMode(TFT_BLK, OUTPUT);
  digitalWrite(TFT_BLK, HIGH);          // luz de fondo (solo la ST7789 la usa)
  screenOk = gfx->begin();
  Serial.println(screenOk ? "Pantalla OK" : "Pantalla no responde");
  drawSplash("Encendiendo...");

  prefs.begin("radio", false);
  current  = constrain(prefs.getInt("station", current), 0, N_STATIONS - 1);
  volume   = max((int)prefs.getInt("volume", volume), 13);   // volumen más alto (0..21)
  preferFm = prefs.getBool("fm", true);
  updateFmGain();

  Audio::audio_info_callback = my_audio_info;
  xTaskCreatePinnedToCore(audioTask, "audio", 8192, NULL, 2, NULL, 1);

  // FM: si el módulo está conectado, la radio suena al tiro, sin esperar el WiFi
  fmOk = fmDetect();
  Serial.println(fmOk ? "Módulo FM RDA5807M OK" : "Sin módulo FM: solo Internet");
  if (fmOk && preferFm) tune(current);

  // WiFi: usa la red guardada; si no hay ninguna, abre la red "DialSantiago"
  WiFi.mode(WIFI_STA);
  WiFiManager wm;
  wm.setTitle("Dial Santiago");
  wm.setAPCallback(drawPortal);
  if (fmOk) {
    // Con FM no hace falta esperar: si hay una red guardada pero no está al alcance,
    // sigue sin WiFi (no abre el portal). El portal solo se abre si no hay red guardada.
    wm.setConnectTimeout(10);
    wm.setEnableConfigPortal(!wm.getWiFiIsSaved());
    wm.setConfigPortalTimeout(120);
  } else {
    if (!playing) drawSplash("Conectando al WiFi...");
    wm.setConnectTimeout(20);          // s para conectar a la red guardada
    wm.setConfigPortalTimeout(300);    // si nadie la configura en 5 min, reinicia
  }
  bool wifiOk = wm.autoConnect("DialSantiago");
  if (wifiOk) {
    Serial.printf("WiFi OK  Red: %s  IP: %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    WiFi.setSleep(false);   // sin ahorro de energía: descarga más rápida
    Serial.printf("Señal WiFi: %d dBm\n", WiFi.RSSI());
  } else if (fmOk) {
    Serial.println("Sin WiFi: sigue sonando por FM");
    WiFi.setAutoReconnect(true);
  } else {
    Serial.println("No se configuró el WiFi. Reiniciando...");
    drawSplash("Sin WiFi. Reiniciando...");
    delay(3000);
    ESP.restart();
  }

  // Si el portal tapó la pantalla, se vuelve a dibujar
  drawnStation = -1;
  if (playing && src == SRC_FM) drawScreen("En vivo FM", COLORS[current]);
  else tune(current);
}

void loop() {
  checkFm();
  checkRds();
  checkConnection();
  checkStall();

  switch (readBoot()) {
    case 1: tune(current + 1); break;   // toque: siguiente
    case 2: tune(current - 1); break;   // doble toque: anterior
    case 3: togglePlay();      break;   // mantener: play / pausa
    case 4: forgetWifi();      break;   // mantener 5 s: cambiar de red WiFi
    case 5: toggleSource();    break;   // 3 toques: FM ⇄ Internet
  }

  if (pressed(buttons[0])) tune(current - 1);
  if (pressed(buttons[1])) togglePlay();
  if (pressed(buttons[2])) tune(current + 1);
  if (pressed(buttons[3])) setVolume(volume - 1);
  if (pressed(buttons[4])) setVolume(volume + 1);

  // WiFi: se revisa cada 3 s sin bloquear la radio
  static unsigned long lastWifiCheck = 0, lastReconnect = 0;
  static bool wasUp = true;
  if (millis() - lastWifiCheck > 3000) {
    lastWifiCheck = millis();
    bool up = wifiUp();
    if (!up && src == SRC_NET && playing && fmOk) {
      Serial.println("Se cortó el WiFi: sigo por FM");
      tune(current);                       // sin WiFi, tune() elige FM
    }
    if (!up && millis() - lastReconnect > 15000) {
      lastReconnect = millis();
      Serial.println("Sin WiFi, intentando reconectar...");
      WiFi.reconnect();
    }
    if (up && !wasUp) {
      Serial.println("WiFi de vuelta");
      if (src == SRC_NET && !playing) tune(current);
      else if (src == SRC_FM && playing && !preferFm) tune(current);   // vuelve a Internet
    }
    wasUp = up;
  }

  updateTitle();

  // Diagnóstico del "slow stream": cada 2 s, cuánto audio hay guardado en el búfer
  static unsigned long lastBufLog = 0;
  if (src == SRC_NET && playing && millis() - lastBufLog > 2000) {
    lastBufLog = millis();
    AUDIO_LOCK();
    uint32_t b = audio ? audio->inBufferFilled() : 0;
    uint32_t br = audio ? audio->getBitRate() : 0;
    AUDIO_UNLOCK();
    float seg = br ? b * 8.0f / br : 0;
    Serial.printf("[bufer] %6lu B = %4.1f s  (%lu kbps)  WiFi %d dBm\n", (unsigned long)b, seg, (unsigned long)(br / 1000), (int)WiFi.RSSI());
  }

  // Cada 5 s actualiza las barras de señal; cada 30 s la muestra en el Monitor Serie
  static unsigned long lastWifi = 0, lastRssiLog = 0;
  if (millis() - lastWifi > 5000) { lastWifi = millis(); drawWifi(false); }
  if (millis() - lastRssiLog > 30000) {
    lastRssiLog = millis();
    if (src == SRC_FM) Serial.printf("Señal FM: %d (%d/4 barras)\n", fmRssi, fmBars(fmRssi));
    else Serial.printf("Señal WiFi: %d dBm (%d/4 barras)\n", WiFi.RSSI(), wifiBars(WiFi.RSSI()));
  }

  delay(10);   // deja respirar a la tarea del audio
}
