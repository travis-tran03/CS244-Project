// Room temperature monitor with threshold alert: BMP280 -> ESP32 -> Wi-Fi -> server -> dashboard.
//
// Every SAMPLE_PERIOD_MS the board reads the BMP280 (temperature in C, pressure in hPa) and checks the
// temperature against the user's threshold. Above it, the red LED lights and the buzzer beeps, with no
// network needed. Then it signs a small JSON message with HMAC-SHA256 and POSTs it to the server.
// Nothing blocks for long: Wi-Fi reconnects in the background and a failed POST just means the next
// one tries again.
//
// Indicators (Lab 1 pin map):  red LED + buzzer = temperature at/above threshold (TOO HOT),
//                              yellow LED = Wi-Fi/sensor/POST problem,  green LED = last POST accepted,
//                              OLED = live values, threshold and status.
// Button 1 (D32) mutes the buzzer for the current alert; the red LED stays on until the room cools.
// Serial console at 115200: HELP, STATUS, THRESH [C], MUTE. The threshold is saved in NVS.

#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <esp_system.h>
#include <time.h>
#include <mbedtls/md.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_BMP280.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy firmware/include/secrets.h.example to firmware/include/secrets.h and fill it in."
#endif

// Optional: PEM of the CA (or self-signed server cert) to pin when SERVER_URL is https://.
// We never call setInsecure(): an https URL without a pinned cert refuses to send.
#ifndef SERVER_CA_CERT
#define SERVER_CA_CERT nullptr
#endif

// ---- Lab 1 pin map ------------------------------------------------------------------------
const int LED_RED = 2, LED_YELLOW = 4, LED_GREEN = 15;
const int BUTTON_1 = 32;                              // to GND, INPUT_PULLUP: LOW when pressed
const int BUZZER = 27;                                // passive piezo: tone()/noTone()
const int OLED_CS = 5, OLED_DC = 16, OLED_RST = 17;  // SCK 18, MOSI 23
const int I2C_SDA = 21, I2C_SCL = 22;

// ---- Timing --------------------------------------------------------------------------------
const uint32_t SAMPLE_PERIOD_MS = 5000;
const uint32_t WIFI_RETRY_MS    = 10000;
const uint16_t HTTP_TIMEOUT_MS  = 3000;

// ---- Threshold alert -----------------------------------------------------------------------
const float DEFAULT_THRESHOLD_C = 28.0f;   // used until the user sets one with THRESH
const float THRESHOLD_MIN_C = 0.0f, THRESHOLD_MAX_C = 60.0f;
const float ALERT_HYSTERESIS_C  = 0.5f;    // clear only below threshold - 0.5 C, so it does not chatter
const uint32_t BEEP_PERIOD_MS = 1000;      // one short beep per second while alerting
const uint32_t BEEP_MS = 150;
const unsigned BEEP_HZ = 2000;
const uint32_t DEBOUNCE_MS = 30;
const char *NVS_NAMESPACE = "roommon";

Adafruit_SSD1306 oled(128, 64, &SPI, OLED_DC, OLED_RST, OLED_CS);
Adafruit_BMP280 bmp(&Wire);
Preferences prefs;

bool oledOk = false, bmpOk = false;
char bootId[9];                   // random per boot; signed into every message (replay protection)
uint32_t seq = 0;                 // message counter; the dashboard uses it to spot lost messages
uint32_t lastSample = 0, lastWifiTry = 0;
bool lastPostOk = false;
int  lastHttp = 0;
float lastTemp = NAN, lastPres = NAN;

float thresholdC = DEFAULT_THRESHOLD_C;
bool alertOn = false;             // temperature at/above threshold (with hysteresis)
bool muted = false;               // buzzer silenced for the current alert (button 1 or MUTE)
uint32_t lastBeep = 0;

bool btnRaw = HIGH, btnStable = HIGH;
uint32_t btnChangedAt = 0;

char lineBuf[64];
size_t lineLen = 0;
bool lineOverflow = false;

// ---- Helpers -------------------------------------------------------------------------------
// HMAC-SHA256(SHARED_KEY, msg) as 64 lowercase hex chars (+ NUL) in out.
void hmacHex(const char *msg, size_t len, char out[65]) {
  uint8_t mac[32];
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  mbedtls_md_hmac(info, (const uint8_t *)SHARED_KEY, strlen(SHARED_KEY), (const uint8_t *)msg, len, mac);
  for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", mac[i]);
  out[64] = 0;
}

