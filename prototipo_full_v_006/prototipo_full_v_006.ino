// v006. Controlador de osmosis. Primero opera el equipo; los datos van detras.
//
// Flujos Dragino DW-005. 1/330 L por pulso. Un pico menor a 0.4 ms no suma.
//   GPIO 19  Tienda cruda. Con flujo enciende el cloro.
//   GPIO 4   Produccion.
//   GPIO 17  Rechazo.
//   Entrada y purificada llegan del portal.
//
// Relevadores, encendido = HIGH.
//   GPIO 32  Bomba. Llave GPIO 16 a GND, o mando de pantalla.
//   GPIO 33  Cloro. Sigue el caudal de tienda, o mando de pantalla.
//   GPIO 25  Flush. Ciclo de tiempo, llave GPIO 22, o mando de pantalla.
//
// Presion 4-20 mA: GPIO 26, 27, 14, 12, 13.
// Pantalla DGUS: GPIO 18 RX, GPIO 23 TX, 115200 8N1, 5 V.
//
// El WiFi queda encendido. Cada minuto trae las reglas del portal.
// Si hubo cualquier cambio, manda el estado completo por MQTT.
// Sync, Guardar o un cambio de red consultan en ese momento.
// La pantalla no se bloquea.

#include "dwin.h"
#include "driver/gpio.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "mqtt_lcc.h"
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>

static const char* WIFI_SSID = "Bocholand-Exterior";
static const char* WIFI_PASS = "BocholandExterior26*";
static const char* WIFI_SSID2 = "Oneplus";
static const char* WIFI_PASS2 = "12345678";
static const char* WIFI_SSID3 = "Totalplay-2.4G-36E0";
static const char* WIFI_PASS3 = "U35Ms7JT9SebHHx6";
static const char* API_HOST = "lccapp-aefcbwh0ecd7b8cz.canadacentral-01.azurewebsites.net";
static const char* API_EMAIL = "esp32@lcc.com.mx";
static const char* API_PASSWORD = "35P322026*";

char deviceId[40] = "CTRL-1796399092904-5rj4hdcbc";
char wifiSsid[3][33] = {};
char wifiPass[3][33] = {};
char wifiCustom[33] = {};
char wifiCustomPass[33] = {};
int wifiSlot = 1;
char apiName[40] = "";
char productDevice[48] = "";
char sessionToken[2048] = "";

static const int RELAY_PIN[3] = {32, 33, 25};
static const int SWITCH_PIN[3] = {16, -1, 22};
static const int FLOW_PIN[3] = {19, 4, 17};
static const int PRESSURE_PIN[5] = {26, 27, 14, 12, 13};
static const float PRESSURE_MPA[5] = {0.812f, 1.983f, 0.915f, 2.327f, 0.915f};
static const char* RELAY_NAME[3] = {"Bomba", "Cloro", "Flush"};
static const int RELAY_COUNT = 3;
static const int PHYS_COUNT = 3;
static const int PRESSURE_COUNT = 5;
static const float LITERS_PER_PULSE = 1.0f / 330.0f;
static const unsigned long SYNC_EVERY_MS = 60UL * 1000UL;
static const unsigned long SYNC_RETRY_MS = 10UL * 1000UL;
static const unsigned long TOTAL_SAVE_MS = 15000;
static const unsigned long FLUSH_EVERY_MS = 12UL * 60UL * 60UL * 1000UL;
static const unsigned long FLUSH_MIN_MS = 60UL * 1000UL;
static const unsigned long FLUSH_MAX_MS = 7UL * 24UL * 60UL * 60UL * 1000UL;
static const unsigned long FLUSH_ON_MS = 30000;
static const uint16_t FLUSH_MIN_MINUTES = 1;
static const uint16_t FLUSH_MAX_MINUTES = 10080;
static const uint32_t FLOW_MIN_US = 400;

struct ApiFlow {
  float liters;
  float lpm;
  bool hasLiters;
};

ApiFlow apiFlow[5] = {};
float pulseScale[3] = {LITERS_PER_PULSE, LITERS_PER_PULSE, LITERS_PER_PULSE};
float pressureScale[5] = {1, 1, 1, 1, 1};
float psiLive[5] = {};
bool pressureValid[5] = {};
bool alarmEnabled[5] = {};
float alarmMin[5] = {20, 20, 20, 20, 20};
float alarmMax[5] = {80, 80, 80, 80, 80};
float alarmMargin[5] = {5, 5, 5, 5, 5};
uint8_t alarmChannel[5] = {};
uint8_t sentLevel[5] = {};
bool flowAlarmOn[5] = {};
float flowAlarmMin[5] = {};
float flowAlarmMax[5] = {60, 60, 60, 60, 60};
float flowAlarmMargin[5] = {5, 5, 5, 5, 5};
uint8_t sentFlowLevel[5] = {};

float flowLpm[3] = {};
float flowTotal[3] = {};
float reportBase[3] = {};
unsigned long reportStart = 0;
volatile uint32_t flowPulses[3] = {};
volatile uint32_t flowNoise[3] = {};
volatile uint32_t flowLowUs[3] = {};
volatile uint32_t flowEdgeUs[3] = {};
unsigned long flowWindowStart = 0;
bool flowLive[3] = {};

bool relayOn[3] = {};
bool screenCmd[3] = {};
bool switchClosed[3] = {};
bool switchRaw[3] = {};
unsigned long switchSince[3] = {};
unsigned long relayOnAt[3] = {};
unsigned long relayRunMs[3] = {};
unsigned long relaySliceAt[3] = {};
time_t relayLastClock[3] = {};
uint16_t sentRelay[3] = {0xFFFF, 0xFFFF, 0xFFFF};
unsigned long relayGuard = 0;
unsigned long configGuard = 0;
uint16_t sentWifiSlot = 0xFFFF;
uint16_t sentFlowScale[3] = {0xFFFF, 0xFFFF, 0xFFFF};
uint16_t sentPsiScale[5] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
bool relaysLive = false;
bool screenReady = false;

bool flushRunning = false;
unsigned long flushStartedAt = 0;
unsigned long nextFlushAt = 0;
unsigned long flushRunMs = FLUSH_ON_MS;
bool flushEnabled = true;
unsigned long flushIntervalMs = FLUSH_EVERY_MS;
unsigned long flushDurationMs = FLUSH_ON_MS;
bool chlorineEnabled = true;
float chlorineMinLpm = 0;
float chlorineHystLpm = 0;

bool pendingReport = false;
bool factorsDirty = false;
bool rulesDirty = false;
bool syncRequested = false;
bool netConsult = false;
bool mqttBusy = false;
bool totalsDirty = false;
uint8_t cfgPending = 0;
int netPhase = 0;
unsigned long lastSync = 0;
unsigned long syncWaitMs = SYNC_EVERY_MS;
unsigned long lastMqtt = 0;
unsigned long lastPressure = 0;
unsigned long lastTotalSave = 0;
time_t lastReadClock = 0;
int netTzSeconds = -7 * 3600;
char wifiTrying[33] = {};
unsigned long wifiBeginAt = 0;
bool wifiStarted = false;

void keepAlive();
void servicePumps(unsigned long now);
void dwinPublish(bool force);
void takeDwinFrame(const DwinFrame& frame);
void saveAdjust();
void backgroundSync(bool forceSend);

void markChanged() {
  pendingReport = true;
}

void IRAM_ATTR onFlowPulse(void* arg) {
  int index = (int)(uintptr_t)arg;
  if (index < 0 || index >= PHYS_COUNT) return;
  bool high = gpio_get_level((gpio_num_t)FLOW_PIN[index]) != 0;
  uint32_t now = micros();
  if (!high) {
    flowLowUs[index] = now;
    return;
  }
  uint32_t lowAt = flowLowUs[index];
  flowLowUs[index] = 0;
  if (lowAt == 0) return;
  uint32_t width = (uint32_t)(now - lowAt);
  if (width < FLOW_MIN_US || (uint32_t)(now - flowEdgeUs[index]) < FLOW_MIN_US) {
    flowNoise[index]++;
    return;
  }
  flowEdgeUs[index] = now;
  flowPulses[index]++;
}

