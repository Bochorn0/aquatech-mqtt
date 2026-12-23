#pragma once

// UART2 de la DGUS DMG80480C050. 115200 8N1, sin CRC.
// ESP32 GPIO 18 RX, GPIO 23 TX. GPIO 16 y 17 siguen siendo llave de bomba y flujo de rechazo.

#include <Arduino.h>

static const int DWIN_RX_PIN = 18;
static const int DWIN_TX_PIN = 23;

static const uint16_t VP_ENLACE = 0x2000;
static const uint16_t VP_PSI = 0x2010;
static const uint16_t VP_ALARMA = 0x2020;
static const uint16_t VP_FLUJO_ALARMA = 0x2130;
static const uint16_t VP_LITROS = 0x2100;
static const uint16_t VP_LPM = 0x2120;
static const uint16_t VP_RELE = 0x2200;
static const uint16_t VP_CLORO = 0x2300;
static const uint16_t VP_FLUSH = 0x2310;
static const uint16_t VP_CFG = 0x2400;
static const uint16_t VP_WIFI_SLOT = 0x2410;
static const uint16_t VP_WIFI_SSID = 0x2420;
static const uint16_t VP_WIFI_PASS = 0x2430;
static const uint16_t VP_DEVICE = 0x2480;
static const uint16_t VP_FLOW_SCALE = 0x24A0;
static const uint16_t VP_PSI_SCALE = 0x24B0;
static const uint16_t VP_TITLE = 0x24C0;
static const uint16_t VP_SYNC_LEFT = 0x24D0;
static const uint16_t VP_MQTT_LEFT = 0x24D8;
static const uint16_t VP_FLUSH_LEFT = 0x24E0;
static const uint16_t VP_SYNC = 0x24E8;
static const uint16_t VP_LAST_READ = 0x24F0;
static const uint16_t VP_PUMP_ON = 0x24F8;
static const uint8_t DWIN_TEXT_WORDS = 16;
static const uint8_t DWIN_ID_WORDS = 20;

struct DwinFrame {
  uint8_t cmd;
  uint16_t vp;
  uint8_t count;
  uint16_t word[24];
};

static bool dwinOpen = false;
static uint8_t dwinState = 0;
static uint8_t dwinLen = 0;
static uint8_t dwinPos = 0;
static uint8_t dwinBody[80];
static DwinFrame dwinHold[6];
static uint8_t dwinHoldCount = 0;

inline void dwinHoldFrame(const DwinFrame& frame) {
  if (dwinHoldCount < 6) dwinHold[dwinHoldCount++] = frame;
}

inline void dwinBegin() {
  Serial2.begin(115200, SERIAL_8N1, DWIN_RX_PIN, DWIN_TX_PIN);
  dwinOpen = true;
  dwinState = 0;
}

inline void dwinWrite(uint16_t vp, const uint16_t* words, uint8_t count) {
  if (!dwinOpen || count == 0 || count > 24) return;
  uint8_t raw[64];
  uint8_t n = 3 + count * 2;
  raw[0] = 0x5A;
  raw[1] = 0xA5;
  raw[2] = n;
  raw[3] = 0x82;
  raw[4] = vp >> 8;
  raw[5] = vp & 0xFF;
  for (uint8_t i = 0; i < count; i++) {
    raw[6 + i * 2] = words[i] >> 8;
    raw[7 + i * 2] = words[i] & 0xFF;
  }
  Serial2.write(raw, 6 + count * 2);
}

inline void dwinWrite16(uint16_t vp, uint16_t value) {
  dwinWrite(vp, &value, 1);
}

inline void dwinWriteText(uint16_t vp, const char* text, uint8_t words) {
  uint16_t block[24];
  if (words > 24) words = 24;
  for (uint8_t i = 0; i < words; i++) block[i] = 0;
  if (text) {
    for (uint8_t i = 0; text[i] && i < words * 2 - 1; i++) {
      uint8_t letter = (uint8_t)text[i];
      if (i & 1) block[i / 2] |= letter;
      else block[i / 2] = (uint16_t)letter << 8;
    }
  }
  dwinWrite(vp, block, words);
}

inline void dwinText(const DwinFrame& frame, char* out, size_t n) {
  size_t at = 0;
  if (n == 0) return;
  for (uint8_t i = 0; i < frame.count && at + 1 < n; i++) {
    char hi = (char)(frame.word[i] >> 8);
    char lo = (char)(frame.word[i] & 0xFF);
    if (hi == 0 || hi == (char)0xFF) break;
    out[at++] = hi;
    if (at + 1 >= n || lo == 0 || lo == (char)0xFF) break;
    out[at++] = lo;
  }
  out[at] = 0;
}

inline void dwinAsk(uint16_t vp, uint8_t count) {
  if (!dwinOpen || count == 0 || count > 24) return;
  uint8_t raw[7] = {0x5A, 0xA5, 0x04, 0x83, (uint8_t)(vp >> 8), (uint8_t)vp, count};
  Serial2.write(raw, 7);
}

inline bool dwinTakeUart(DwinFrame& frame) {
  if (!dwinOpen) return false;
  while (Serial2.available() > 0) {
    uint8_t b = Serial2.read();
    if (dwinState == 0) {
      if (b == 0x5A) dwinState = 1;
      continue;
    }
    if (dwinState == 1) {
      dwinState = b == 0xA5 ? 2 : (b == 0x5A ? 1 : 0);
      continue;
    }
    if (dwinState == 2) {
      dwinLen = b;
      dwinPos = 0;
      dwinState = (b > 0 && b <= sizeof(dwinBody)) ? 3 : 0;
      continue;
    }
    dwinBody[dwinPos++] = b;
    if (dwinPos < dwinLen) continue;
    dwinState = 0;
    frame.cmd = dwinBody[0];
    frame.vp = 0;
    frame.count = 0;
    if (frame.cmd == 0x83 && dwinLen >= 4) {
      frame.vp = ((uint16_t)dwinBody[1] << 8) | dwinBody[2];
      frame.count = dwinBody[3];
      if (frame.count > 24) frame.count = 24;
      for (uint8_t i = 0; i < frame.count; i++) {
        uint8_t at = 4 + i * 2;
        if (at + 1 >= dwinLen) {
          frame.count = i;
          break;
        }
        frame.word[i] = ((uint16_t)dwinBody[at] << 8) | dwinBody[at + 1];
      }
    }
    return true;
  }
  return false;
}

inline bool dwinTake(DwinFrame& frame) {
  if (!dwinOpen) return false;
  if (dwinHoldCount) {
    frame = dwinHold[0];
    for (uint8_t i = 1; i < dwinHoldCount; i++) dwinHold[i - 1] = dwinHold[i];
    dwinHoldCount--;
    return true;
  }
  return dwinTakeUart(frame);
}

inline bool dwinAskWait(uint16_t vp, uint8_t count, DwinFrame& frame, uint16_t timeoutMs) {
  dwinAsk(vp, count);
  unsigned long start = millis();
  while ((uint16_t)(millis() - start) < timeoutMs) {
    if (!dwinTakeUart(frame)) {
      delay(2);
      continue;
    }
    if (frame.cmd == 0x83 && frame.vp == vp && frame.count >= count) return true;
    dwinHoldFrame(frame);
  }
  return false;
}