// Red = too hot, yellow = something is wrong (sensor, Wi-Fi or POST), green = last POST accepted.
void updateLeds() {
  digitalWrite(LED_RED, alertOn);
  digitalWrite(LED_YELLOW, !bmpOk || !lastPostOk);
  digitalWrite(LED_GREEN, bmpOk && lastPostOk);
}

void draw() {
  if (!oledOk) return;
  oled.clearDisplay();
  oled.setTextSize(1);
  // Top row: alert state and threshold. Inverted (white bar) while too hot so it is visible from across the room.
  if (alertOn) {
    oled.fillRect(0, 0, 128, 10, SSD1306_WHITE);
    oled.setTextColor(SSD1306_BLACK);
  } else {
    oled.setTextColor(SSD1306_WHITE);
  }
  oled.setCursor(1, 1);
  oled.printf("%-8s limit %.1fC", alertOn ? (muted ? "HOT/mute" : "TOO HOT") : "normal", thresholdC);
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2);
  oled.setCursor(0, 14);
  if (isnan(lastTemp)) oled.print("-- C"); else oled.printf("%.2f C", lastTemp);
  oled.setCursor(0, 34);
  if (isnan(lastPres)) oled.print("-- hPa"); else oled.printf("%.1f hPa", lastPres);
  oled.setTextSize(1);
  oled.setCursor(0, 56);
  oled.printf("WiFi:%s POST:%s #%lu", WiFi.status() == WL_CONNECTED ? "ok" : "--",
              lastPostOk ? "ok" : (lastHttp ? String(lastHttp).c_str() : "--"), (unsigned long)seq);
  oled.display();
}

// ---- Threshold alert -----------------------------------------------------------------------
// Runs on every reading, before any network work, so the local alert works with Wi-Fi down.
void updateAlert(float t) {
  if (!alertOn && t >= thresholdC) {
    alertOn = true;
    muted = false;
    lastBeep = millis() - BEEP_PERIOD_MS;      // beep right away
    Serial.printf("ALERT: %.2f C is at/above the %.1f C threshold\n", t, thresholdC);
  } else if (alertOn && t < thresholdC - ALERT_HYSTERESIS_C) {
    alertOn = false;
    muted = false;
    noTone(BUZZER);
    Serial.printf("ALERT cleared: %.2f C is below %.1f C\n", t, thresholdC - ALERT_HYSTERESIS_C);
  }
}

// Non-blocking beep pattern: tone() with a duration returns immediately on the ESP32 core.
void driveBuzzer() {
  if (!alertOn || muted) return;
  uint32_t now = millis();
  if (now - lastBeep >= BEEP_PERIOD_MS) {
    lastBeep = now;
    tone(BUZZER, BEEP_HZ, BEEP_MS);
  }
}

void muteAlert(const char *why) {
  if (!alertOn || muted) return;
  muted = true;
  noTone(BUZZER);
  Serial.printf("ALERT: buzzer muted (%s); red LED stays on until it cools down\n", why);
  draw();
}

// Debounced button 1: a press mutes the buzzer for the current alert.
void handleButton() {
  bool r = digitalRead(BUTTON_1);
  uint32_t now = millis();
  if (r != btnRaw) { btnRaw = r; btnChangedAt = now; }
  if (now - btnChangedAt >= DEBOUNCE_MS && btnRaw != btnStable) {
    btnStable = btnRaw;
    if (btnStable == LOW) muteAlert("button 1");
  }
}

// ---- Serial console ------------------------------------------------------------------------
void printStatus() {
  Serial.printf("OK temp=%s C  threshold=%.1f C  alert=%s%s  wifi=%s  last_post=%d  seq=%lu\n",
                isnan(lastTemp) ? "--" : String(lastTemp, 2).c_str(), thresholdC,
                alertOn ? "ON" : "off", (alertOn && muted) ? " (muted)" : "",
                WiFi.status() == WL_CONNECTED ? "connected" : "down", lastHttp, (unsigned long)seq);
}