void bindFlowPins() {
  for (int i = 0; i < PHYS_COUNT; i++) {
    int pin = FLOW_PIN[i];
    gpio_reset_pin((gpio_num_t)pin);
    pinMode(pin, INPUT_PULLUP);
    gpio_pullup_en((gpio_num_t)pin);
    gpio_pulldown_dis((gpio_num_t)pin);
    flowLowUs[i] = 0;
    attachInterruptArg(digitalPinToInterrupt(pin), onFlowPulse, (void*)(uintptr_t)i, CHANGE);
  }
  if (flowWindowStart == 0) flowWindowStart = millis();
}

void servicePulses() {
  unsigned long now = millis();
  if (now - flowWindowStart < 1000) return;
  noInterrupts();
  uint32_t pulses[PHYS_COUNT];
  for (int i = 0; i < PHYS_COUNT; i++) {
    pulses[i] = flowPulses[i];
    flowPulses[i] = 0;
    flowNoise[i] = 0;
  }
  interrupts();
  for (int i = 0; i < PHYS_COUNT; i++) {
    float liters = pulses[i] * pulseScale[i];
    flowTotal[i] += liters;
    if (liters > 0.0f) {
      totalsDirty = true;
      markChanged();
    }
    flowLpm[i] = liters * 60.0f;
    bool live = pulses[i] > 0;
    if (live != flowLive[i]) markChanged();
    flowLive[i] = live;
  }
  flowWindowStart = now;
}

void initPumps() {
  for (int i = 0; i < RELAY_COUNT; i++) {
    pinMode(RELAY_PIN[i], OUTPUT);
    digitalWrite(RELAY_PIN[i], LOW);
    if (SWITCH_PIN[i] < 0) continue;
    pinMode(SWITCH_PIN[i], INPUT_PULLUP);
    switchRaw[i] = digitalRead(SWITCH_PIN[i]) == LOW;
    switchClosed[i] = switchRaw[i];
    switchSince[i] = millis();
  }
}

bool chlorineWant() {
  if (!chlorineEnabled) return false;
  float lpm = flowLpm[0];
  if (chlorineMinLpm <= 0.0f) return lpm > 0.05f;
  float minOff = chlorineMinLpm - chlorineHystLpm;
  if (minOff < 0.0f) minOff = 0.0f;
  if (relayOn[1]) return lpm > minOff || (minOff == 0.0f && lpm > 0.0f);
  return lpm > chlorineMinLpm;
}

void serviceFlush(unsigned long now) {
  if (flushRunning) {
    if (now - flushStartedAt >= flushRunMs) {
      flushRunning = false;
      nextFlushAt = flushStartedAt + flushIntervalMs;
      markChanged();
      Serial.println("[FLUSH] fin");
    }
    return;
  }
  if (!flushEnabled) return;
  if (nextFlushAt == 0) nextFlushAt = now + flushIntervalMs;
  if ((long)(now - nextFlushAt) >= 0) {
    flushRunning = true;
    flushStartedAt = now;
    flushRunMs = flushDurationMs < 1000 ? 1000 : flushDurationMs;
    markChanged();
    Serial.printf("[FLUSH] inicio %lu s\n", flushRunMs / 1000);
  }
}

void servicePumps(unsigned long now) {
  serviceFlush(now);
  for (int i = 0; i < RELAY_COUNT; i++) {
    if (SWITCH_PIN[i] < 0) continue;
    bool next = digitalRead(SWITCH_PIN[i]) == LOW;
    if (next != switchRaw[i]) {
      switchRaw[i] = next;
      switchSince[i] = now;
    } else if (now - switchSince[i] >= 40) {
      switchClosed[i] = switchRaw[i];
    }
  }
  for (int i = 0; i < RELAY_COUNT; i++) {
    bool want = false;
    if (i == 1) want = chlorineWant() || screenCmd[1];
    else if (i == 2) want = switchClosed[i] || (flushEnabled && flushRunning) || screenCmd[2];
    else want = switchClosed[i] || screenCmd[0];
    if (want != relayOn[i]) {
      relayOn[i] = want;
      if (want) {
        relayOnAt[i] = now;
        relaySliceAt[i] = now;
        time_t clock = time(nullptr);
        relayLastClock[i] = clock > 1700000000 ? clock : 0;
        totalsDirty = true;
      } else {
        if (relaySliceAt[i]) relayRunMs[i] += now - relaySliceAt[i];
        relaySliceAt[i] = 0;
      }
      markChanged();
      Serial.printf("[PIN] %s GPIO %d %s\n", RELAY_NAME[i], RELAY_PIN[i], want ? "ON" : "OFF");
    }
    digitalWrite(RELAY_PIN[i], want ? HIGH : LOW);
  }
}

void initPressure() {
  analogReadResolution(12);
  for (int i = 0; i < PRESSURE_COUNT; i++) analogSetPinAttenuation(PRESSURE_PIN[i], ADC_11db);
}

int samplePin(int pin) {
  pinMode(pin, INPUT);
  analogSetPinAttenuation(pin, ADC_11db);
  delayMicroseconds(300);
  uint32_t sum = 0;
  for (int s = 0; s < 4; s++) sum += analogRead(pin);
  return (int)(sum / 4);
}

float adjustPsi(float psi) {
  if (psi <= 20.0f) return psi;
  return 20.0f + (psi - 20.0f) * (34.0f / 48.0f);
}

void readPressure() {
  for (int i = 0; i < PRESSURE_COUNT; i++) {
    float volts = samplePin(PRESSURE_PIN[i]) * (3.3f / 4095.0f);
    float milliamp = (volts / 150.0f) * 1000.0f;
    float span = (milliamp - 4.0f) / 16.0f;
    if (span < 0.0f) span = 0.0f;
    float rawPsi = span * PRESSURE_MPA[i] * 145.038f * (18.0f / 22.0f);
    float next = adjustPsi(rawPsi) * pressureScale[i];
    bool valid = milliamp >= 3.5f && milliamp <= 22.0f && next <= 200.0f;
    if (valid != pressureValid[i] || (valid && fabsf(next - psiLive[i]) >= 0.5f)) markChanged();
    psiLive[i] = next;
    pressureValid[i] = valid;
  }
}

uint8_t pressureLevel(int index) {
  if (!alarmEnabled[index] || !pressureValid[index]) return 0;
  float psi = psiLive[index];
  if (psi < alarmMin[index] || psi > alarmMax[index]) return 3;
  if (psi < alarmMin[index] + alarmMargin[index] || psi > alarmMax[index] - alarmMargin[index]) return 2;
  return 1;
}

int physSlot(int index) {
  if (index >= 1 && index <= 3) return index - 1;
  return -1;
}

float flowRate(int index) {
  int slot = physSlot(index);
  if (slot >= 0) return flowLpm[slot];
  if (index >= 0 && index < 5) return apiFlow[index].lpm;
  return 0.0f;
}

uint8_t flowSemaphore(int index) {
  if (index < 0 || index >= 5 || !flowAlarmOn[index]) return 0;
  float lpm = flowRate(index);
  if (lpm < flowAlarmMin[index] || lpm > flowAlarmMax[index]) return 3;
  if (lpm < flowAlarmMin[index] + flowAlarmMargin[index] || lpm > flowAlarmMax[index] - flowAlarmMargin[index]) return 2;
  return 1;
}

void watchStates() {
  static uint8_t seenPsi[5] = {255, 255, 255, 255, 255};
  static uint8_t seenFlow[5] = {255, 255, 255, 255, 255};
  for (int i = 0; i < PRESSURE_COUNT; i++) {
    uint8_t level = pressureValid[i] ? pressureLevel(i) : 0;
    if (seenPsi[i] != 255 && level != seenPsi[i]) markChanged();
    seenPsi[i] = level;
  }
  for (int i = 0; i < 5; i++) {
    uint8_t level = flowSemaphore(i);
    if (seenFlow[i] != 255 && level != seenFlow[i]) markChanged();
    seenFlow[i] = level;
  }
}

void copyText(char* dest, size_t n, const char* text) {
  if (!text) text = "";
  strncpy(dest, text, n - 1);
  dest[n - 1] = 0;
}

void factoryNet() {
  copyText(wifiSsid[0], sizeof(wifiSsid[0]), WIFI_SSID);
  copyText(wifiPass[0], sizeof(wifiPass[0]), WIFI_PASS);
  copyText(wifiSsid[1], sizeof(wifiSsid[1]), WIFI_SSID2);
  copyText(wifiPass[1], sizeof(wifiPass[1]), WIFI_PASS2);
  copyText(wifiSsid[2], sizeof(wifiSsid[2]), WIFI_SSID3);
  copyText(wifiPass[2], sizeof(wifiPass[2]), WIFI_PASS3);
}

void elegirRed(const char** ssid, const char** pass) {
  int slot = wifiSlot;
  if (slot == 4 && wifiCustom[0]) {
    *ssid = wifiCustom;
    *pass = wifiCustomPass;
    return;
  }
  if (slot < 1 || slot > 3) slot = 3;
  *ssid = wifiSsid[slot - 1];
  *pass = wifiPass[slot - 1];
}

void wifiKeep() {
  const char* ssid = WIFI_SSID;
  const char* pass = WIFI_PASS;
  elegirRed(&ssid, &pass);
  if (WiFi.status() == WL_CONNECTED) {
    String current = WiFi.SSID();
    if (current.length() == 0 || current == ssid) {
      bool recovered = wifiStarted || netPhase == 0;
      wifiStarted = false;
      if (netPhase == 0) netPhase = 1;
      if (recovered) {
        lastSync = 0;
        syncWaitMs = SYNC_RETRY_MS;
      }
      return;
    }
  }
  if (wifiStarted && strcmp(wifiTrying, ssid) == 0 && millis() - wifiBeginAt < 12000) return;
  if (wifiStarted || WiFi.status() == WL_CONNECTED) WiFi.disconnect(false);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  copyText(wifiTrying, sizeof(wifiTrying), ssid);
  wifiBeginAt = millis();
  wifiStarted = true;
  if (netPhase == 2) netPhase = 1;
  Serial.printf("[NET] red %d %s\n", wifiSlot, ssid);
  WiFi.begin(ssid, pass);
}

bool wifiReady() {
  wifiKeep();
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 12000) {
    keepAlive();
    delay(5);
  }
  if (WiFi.status() != WL_CONNECTED) {
    netPhase = 0;
    Serial.println("[NET] sin WiFi");
    return false;
  }
  wifiStarted = false;
  if (netPhase == 0) netPhase = 1;
  return true;
}