void runCommand(char *line) {
  char *cmd = strtok(line, " \t");
  char *arg = strtok(nullptr, " \t");
  char *extra = strtok(nullptr, " \t");
  if (!cmd) return;

  if (!strcasecmp(cmd, "HELP")) {
    Serial.println("OK commands:");
    Serial.println("  STATUS        temperature, threshold, alert, Wi-Fi");
    Serial.printf ("  THRESH        show the alert threshold\n");
    Serial.printf ("  THRESH <C>    set it (%.0f to %.0f C), saved across reboots\n", THRESHOLD_MIN_C, THRESHOLD_MAX_C);
    Serial.println("  MUTE          silence the buzzer for the current alert (same as button 1)");
  } else if (!strcasecmp(cmd, "STATUS") && !arg) {
    printStatus();
  } else if (!strcasecmp(cmd, "MUTE") && !arg) {
    if (!alertOn) { Serial.println("OK no alert to mute"); return; }
    muteAlert("MUTE command");
    Serial.println("OK muted");
  } else if (!strcasecmp(cmd, "THRESH")) {
    if (!arg) { Serial.printf("OK threshold %.1f C\n", thresholdC); return; }
    char *end;
    float v = strtof(arg, &end);
    if (extra || end == arg || *end != 0 || isnan(v) || v < THRESHOLD_MIN_C || v > THRESHOLD_MAX_C) {
      Serial.printf("ERR usage: THRESH <%.0f-%.0f>  (degrees C)\n", THRESHOLD_MIN_C, THRESHOLD_MAX_C);
      return;
    }
    thresholdC = v;
    prefs.putFloat("thresh_c", v);
    Serial.printf("OK threshold %.1f C (saved)\n", v);
    if (!isnan(lastTemp)) updateAlert(lastTemp);   // apply now, e.g. lowering it below room temp alerts at once
    updateLeds();
    draw();
  } else {
    Serial.println("ERR unknown command or bad arguments (type HELP)");
  }
}

// Collects characters without blocking; runs a command on Enter. Over-long lines are rejected.
void handleSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = c; else lineOverflow = true;
      continue;
    }
    lineBuf[lineLen] = 0;
    if (lineOverflow) Serial.println("ERR line too long");
    else if (lineLen) runCommand(lineBuf);
    lineLen = 0;
    lineOverflow = false;
  }
}

// ---- Network -------------------------------------------------------------------------------
// Non-blocking Wi-Fi supervision: if the link is down, restart the connection every WIFI_RETRY_MS.
void superviseWifi() {
  if (WiFi.status() == WL_CONNECTED) return;
  uint32_t now = millis();
  if (now - lastWifiTry < WIFI_RETRY_MS && lastWifiTry != 0) return;
  lastWifiTry = now;
  Serial.println("WiFi: (re)connecting...");
  WiFi.disconnect();
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

bool initBmp() {
  // A genuine BMP280 reports chip id 0x58. Kit clones sometimes report 0x56/0x57 (samples) or
  // 0x60 (BME280, same temperature/pressure registers), so try each.
  const uint8_t ids[] = {0x58, 0x60, 0x56, 0x57};
  for (uint8_t id : ids) {
    if (bmp.begin(0x76, id)) {
      Serial.printf("BMP280: found at 0x76 (chip id 0x%02X)\n", id);
      bmp.setSampling(Adafruit_BMP280::MODE_NORMAL, Adafruit_BMP280::SAMPLING_X2,
                      Adafruit_BMP280::SAMPLING_X16, Adafruit_BMP280::FILTER_X4,
                      Adafruit_BMP280::STANDBY_MS_500);
      return true;
    }
  }
  Serial.println("BMP280: NOT FOUND at 0x76 (check SDA D21, SCL D22, CSB->3V3, SDO->GND)");
  return false;
}

// Build, sign and POST one message. Returns true when the server answered 200.
bool postReading(float tempC, float presHpa) {
  char body[300];
  int n = snprintf(body, sizeof(body),
                   "{\"device\":\"%s\",\"boot_id\":\"%s\",\"seq\":%lu,\"uptime_s\":%lu,\"temp_c\":%.2f,"
                   "\"pressure_hpa\":%.2f,\"rssi\":%d,\"threshold_c\":%.1f,\"alert\":%s}",
                   DEVICE_ID, bootId, (unsigned long)seq, (unsigned long)(millis() / 1000), tempC, presHpa,
                   WiFi.RSSI(), thresholdC, alertOn ? "true" : "false");
  if (n <= 0 || n >= (int)sizeof(body)) { Serial.println("POST: message too long"); lastHttp = -3; return false; }
  char sig[65];
  hmacHex(body, n, sig);

  HTTPClient http;
  WiFiClientSecure tls;
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  bool ok;
  if (strncmp(SERVER_URL, "https://", 8) == 0) {
    if (SERVER_CA_CERT == nullptr) {
      Serial.println("TLS: https URL but no SERVER_CA_CERT pinned; refusing to send");
      lastHttp = -2; return false;
    }
    tls.setCACert(SERVER_CA_CERT);          // verifies chain, hostname/IP and validity dates (needs NTP time)
    ok = http.begin(tls, SERVER_URL);
  } else {
    ok = http.begin(SERVER_URL);            // plain HTTP: signed but readable on the network
  }
  if (!ok) { lastHttp = -1; return false; }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Signature", sig);
  lastHttp = http.POST((uint8_t *)body, n);   // negative = transport error, else HTTP status
  http.end();
  Serial.printf("POST seq=%lu T=%.2fC P=%.2fhPa alert=%d -> %d\n", (unsigned long)seq, tempC, presHpa,
                alertOn, lastHttp);
  return lastHttp == 200;
}

// ---- Arduino -------------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Room temperature monitor: BMP280 -> Wi-Fi -> server ===");

  pinMode(LED_RED, OUTPUT); pinMode(LED_YELLOW, OUTPUT); pinMode(LED_GREEN, OUTPUT);
  pinMode(BUTTON_1, INPUT_PULLUP);
  digitalWrite(LED_YELLOW, HIGH);           // "not working yet" until the first good POST

  // Refuse to run with the example/placeholder credentials.
  if (strncmp(SHARED_KEY, "change-me", 9) == 0 || strlen(SHARED_KEY) < 16) {
    Serial.println("FATAL: SHARED_KEY is a placeholder or shorter than 16 chars. Edit secrets.h.");
    while (true) delay(1000);
  }
  snprintf(bootId, sizeof(bootId), "%08lx", (unsigned long)esp_random());  // hardware RNG
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");  // wall clock, needed for TLS cert validity

  prefs.begin(NVS_NAMESPACE, false);
  float saved = prefs.getFloat("thresh_c", DEFAULT_THRESHOLD_C);
  thresholdC = (isnan(saved) || saved < THRESHOLD_MIN_C || saved > THRESHOLD_MAX_C) ? DEFAULT_THRESHOLD_C : saved;
  Serial.printf("Alert threshold: %.1f C (type THRESH <C> to change, HELP for commands)\n", thresholdC);

  SPI.begin();
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC);
  if (!oledOk) Serial.println("OLED: not found (continuing without it)");

  Wire.begin(I2C_SDA, I2C_SCL);
  bmpOk = initBmp();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  superviseWifi();
  draw();
}

void loop() {
  // These run on every pass so the console, button and beep pattern stay responsive between readings.
  handleSerial();
  handleButton();
  driveBuzzer();
  superviseWifi();

  uint32_t now = millis();
  if (now - lastSample < SAMPLE_PERIOD_MS && lastSample != 0) return;
  lastSample = now;

  if (!bmpOk) bmpOk = initBmp();             // sensor may have been loose at boot: keep trying
  if (bmpOk) {
    float t = bmp.readTemperature();         // degrees C
    float p = bmp.readPressure() / 100.0f;   // Pa -> hPa
    if (isnan(t) || isnan(p) || p < 300 || p > 1100) {
      Serial.println("BMP280: bad reading, skipping");
    } else {
      lastTemp = t; lastPres = p;
      updateAlert(t);                        // local alert first: works even with no network
      updateLeds();
      if (WiFi.status() == WL_CONNECTED) {
        lastPostOk = postReading(t, p);
      } else {
        lastPostOk = false; lastHttp = 0;
        Serial.println("WiFi down: reading not sent");
      }
      seq++;                                 // consumed even on failure, so the server sees the gap
    }
  } else {
    lastPostOk = false;
  }
  updateLeds();
  draw();
}