int httpMonth(const char* text) {
  const char* names[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  for (int i = 0; i < 12; i++) {
    if (strncmp(text, names[i], 3) == 0) return i;
  }
  return -1;
}

void noteHttpDate(const String& raw) {
  int limit = raw.indexOf("\r\n\r\n");
  if (limit < 0) limit = (int)raw.length();
  int at = -1;
  for (int i = 0; i + 5 < limit; i++) {
    if (i > 0 && raw[i - 1] != '\n') continue;
    if (strncasecmp(raw.c_str() + i, "Date:", 5) != 0) continue;
    at = i + 5;
    break;
  }
  if (at < 0) return;
  while (at < limit && (raw[at] == ' ' || raw[at] == '\t')) at++;
  int day = 0, year = 0, hour = 0, minute = 0, second = 0;
  char month[4] = {0, 0, 0, 0};
  if (sscanf(raw.c_str() + at, "%*s %d %3s %d %d:%d:%d", &day, month, &year, &hour, &minute, &second) != 6) return;
  int mon = httpMonth(month);
  if (mon < 0 || day < 1 || year < 2024) return;
  int y = year;
  unsigned m = (unsigned)(mon + 1);
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const long days = (long)era * 146097L + (long)doe - 719468L;
  time_t stamp = (time_t)days * 86400L + hour * 3600L + minute * 60L + second;
  if (stamp < 1700000000) return;
  struct timeval tv = {stamp, 0};
  settimeofday(&tv, nullptr);
}

void rememberZone(const char* tz) {
  if (!tz || (tz[0] != '-' && tz[0] != '+' && (tz[0] < '0' || tz[0] > '9'))) return;
  int sign = 1;
  const char* p = tz;
  if (*p == '-') {
    sign = -1;
    p++;
  } else if (*p == '+') {
    p++;
  }
  int hours = atoi(p);
  int mins = 0;
  const char* colon = strchr(p, ':');
  if (colon) mins = atoi(colon + 1);
  netTzSeconds = sign * (hours * 3600 + mins * 60);
  char posix[12];
  snprintf(posix, sizeof(posix), "UTC%d", -netTzSeconds / 3600);
  setenv("TZ", posix, 1);
  tzset();
}

int headerValue(const String& headers, const char* name) {
  String key = String(name) + ":";
  int at = 0;
  while (at < (int)headers.length()) {
    int line = headers.indexOf("\r\n", at);
    if (line < 0) line = headers.length();
    if (line - at >= (int)key.length() && headers.substring(at, at + key.length()).equalsIgnoreCase(key)) {
      return headers.substring(at + key.length(), line).toInt();
    }
    at = line + 2;
  }
  return -1;
}

bool headerHas(const String& headers, const char* name, const char* value) {
  String key = String(name) + ":";
  int at = 0;
  while (at < (int)headers.length()) {
    int line = headers.indexOf("\r\n", at);
    if (line < 0) line = headers.length();
    if (line - at >= (int)key.length() && headers.substring(at, at + key.length()).equalsIgnoreCase(key)) {
      String field = headers.substring(at + key.length(), line);
      field.toLowerCase();
      return field.indexOf(value) >= 0;
    }
    at = line + 2;
  }
  return false;
}

String decodeChunked(const String& body) {
  String out;
  out.reserve(body.length());
  int i = 0;
  while (i < (int)body.length()) {
    int line = body.indexOf("\r\n", i);
    if (line < 0) break;
    int size = (int)strtol(body.substring(i, line).c_str(), nullptr, 16);
    if (size <= 0) break;
    i = line + 2;
    if (i + size > (int)body.length()) {
      out += body.substring(i);
      break;
    }
    out += body.substring(i, i + size);
    i += size;
    if (i + 1 < (int)body.length() && body[i] == '\r') i += 2;
  }
  return out;
}

bool httpComplete(const String& raw) {
  int bodyAt = raw.indexOf("\r\n\r\n");
  if (bodyAt < 0) return false;
  String headers = raw.substring(0, bodyAt);
  String body = raw.substring(bodyAt + 4);
  if (headerHas(headers, "Transfer-Encoding", "chunked")) {
    return body.indexOf("\r\n0\r\n") >= 0 || body.startsWith("0\r\n");
  }
  int length = headerValue(headers, "Content-Length");
  if (length >= 0) return (int)body.length() >= length;
  return false;
}

int httpCall(const char* method, const String& path, const String& body, const char* bearer, String& response) {
  response = "";
  if (!wifiReady()) return -1;
  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(10);
  client.setTimeout(12);
  keepAlive();
  if (!client.connect(API_HOST, 443)) return -1;
  keepAlive();
  String req;
  req.reserve(body.length() + 256);
  req += method;
  req += ' ';
  req += path;
  req += " HTTP/1.1\r\nHost: ";
  req += API_HOST;
  req += "\r\nContent-Type: application/json\r\nAccept-Encoding: identity\r\nConnection: close\r\n";
  if (bearer && bearer[0]) {
    req += "Authorization: Bearer ";
    req += bearer;
    req += "\r\n";
  }
  req += "Content-Length: ";
  req += String(body.length());
  req += "\r\n\r\n";
  req += body;
  client.print(req);
  String raw;
  raw.reserve(12288);
  unsigned long start = millis();
  while (millis() - start < 12000) {
    while (client.available()) {
      raw += (char)client.read();
      if (raw.length() > 24000) break;
    }
    if (raw.length() > 24000) break;
    if (httpComplete(raw)) break;
    if (!client.connected() && !client.available()) break;
    keepAlive();
    delay(5);
  }
  client.stop();
  noteHttpDate(raw);
  int s1 = raw.indexOf(' ');
  int s2 = raw.indexOf(' ', s1 + 1);
  int code = (s1 < 0 || s2 <= s1) ? -1 : raw.substring(s1 + 1, s2).toInt();
  int bodyAt = raw.indexOf("\r\n\r\n");
  if (bodyAt < 0) return code;
  String headers = raw.substring(0, bodyAt);
  response = raw.substring(bodyAt + 4);
  if (headerHas(headers, "Transfer-Encoding", "chunked")) response = decodeChunked(response);
  int brace = response.indexOf('{');
  if (brace > 0) response = response.substring(brace);
  return code;
}

bool login(char* token, size_t tokenSize) {
  JsonDocument doc;
  doc["email"] = API_EMAIL;
  doc["password"] = API_PASSWORD;
  String payload;
  serializeJson(doc, payload);
  String response;
  int code = httpCall("POST", "/api/v1.0/auth/login", payload, "", response);
  Serial.printf("[NET] login %d\n", code);
  if (code < 200 || code >= 300) return false;
  int key = response.indexOf("\"token\"");
  if (key < 0) key = response.indexOf("\"accessToken\"");
  int colon = key < 0 ? -1 : response.indexOf(':', key);
  int q1 = colon < 0 ? -1 : response.indexOf('"', colon);
  int q2 = q1 < 0 ? -1 : response.indexOf('"', q1 + 1);
  if (q1 < 0 || q2 <= q1 || q2 - q1 >= (int)tokenSize) return false;
  response.substring(q1 + 1, q2).toCharArray(token, tokenSize);
  return token[0] != 0;
}

bool readNumber(JsonVariant value, float& out) {
  if (value.isNull() || value.is<bool>() || value.is<const char*>()) return false;
  out = value.as<float>();
  return out >= 0.0f;
}

void pushTitle() {
  const char* name = apiName[0] ? apiName : deviceId;
  dwinWriteText(VP_TITLE, name, 16);
}

void takeControllerName(JsonDocument& doc) {
  const char* top = doc["name"] | "";
  if (!top[0]) top = doc["controller_name"] | "";
  if (top[0]) copyText(apiName, sizeof(apiName), top);
  pushTitle();
}

void rememberProduct(JsonDocument& doc) {
  const char* raw = doc["product_device_id"] | "";
  size_t n = 0;
  for (size_t i = 0; raw[i] && n + 1 < sizeof(productDevice); i++) {
    char c = raw[i];
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (ok) productDevice[n++] = c;
  }
  productDevice[n] = 0;
}

void takeFlowAlarm(int index, JsonObject flow) {
  JsonObject alarm = flow["alarm"].as<JsonObject>();
  if (alarm.isNull()) {
    flowAlarmOn[index] = false;
    return;
  }
  flowAlarmOn[index] = alarm["enabled"] | false;
  flowAlarmMin[index] = alarm["min_lpm"] | 0.0f;
  flowAlarmMax[index] = alarm["max_lpm"] | 60.0f;
  flowAlarmMargin[index] = alarm["margin_lpm"] | 5.0f;
}

void applyFlow(int index, JsonObject flow) {
  takeFlowAlarm(index, flow);
  int slot = physSlot(index);
  if (slot >= 0) {
    float scale = 0;
    if (!factorsDirty && readNumber(flow["liters_per_pulse"], scale) && scale > 0.0f && scale <= 100.0f) {
      pulseScale[slot] = scale;
    }
    return;
  }
  float total = 0;
  float rate = 0;
  if (readNumber(flow["liters"], total)) {
    apiFlow[index].liters = total / 1000.0f;
    apiFlow[index].hasLiters = true;
  }
  if (readNumber(flow["lpm"], rate)) apiFlow[index].lpm = rate / 1000.0f;
}

void applyRelayRules(JsonDocument& doc) {
  if (rulesDirty) return;
  JsonArray relays = doc["rules"]["relays"].as<JsonArray>();
  if (relays.isNull()) return;
  for (JsonObject relay : relays) {
    int id = relay["id"] | 0;
    const char* mode = relay["mode"] | "";
    if (id == 3 && strcmp(mode, "timer") == 0) {
      unsigned long interval = relay["interval_ms"] | 0;
      unsigned long duration = relay["duration_ms"] | 0;
      if (interval < FLUSH_MIN_MS || interval > FLUSH_MAX_MS || duration < 1000 || duration >= interval) continue;
      bool enabled = relay["enabled"] | true;
      if (!flushRunning && interval != flushIntervalMs) nextFlushAt = millis() + interval;
      flushIntervalMs = interval;
      flushDurationMs = duration;
      flushEnabled = enabled;
    } else if (id == 2 && strcmp(mode, "flow") == 0) {
      chlorineMinLpm = relay["min_lpm"] | 0.0f;
      chlorineHystLpm = relay["hyst_lpm"] | 0.0f;
      if (chlorineMinLpm < 0.0f) chlorineMinLpm = 0.0f;
      if (chlorineHystLpm < 0.0f) chlorineHystLpm = 0.0f;
      chlorineEnabled = relay["enabled"] | true;
    }
  }
}

void applyPressureAlarms(JsonDocument& doc) {
  JsonObject alarms = doc["rules"]["pressure_alarms"].as<JsonObject>();
  if (alarms.isNull()) return;
  JsonArray sensors = alarms["sensors"].as<JsonArray>();
  if (sensors.isNull()) return;
  for (JsonObject sensor : sensors) {
    int index = (sensor["sensor"] | 0) - 1;
    if (index < 0 || index >= PRESSURE_COUNT) continue;
    alarmEnabled[index] = sensor["enabled"] | false;
    alarmMin[index] = sensor["min_psi"] | 20.0f;
    alarmMax[index] = sensor["max_psi"] | 80.0f;
    alarmMargin[index] = sensor["margin_psi"] | 5.0f;
    float scale = 1.0f;
    if (!factorsDirty && readNumber(sensor["scale"], scale) && scale >= 0.5f && scale <= 1.5f) {
      pressureScale[index] = scale;
    }
    alarmChannel[index] = alarmEnabled[index] ? 1 : 0;
  }
}

bool loadController(const char* token) {
  String path = String("/api/v1.0/controllers/") + deviceId;
  String response;
  int code = httpCall("GET", path, "", token, response);
  Serial.printf("[NET] controlador %d, %u bytes\n", code, (unsigned)response.length());
  if (code < 200 || code >= 300) return false;
  JsonDocument doc;
  if (deserializeJson(doc, response)) {
    Serial.println("[NET] JSON invalido");
    return false;
  }
  takeControllerName(doc);
  rememberProduct(doc);
  rememberZone(doc["time_zone"] | "-07:00");
  int index = 0;
  for (JsonObject flow : doc["rules"]["flows"].as<JsonArray>()) {
    if (index >= 5) break;
    applyFlow(index, flow);
    index++;
  }
  applyRelayRules(doc);
  applyPressureAlarms(doc);
  netPhase = 2;
  return true;
}

bool pushSettings(const char* token) {
  if (!factorsDirty && !rulesDirty) return true;
  String path = String("/api/v1.0/controllers/") + deviceId;
  String response;
  int code = httpCall("GET", path, "", token, response);
  if (code < 200 || code >= 300) return false;
  JsonDocument doc;
  if (deserializeJson(doc, response) || doc["rules"].isNull()) return false;
  int index = 0;
  for (JsonObject flow : doc["rules"]["flows"].as<JsonArray>()) {
    if (index >= 1 && index <= 3) flow["liters_per_pulse"] = pulseScale[index - 1];
    index++;
  }
  for (JsonObject sensor : doc["rules"]["pressure_alarms"]["sensors"].as<JsonArray>()) {
    int sensorIndex = (sensor["sensor"] | 0) - 1;
    if (sensorIndex >= 0 && sensorIndex < PRESSURE_COUNT) sensor["scale"] = pressureScale[sensorIndex];
  }
  for (JsonObject relay : doc["rules"]["relays"].as<JsonArray>()) {
    int id = relay["id"] | 0;
    if (id == 2) {
      relay["enabled"] = chlorineEnabled;
      relay["min_lpm"] = chlorineMinLpm;
      relay["hyst_lpm"] = chlorineHystLpm;
    } else if (id == 3) {
      relay["enabled"] = flushEnabled;
      relay["interval_ms"] = flushIntervalMs;
      relay["duration_ms"] = flushDurationMs;
    }
  }
  JsonDocument body;
  body["rules"] = doc["rules"];
  String payload;
  serializeJson(body, payload);
  String reply;
  code = httpCall("PATCH", path, payload, token, reply);
  Serial.printf("[CFG] ajustes al portal %d\n", code);
  if (code < 200 || code >= 300) return false;
  factorsDirty = false;
  rulesDirty = false;
  saveAdjust();
  return true;
}

bool alarmNeedsReport(int index, uint8_t level) {
  if (!alarmEnabled[index] || alarmChannel[index] == 0 || level == 0 || level == sentLevel[index]) return false;
  if (level >= 2) return true;
  return sentLevel[index] >= 2;
}

void reportAlarms(const char* token) {
  if (!token || !token[0]) return;
  for (int i = 0; i < PRESSURE_COUNT; i++) {
    uint8_t level = pressureLevel(i);
    if (!alarmNeedsReport(i, level)) continue;
    JsonDocument body;
    body["sensor"] = i + 1;
    body["psi"] = psiLive[i];
    body["level"] = level == 3 ? "alarm" : level == 2 ? "warn" : "ok";
    String payload;
    serializeJson(body, payload);
    String path = String("/api/v1.0/controllers/") + deviceId + "/pressure-alarm";
    String response;
    int code = httpCall("POST", path, payload, token, response);
    if (code >= 200 && code < 300) sentLevel[i] = level;
  }
  for (int i = 0; i < 5; i++) {
    uint8_t level = flowSemaphore(i);
    if (!flowAlarmOn[i] || level == 0 || level == sentFlowLevel[i]) continue;
    if (level < 2 && sentFlowLevel[i] < 2) continue;
    JsonDocument body;
    body["kind"] = "flow";
    body["sensor"] = i + 1;
    body["lpm"] = flowRate(i);
    body["level"] = level == 3 ? "alarm" : level == 2 ? "warn" : "ok";
    String payload;
    serializeJson(body, payload);
    String path = String("/api/v1.0/controllers/") + deviceId + "/pressure-alarm";
    String response;
    int code = httpCall("POST", path, payload, token, response);
    if (code >= 200 && code < 300) sentFlowLevel[i] = level;
  }
}

bool writeMqttText(WiFiClient& client, const char* text) {
  size_t n = strlen(text);
  uint8_t len[2] = {(uint8_t)(n >> 8), (uint8_t)n};
  return client.write(len, 2) == 2 && client.write((const uint8_t*)text, n) == n;
}

void armReportWindow() {
  for (int i = 0; i < PHYS_COUNT; i++) reportBase[i] = flowTotal[i];
  reportStart = millis();
}

float windowLiters(int index) {
  float delta = flowTotal[index] - reportBase[index];
  return delta > 0.0f ? delta : 0.0f;
}

bool publishMqtt() {
  if (!wifiReady()) return false;
  WiFiClientSecure client;
  client.setCertificate(MQTT_CLIENT_CERT);
  client.setPrivateKey(MQTT_CLIENT_KEY);
  client.useBuiltinCACertBundle();
  keepAlive();
  if (!client.connect("tiwatermqtt.eastus-1.ts.eventgrid.azure.net", 8883, 8000)) {
    Serial.println("[MQTT] sin broker");
    return false;
  }
  keepAlive();
  const char* clientId = "lcc-mqtt-mocker";
  const char* user = "lcc-mqtt-mocker";
  uint8_t remaining = 10 + 2 + strlen(clientId) + 2 + strlen(user);
  uint8_t head[] = {0x10, remaining, 0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04, 0x82, 0x00, 0x0F};
  client.write(head, sizeof(head));
  writeMqttText(client, clientId);
  writeMqttText(client, user);
  uint8_t ack[4] = {0, 0, 0, 0};
  int got = 0;
  unsigned long start = millis();
  while (got < 4 && millis() - start < 8000) {
    keepAlive();
    if (client.available()) {
      int n = client.read(ack + got, 4 - got);
      if (n > 0) got += n;
    }
    delay(5);
  }
  if (got < 4 || ack[0] != 0x20 || ack[3] != 0) {
    client.stop();
    return false;
  }
  unsigned long stamp = (unsigned long)time(nullptr);
  if (stamp < 1700000000UL) stamp = millis() / 1000UL;
  float minutes = (millis() - reportStart) / 60000.0f;
  if (minutes < 1.0f / 60.0f) minutes = 1.0f / 60.0f;
  float rate[3];
  for (int i = 0; i < PHYS_COUNT; i++) rate[i] = windowLiters(i) / minutes;
  float suma = rate[1] + rate[2];
  float eficiencia = suma > 0.0001f ? (rate[1] / suma) * 100.0f : 0.0f;
  char txt[8];
  JsonDocument out;
  out["source"] = "controlador";
  out["product"] = productDevice[0] ? productDevice : deviceId;
  out["device_id"] = deviceId;
  out["timestamp"] = stamp;
  snprintf(txt, sizeof(txt), "%.1f", apiFlow[0].lpm);
  out["flujo_entrada"] = txt;
  snprintf(txt, sizeof(txt), "%.1f", rate[0]);
  out["caudal_cruda"] = txt;
  snprintf(txt, sizeof(txt), "%.1f", rate[1]);
  out["flujo_produccion"] = txt;
  snprintf(txt, sizeof(txt), "%.1f", rate[2]);
  out["flujo_rechazo"] = txt;
  snprintf(txt, sizeof(txt), "%.1f", apiFlow[4].lpm);
  out["flujo_purificada"] = txt;
  char acum[3][12];
  for (int i = 0; i < 3; i++) snprintf(acum[i], sizeof(acum[i]), "%.2f", flowTotal[i]);
  out["acumulado_cruda"] = acum[0];
  out["acumulado_produccion"] = acum[1];
  out["acumulado_rechazo"] = acum[2];
  snprintf(txt, sizeof(txt), "%.1f", eficiencia);
  out["eficiencia"] = txt;
  char presionTxt[5][8];
  for (int i = 0; i < PRESSURE_COUNT; i++) {
    snprintf(presionTxt[i], sizeof(presionTxt[i]), "%.1f", pressureValid[i] ? psiLive[i] : 0.0f);
  }
  out["presion_in"] = presionTxt[0];
  out["presion_2"] = presionTxt[1];
  out["presion_3"] = presionTxt[2];
  out["presion_4"] = presionTxt[3];
  out["presion_5"] = presionTxt[4];
  out["relay_1"] = relayOn[0] ? 1 : 0;
  out["relay_2"] = relayOn[1] ? 1 : 0;
  out["relay_3"] = relayOn[2] ? 1 : 0;
  unsigned long nowMs = millis();
  char runTxt[3][8];
  for (int i = 0; i < RELAY_COUNT; i++) {
    unsigned long ms = relayRunMs[i];
    if (relayOn[i] && relaySliceAt[i]) ms += nowMs - relaySliceAt[i];
    snprintf(runTxt[i], sizeof(runTxt[i]), "%lu", ms / 1000UL);
  }
  out["relay_1_s"] = runTxt[0];
  out["relay_2_s"] = runTxt[1];
  out["relay_3_s"] = runTxt[2];
  out["relay_1_on"] = (long)relayLastClock[0];
  out["relay_2_on"] = (long)relayLastClock[1];
  out["relay_3_on"] = (long)relayLastClock[2];
  out["flush"] = flushRunning ? 1 : 0;
  char payload[1280];
  if (serializeJson(out, payload, sizeof(payload)) == 0) {
    client.stop();
    return false;
  }
  char topic[72];
  snprintf(topic, sizeof(topic), "tiwater/%s/data", deviceId);
  size_t rest = 2 + strlen(topic) + strlen(payload);
  uint8_t pub = 0x30;
  client.write(&pub, 1);
  do {
    uint8_t byte = rest % 128;
    rest /= 128;
    if (rest > 0) byte |= 0x80;
    client.write(byte);
  } while (rest > 0);
  writeMqttText(client, topic);
  client.write((const uint8_t*)payload, strlen(payload));
  client.flush();
  delay(20);
  uint8_t disc[] = {0xE0, 0x00};
  client.write(disc, 2);
  client.stop();
  unsigned long sentAt = millis();
  for (int i = 0; i < RELAY_COUNT; i++) {
    relayRunMs[i] = 0;
    relaySliceAt[i] = relayOn[i] ? sentAt : 0;
  }
  Serial.printf("[MQTT] muestra enviada %s\n", topic);
  return true;
}

void saveAdjust() {
  Preferences prefs;
  prefs.begin("aquatech", false);
  prefs.putBool("ready", true);
  prefs.putUChar("slot", (uint8_t)wifiSlot);
  prefs.putString("id", deviceId);
  prefs.putString("s4", wifiCustom);
  prefs.putString("p4", wifiCustomPass);
  prefs.putFloat("f0", pulseScale[0]);
  prefs.putFloat("f1", pulseScale[1]);
  prefs.putFloat("f2", pulseScale[2]);
  prefs.putFloat("k0", pressureScale[0]);
  prefs.putFloat("k1", pressureScale[1]);
  prefs.putFloat("k2", pressureScale[2]);
  prefs.putFloat("k3", pressureScale[3]);
  prefs.putFloat("k4", pressureScale[4]);
  prefs.putBool("factors", factorsDirty);
  prefs.putBool("rules", rulesDirty);
  prefs.putBool("flushOn", flushEnabled);
  prefs.putULong("flushMs", flushIntervalMs);
  prefs.putULong("flushRun", flushDurationMs);
  prefs.putBool("cloroOn", chlorineEnabled);
  prefs.putFloat("cloroMin", chlorineMinLpm);
  prefs.putFloat("cloroHy", chlorineHystLpm);
  prefs.putFloat("t0", flowTotal[0]);
  prefs.putFloat("t1", flowTotal[1]);
  prefs.putFloat("t2", flowTotal[2]);
  prefs.putULong("c0", (uint32_t)relayLastClock[0]);
  prefs.putULong("c1", (uint32_t)relayLastClock[1]);
  prefs.putULong("c2", (uint32_t)relayLastClock[2]);
  prefs.end();
  totalsDirty = false;
  lastTotalSave = millis();
}

void saveTotals() {
  if (!totalsDirty) return;
  Preferences prefs;
  prefs.begin("aquatech", false);
  prefs.putFloat("t0", flowTotal[0]);
  prefs.putFloat("t1", flowTotal[1]);
  prefs.putFloat("t2", flowTotal[2]);
  prefs.putULong("c0", (uint32_t)relayLastClock[0]);
  prefs.putULong("c1", (uint32_t)relayLastClock[1]);
  prefs.putULong("c2", (uint32_t)relayLastClock[2]);
  prefs.end();
  totalsDirty = false;
  lastTotalSave = millis();
}

void loadAdjust() {
  factoryNet();
  Preferences prefs;
  prefs.begin("aquatech", true);
  if (prefs.getBool("ready", false)) {
    wifiSlot = prefs.getUChar("slot", 3);
    if (wifiSlot < 1 || wifiSlot > 4) wifiSlot = 3;
    String id = prefs.getString("id", deviceId);
    if (id.length() >= 4 && id.length() < sizeof(deviceId)) copyText(deviceId, sizeof(deviceId), id.c_str());
    String custom = prefs.getString("s4", "");
    String customPass = prefs.getString("p4", "");
    if (custom.length() > 0) copyText(wifiCustom, sizeof(wifiCustom), custom.c_str());
    if (customPass.length() > 0) copyText(wifiCustomPass, sizeof(wifiCustomPass), customPass.c_str());
    pulseScale[0] = prefs.getFloat("f0", pulseScale[0]);
    pulseScale[1] = prefs.getFloat("f1", pulseScale[1]);
    pulseScale[2] = prefs.getFloat("f2", pulseScale[2]);
    pressureScale[0] = prefs.getFloat("k0", pressureScale[0]);
    pressureScale[1] = prefs.getFloat("k1", pressureScale[1]);
    pressureScale[2] = prefs.getFloat("k2", pressureScale[2]);
    pressureScale[3] = prefs.getFloat("k3", pressureScale[3]);
    pressureScale[4] = prefs.getFloat("k4", pressureScale[4]);
    factorsDirty = prefs.getBool("factors", false);
    rulesDirty = prefs.getBool("rules", false);
    flushEnabled = prefs.getBool("flushOn", flushEnabled);
    flushIntervalMs = prefs.getULong("flushMs", flushIntervalMs);
    flushDurationMs = prefs.getULong("flushRun", flushDurationMs);
    chlorineEnabled = prefs.getBool("cloroOn", chlorineEnabled);
    chlorineMinLpm = prefs.getFloat("cloroMin", chlorineMinLpm);
    chlorineHystLpm = prefs.getFloat("cloroHy", chlorineHystLpm);
  }
  flowTotal[0] = prefs.getFloat("t0", 0.0f);
  flowTotal[1] = prefs.getFloat("t1", 0.0f);
  flowTotal[2] = prefs.getFloat("t2", 0.0f);
  relayLastClock[0] = prefs.getULong("c0", 0);
  relayLastClock[1] = prefs.getULong("c1", 0);
  relayLastClock[2] = prefs.getULong("c2", 0);
  prefs.end();
  if (flushIntervalMs < FLUSH_MIN_MS || flushIntervalMs > FLUSH_MAX_MS) flushIntervalMs = FLUSH_EVERY_MS;
  if (flushDurationMs < 5000UL) flushDurationMs = FLUSH_ON_MS;
  armReportWindow();
}

int dwinTenths(float value) {
  if (value < 0.0f) value = 0.0f;
  int scaled = (int)(value * 10.0f + 0.5f);
  return scaled > 32767 ? 32767 : scaled;
}

uint32_t dwinLiters(int index) {
  int slot = physSlot(index);
  float liters = 0.0f;
  if (slot >= 0) liters = flowTotal[slot];
  else if (index >= 0 && index < 5 && apiFlow[index].hasLiters) liters = apiFlow[index].liters;
  if (liters < 0.0f) liters = 0.0f;
  return (uint32_t)(liters + 0.5f);
}

float dwinRate(int index) {
  int slot = physSlot(index);
  if (slot >= 0) return flowLpm[slot];
  if (index >= 0 && index < 5) return apiFlow[index].lpm;
  return 0.0f;
}

uint16_t flowScaleWord(int slot) {
  int word = (int)(pulseScale[slot] * 3300.0f + 0.5f);
  if (word < 1) word = 1;
  if (word > 100) word = 100;
  return (uint16_t)word;
}

uint16_t psiScaleWord(int index) {
  int word = (int)(pressureScale[index] * 100.0f + 0.5f);
  if (word < 50) word = 50;
  if (word > 150) word = 150;
  return (uint16_t)word;
}

void formatRemain(char* buf, size_t n, unsigned long ms) {
  unsigned long sec = (ms + 999) / 1000;
  if (sec >= 3600) snprintf(buf, n, "%luh%02lu", sec / 3600, (sec % 3600) / 60);
  else if (sec >= 60) snprintf(buf, n, "%lu:%02lu", sec / 60, sec % 60);
  else snprintf(buf, n, "%lus", sec);
}

void formatWhen(time_t clock, char* buf, size_t n) {
  if (clock > 1700000000) {
    struct tm parts;
    localtime_r(&clock, &parts);
    snprintf(buf, n, "%02d-%02d %02d:%02d", parts.tm_mday, parts.tm_mon + 1, parts.tm_hour, parts.tm_min);
    return;
  }
  snprintf(buf, n, "Sin dato");
}

unsigned long remainUntil(unsigned long last, unsigned long every) {
  if (last == 0) return every;
  unsigned long elapsed = millis() - last;
  return elapsed >= every ? 0 : every - elapsed;
}

unsigned long flushRemainMs() {
  if (switchClosed[2]) return 0;
  if (!flushEnabled) return 0;
  if (flushRunning) {
    unsigned long elapsed = millis() - flushStartedAt;
    return elapsed >= flushRunMs ? 0 : flushRunMs - elapsed;
  }
  if (nextFlushAt == 0) return 0;
  long left = (long)(nextFlushAt - millis());
  return left < 0 ? 0 : (unsigned long)left;
}

void pushCountdowns() {
  static unsigned long lastPush = 0;
  unsigned long now = millis();
  if (now - lastPush < 1000) return;
  lastPush = now;
  char syncTxt[16];
  char mqttTxt[16];
  char flushTxt[16];
  formatRemain(syncTxt, sizeof(syncTxt), remainUntil(lastSync, syncWaitMs));
  formatRemain(mqttTxt, sizeof(mqttTxt), remainUntil(lastMqtt, SYNC_EVERY_MS));
  if (flushRunning) {
    char left[12];
    formatRemain(left, sizeof(left), flushRemainMs());
    snprintf(flushTxt, sizeof(flushTxt), "lava %s", left);
  } else if (!flushEnabled) {
    snprintf(flushTxt, sizeof(flushTxt), "off");
  } else {
    formatRemain(flushTxt, sizeof(flushTxt), flushRemainMs());
  }
  dwinWriteText(VP_SYNC_LEFT, syncTxt, 8);
  dwinWriteText(VP_MQTT_LEFT, mqttTxt, 8);
  dwinWriteText(VP_FLUSH_LEFT, flushTxt, 8);
  char readTxt[16];
  time_t nowClock = time(nullptr);
  if (nowClock > 1700000000) lastReadClock = nowClock;
  formatWhen(lastReadClock, readTxt, sizeof(readTxt));
  dwinWriteText(VP_LAST_READ, readTxt, 8);
  for (int i = 0; i < RELAY_COUNT; i++) {
    char onTxt[16];
    formatWhen(relayLastClock[i], onTxt, sizeof(onTxt));
    dwinWriteText(VP_PUMP_ON + i * 8, onTxt, 8);
  }
}

void cfgPushSecrets() {
  dwinWriteText(VP_WIFI_SSID, wifiCustom, DWIN_TEXT_WORDS);
  dwinWriteText(VP_WIFI_PASS, wifiCustomPass, DWIN_TEXT_WORDS);
  dwinWriteText(0x2440, wifiSsid[0], DWIN_TEXT_WORDS);
  dwinWriteText(0x2450, wifiSsid[1], DWIN_TEXT_WORDS);
  dwinWriteText(0x2460, wifiSsid[2], DWIN_TEXT_WORDS);
  dwinWriteText(VP_DEVICE, deviceId, DWIN_ID_WORDS);
  pushTitle();
  dwinWrite16(VP_WIFI_SLOT, (uint16_t)wifiSlot);
  sentWifiSlot = (uint16_t)wifiSlot;
  configGuard = millis() + 800;
}

void dwinPushConfig() {
  uint16_t cloro[3] = {(uint16_t)(chlorineEnabled ? 1 : 0), (uint16_t)dwinTenths(chlorineMinLpm), (uint16_t)dwinTenths(chlorineHystLpm)};
  unsigned long minutes = flushIntervalMs / 60000UL;
  unsigned long seconds = flushDurationMs / 1000UL;
  if (minutes < FLUSH_MIN_MINUTES) minutes = FLUSH_MIN_MINUTES;
  if (minutes > FLUSH_MAX_MINUTES) minutes = FLUSH_MAX_MINUTES;
  if (seconds < 5) seconds = 5;
  if (seconds > 180) seconds = 180;
  uint16_t lavado[3] = {(uint16_t)(flushEnabled ? 1 : 0), (uint16_t)minutes, (uint16_t)seconds};
  dwinWrite(VP_CLORO, cloro, 3);
  dwinWrite(VP_FLUSH, lavado, 3);
  uint16_t caudal[3];
  uint16_t presion[5];
  for (int i = 0; i < 3; i++) {
    caudal[i] = flowScaleWord(i);
    sentFlowScale[i] = caudal[i];
  }
  for (int i = 0; i < 5; i++) {
    presion[i] = psiScaleWord(i);
    sentPsiScale[i] = presion[i];
  }
  dwinWrite(VP_FLOW_SCALE, caudal, 3);
  dwinWrite(VP_PSI_SCALE, presion, 5);
  configGuard = millis() + 400;
}

bool cfgReadWord(uint16_t vp, uint16_t* value) {
  DwinFrame frame;
  if (!dwinAskWait(vp, 1, frame, 350) || frame.count < 1) return false;
  *value = frame.word[0];
  return true;
}

bool cfgReadText(uint16_t vp, uint8_t words, char* dest, size_t n) {
  DwinFrame frame;
  dest[0] = 0;
  if (!dwinAskWait(vp, words, frame, 350)) return false;
  dwinText(frame, dest, n);
  return dest[0] != 0;
}

void cfgSave() {
  char text[44];
  if (cfgReadText(VP_WIFI_SSID, DWIN_TEXT_WORDS, text, sizeof(text))) copyText(wifiCustom, sizeof(wifiCustom), text);
  if (cfgReadText(VP_WIFI_PASS, DWIN_TEXT_WORDS, text, sizeof(text))) copyText(wifiCustomPass, sizeof(wifiCustomPass), text);
  if (cfgReadText(VP_DEVICE, DWIN_ID_WORDS, text, sizeof(text)) && strlen(text) >= 4) copyText(deviceId, sizeof(deviceId), text);
  uint16_t slotWord = 0;
  if (cfgReadWord(VP_WIFI_SLOT, &slotWord) && slotWord >= 1 && slotWord <= 4) wifiSlot = (int)slotWord;
  saveAdjust();
  pushTitle();
  netConsult = true;
  sessionToken[0] = 0;
}

void applyScreenWord(uint16_t vp, uint16_t value) {
  if (vp >= VP_RELE && vp < VP_RELE + RELAY_COUNT) {
    int index = vp - VP_RELE;
    if (!relaysLive) return;
    if (sentRelay[index] != 0xFFFF && value == sentRelay[index]) return;
    if (sentRelay[index] != 0xFFFF && (long)(millis() - relayGuard) < 0) return;
    bool next = value != 0;
    if (screenCmd[index] == next) return;
    screenCmd[index] = next;
    servicePumps(millis());
    return;
  }
  if (vp == VP_CFG + 1) {
    if (value == 2) cfgPending = 2;
    return;
  }
  if (vp == VP_SYNC) {
    if (value == 1) syncRequested = true;
    return;
  }
  bool guarded = (long)(millis() - configGuard) < 0;
  if (vp == VP_WIFI_SLOT) {
    if (sentWifiSlot == 0xFFFF || guarded || value == sentWifiSlot) return;
    if (value < 1 || value > 4 || value == (uint16_t)wifiSlot) return;
    wifiSlot = value;
    sentWifiSlot = value;
    saveAdjust();
    netConsult = true;
    sessionToken[0] = 0;
    return;
  }
  if (vp >= VP_FLOW_SCALE && vp < VP_FLOW_SCALE + 3) {
    if (guarded) return;
    int slot = vp - VP_FLOW_SCALE;
    if (value == sentFlowScale[slot] || value < 1 || value > 100) return;
    pulseScale[slot] = value / 3300.0f;
    sentFlowScale[slot] = value;
    factorsDirty = true;
    saveAdjust();
    markChanged();
    return;
  }
  if (vp >= VP_PSI_SCALE && vp < VP_PSI_SCALE + 5) {
    if (guarded) return;
    int index = vp - VP_PSI_SCALE;
    if (value == sentPsiScale[index] || value < 50 || value > 150) return;
    pressureScale[index] = value / 100.0f;
    sentPsiScale[index] = value;
    factorsDirty = true;
    saveAdjust();
    markChanged();
    return;
  }
  if (guarded) return;
  if (vp == VP_CLORO) {
    bool next = value != 0;
    if (chlorineEnabled == next) return;
    chlorineEnabled = next;
  } else if (vp == VP_CLORO + 1) {
    float next = value / 10.0f;
    if (chlorineMinLpm == next) return;
    chlorineMinLpm = next;
  } else if (vp == VP_CLORO + 2) {
    float next = value / 10.0f;
    if (chlorineHystLpm == next) return;
    chlorineHystLpm = next;
  } else if (vp == VP_FLUSH) {
    bool next = value != 0;
    if (flushEnabled == next) return;
    flushEnabled = next;
  } else if (vp == VP_FLUSH + 1) {
    if (value < FLUSH_MIN_MINUTES || value > FLUSH_MAX_MINUTES) return;
    unsigned long interval = value * 60000UL;
    if (interval == flushIntervalMs) return;
    if (!flushRunning) nextFlushAt = millis() + interval;
    flushIntervalMs = interval;
  } else if (vp == VP_FLUSH + 2) {
    if (value < 5 || value > 180) return;
    unsigned long duration = value * 1000UL;
    if (duration == flushDurationMs) return;
    flushDurationMs = duration;
  } else {
    return;
  }
  if (screenReady) {
    rulesDirty = true;
    saveAdjust();
    markChanged();
  }
}

void takeDwinFrame(const DwinFrame& frame) {
  if (frame.cmd != 0x83 || frame.count == 0) return;
  for (uint8_t i = 0; i < frame.count; i++) applyScreenWord(frame.vp + i, frame.word[i]);
}

void dwinPoll() {
  DwinFrame frame;
  while (dwinTake(frame)) takeDwinFrame(frame);
  if (cfgPending) {
    uint8_t action = cfgPending;
    cfgPending = 0;
    if (action == 2) cfgSave();
  }
  static uint8_t step = 0;
  static unsigned long lastAsk = 0;
  static unsigned long lastRelayAsk = 0;
  unsigned long now = millis();
  if ((unsigned long)(now - lastRelayAsk) >= 120) {
    lastRelayAsk = now;
    dwinAsk(VP_RELE, 3);
  }
  if ((unsigned long)(now - lastAsk) < 800) return;
  lastAsk = now;
  if (step == 0) dwinAsk(VP_CLORO, 3);
  else if (step == 1) dwinAsk(VP_FLUSH, 3);
  else if (step == 2) dwinAsk(VP_CFG + 1, 1);
  else if (step == 3) dwinAsk(VP_WIFI_SLOT, 1);
  else if (step == 4) dwinAsk(VP_FLOW_SCALE, 3);
  else if (step == 5) dwinAsk(VP_PSI_SCALE, 5);
  else dwinAsk(VP_SYNC, 1);
  step = (uint8_t)((step + 1) % 7);
}

void dwinPublish(bool force) {
  static int lastEnlace = -1;
  static int lastPsi[5] = {-1, -1, -1, -1, -1};
  static int lastAlarm[5] = {-1, -1, -1, -1, -1};
  static uint32_t lastLiters[5] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
  static int lastLpm[5] = {-1, -1, -1, -1, -1};
  int enlace = netPhase == 2 ? 1 : netPhase == 3 ? 2 : 0;
  if (force || enlace != lastEnlace) {
    dwinWrite16(VP_ENLACE, (uint16_t)enlace);
    lastEnlace = enlace;
  }
  uint16_t block[10];
  bool changed = force;
  for (int i = 0; i < PRESSURE_COUNT; i++) {
    int psi = pressureValid[i] ? dwinTenths(psiLive[i]) : 0;
    if (psi != lastPsi[i]) changed = true;
    lastPsi[i] = psi;
    block[i] = (uint16_t)psi;
  }
  if (changed) dwinWrite(VP_PSI, block, 5);
  changed = force;
  for (int i = 0; i < PRESSURE_COUNT; i++) {
    int level = pressureValid[i] ? (int)pressureLevel(i) : 0;
    if (level != lastAlarm[i]) changed = true;
    lastAlarm[i] = level;
    block[i] = (uint16_t)level;
  }
  if (changed) dwinWrite(VP_ALARMA, block, 5);
  static int lastFlowAlarm[5] = {-1, -1, -1, -1, -1};
  changed = force;
  for (int i = 0; i < 5; i++) {
    int level = (int)flowSemaphore(i);
    if (level != lastFlowAlarm[i]) changed = true;
    lastFlowAlarm[i] = level;
    block[i] = (uint16_t)level;
  }
  if (changed) dwinWrite(VP_FLUJO_ALARMA, block, 5);
  bool litersChanged = force;
  bool lpmChanged = force;
  uint16_t litersBlock[10];
  uint16_t lpmBlock[5];
  for (int i = 0; i < 5; i++) {
    uint32_t liters = dwinLiters(i);
    int lpm = dwinTenths(dwinRate(i));
    if (liters != lastLiters[i]) litersChanged = true;
    if (lpm != lastLpm[i]) lpmChanged = true;
    lastLiters[i] = liters;
    lastLpm[i] = lpm;
    litersBlock[i * 2] = (uint16_t)(liters >> 16);
    litersBlock[i * 2 + 1] = (uint16_t)liters;
    lpmBlock[i] = (uint16_t)lpm;
  }
  if (litersChanged) dwinWrite(VP_LITROS, litersBlock, 10);
  if (lpmChanged) dwinWrite(VP_LPM, lpmBlock, 5);
  bool wroteRelay = false;
  for (int i = 0; i < RELAY_COUNT; i++) {
    uint16_t value = relayOn[i] ? 1 : 0;
    if (!force && sentRelay[i] == value) continue;
    dwinWrite16(VP_RELE + i, value);
    sentRelay[i] = value;
    wroteRelay = true;
  }
  if (wroteRelay) relayGuard = millis() + 350;
  relaysLive = true;
  pushCountdowns();
}

void keepAlive() {
  dwinPoll();
  servicePulses();
  servicePumps(millis());
  if (screenReady) dwinPublish(false);
}

bool loginReady() {
  if (sessionToken[0]) return true;
  for (int attempt = 0; attempt < 3; attempt++) {
    if (login(sessionToken, sizeof(sessionToken))) return true;
    sessionToken[0] = 0;
    keepAlive();
    delay(250);
  }
  return false;
}

bool loadReady() {
  for (int attempt = 0; attempt < 3; attempt++) {
    if (!loginReady()) return false;
    if (loadController(sessionToken)) return true;
    sessionToken[0] = 0;
    keepAlive();
    delay(250);
  }
  return false;
}

void backgroundSync(bool forceSend) {
  Serial.println("[NET] sincroniza");
  keepAlive();
  if (!wifiReady()) {
    lastSync = millis();
    syncWaitMs = SYNC_RETRY_MS;
    return;
  }
  if ((factorsDirty || rulesDirty) && loginReady() && !pushSettings(sessionToken)) {
    sessionToken[0] = 0;
    if (loginReady()) pushSettings(sessionToken);
  }
  bool loaded = loadReady();
  if (loaded) {
    netPhase = 2;
    syncWaitMs = SYNC_EVERY_MS;
  } else if (WiFi.status() == WL_CONNECTED) {
    netPhase = 3;
    syncWaitMs = SYNC_RETRY_MS;
  } else {
    netPhase = 0;
    syncWaitMs = SYNC_RETRY_MS;
  }
  if (sessionToken[0]) reportAlarms(sessionToken);
  dwinPushConfig();
  bool sendNow = forceSend || pendingReport;
  if (sendNow) {
    mqttBusy = true;
    bool sent = publishMqtt();
    mqttBusy = false;
    if (sent) {
      armReportWindow();
      saveTotals();
      pendingReport = false;
      lastMqtt = millis();
    }
  }
  lastSync = millis();
  dwinPublish(true);
}

void setup() {
  Serial.begin(115200);
  factoryNet();
  loadAdjust();
  initPumps();
  initPressure();
  dwinBegin();
  bindFlowPins();
  rememberZone("-07:00");
  cfgPushSecrets();
  dwinPushConfig();
  readPressure();
  dwinPublish(true);
  screenReady = true;
  lastPressure = millis();
  WiFi.mode(WIFI_STA);
  wifiKeep();
  Serial.println("[DWIN] osmosis lista");
  backgroundSync(true);
}

void loop() {
  dwinPoll();
  servicePulses();
  servicePumps(millis());
  dwinPublish(false);
  unsigned long now = millis();
  if (now - lastPressure >= 5000) {
    readPressure();
    lastPressure = now;
  }
  watchStates();
  if (totalsDirty && now - lastTotalSave >= TOTAL_SAVE_MS) saveTotals();
  wifiKeep();
  if (netConsult) {
    netConsult = false;
    backgroundSync(true);
  } else if (syncRequested && !mqttBusy) {
    syncRequested = false;
    backgroundSync(true);
    dwinWrite16(VP_SYNC, 0);
  } else if (now - lastSync >= syncWaitMs) {
    backgroundSync(false);
  }
  delay(2);
}
