// Room temperature monitor with threshold alert: BMP280 -> ESP32 -> Wi-Fi -> server -> dashboard.
//
// Every SAMPLE_PERIOD_MS the board reads the BMP280 (temperature in C, pressure in hPa) and checks the
// temperature against the user's threshold. Above it, the red LED lights and the buzzer beeps, with no
// network needed. The reading becomes a small JSON message, signed by the ATECC608A (ECDSA P-256; the
// private key never leaves the chip) and POSTed to the server. If it cannot be delivered it is saved
// in flash and sent later, oldest first. A watchdog reboots the board if the loop ever hangs.
//
// Indicators (Lab 1 pin map):  red LED + buzzer = temperature at/above threshold (TOO HOT),
//                              yellow LED = Wi-Fi/sensor/chip/POST problem or readings still waiting,
//                              green LED = server is up to date,
//                              OLED = live values, threshold and status.
// Button 1 (D32) mutes the buzzer for the current alert; the red LED stays on until the room cools.
// Serial console at 115200: HELP, STATUS, THRESH [C], MUTE, PUBKEY. The threshold is saved in NVS.
//
// The ATECC608A is only read from and asked to sign. Never add calls that configure or lock it.

#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <time.h>
#include <mbedtls/md.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_BMP280.h>
#include <SparkFun_ATECCX08a_Arduino_Library.h>
#include "flash_queue.h"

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
const int I2C_SDA = 21, I2C_SCL = 22;               // BMP280 0x76, ATECC608A 0x60, 100 kHz
const uint8_t ATECC_ADDR = 0x60;

// ---- Timing --------------------------------------------------------------------------------
const uint32_t SAMPLE_PERIOD_MS = 5000;
const uint16_t HTTP_TIMEOUT_MS  = 3000;
const uint32_t WIFI_RETRY_MIN_MS = 10000, WIFI_RETRY_MAX_MS = 60000;   // doubles after each failed try
const uint32_t SEND_RETRY_MIN_MS = 5000,  SEND_RETRY_MAX_MS = 60000;   // same, for failed uploads
const uint32_t CHIP_RETRY_MS     = 10000;
const uint32_t WATCHDOG_S        = 30;
const time_t   CLOCK_VALID_AFTER = 1700000000;   // earlier than this: NTP has not set the clock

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
ATECCX08A atecc;
FlashQueue backlog;

bool oledOk = false, bmpOk = false;
char bootId[9];                   // random per boot; signed into every message (replay protection)
uint32_t seq = 0;                 // message counter; the dashboard uses it to spot lost messages
uint32_t lastSample = 0, lastWifiTry = 0;
bool chipOk = false, queueOk = false;
char pubKeyHex[129] = "";         // public half of the ATECC608A slot 0 key
uint32_t lastChipTry = 0;
uint32_t sendBackoff = 0, lastSendFail = 0;          // sendBackoff 0 = no failure outstanding
uint32_t wifiBackoff = WIFI_RETRY_MIN_MS, wifiDownAt = 0, wifiConnects = 0;
bool wifiUp = false;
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
void toHex(const uint8_t *in, size_t n, char *out) {      // out needs 2n+1 chars
  for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", in[i]);
  out[2 * n] = 0;
}

// Red = too hot, yellow = something is wrong or readings are waiting, green = server is up to date.
void updateLeds() {
  bool good = bmpOk && chipOk && lastPostOk && backlog.count() == 0;
  digitalWrite(LED_RED, alertOn);
  digitalWrite(LED_YELLOW, !good);
  digitalWrite(LED_GREEN, good);
}

// ---- Secure element ------------------------------------------------------------------------
// Read-only use, as in Lab 6: check that staff provisioned the chip and read its public key.
// A chip that is missing or not provisioned is reported, never "fixed".
bool initSecureElement() {
  if (!atecc.begin(ATECC_ADDR, Wire, Serial)) {
    Serial.println("ATECC608A: not found at 0x60 (check the Qwiic cable)");
    return false;
  }
  // readConfigZone() can return true after a failed read, so check the data is real: every ATECC
  // serial number is 01 23 ... EE.
  if (!atecc.readConfigZone(false) || atecc.serialNumber[0] != 0x01 || atecc.serialNumber[1] != 0x23 ||
      atecc.serialNumber[8] != 0xEE) {
    Serial.println("ATECC608A: config zone could not be read (check the cable)");
    return false;
  }
  if (!atecc.configLockStatus || !atecc.dataOTPLockStatus) {
    Serial.println("ATECC608A: NOT PROVISIONED - ask a TA (do not lock it yourself)");
    return false;
  }
  if (!atecc.generatePublicKey(0, false)) {     // computes the public key; creates nothing
    Serial.println("ATECC608A: did not return the slot 0 public key");
    return false;
  }
  toHex(atecc.publicKey64Bytes, 64, pubKeyHex);
  Serial.println("ATECC608A: ready. Device public key (IOT_DEVICE_PUBKEY on the server):");
  Serial.println(pubKeyHex);
  return true;
}

// ECDSA P-256 over SHA-256 of exactly the bytes sent. sigHex = r||s as 128 hex chars.
bool signMessage(const char *msg, size_t len, char sigHex[129]) {
  uint8_t digest[32];
  if (mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)msg, len, digest) != 0) return false;
  if (!atecc.createSignature(digest, 0)) return false;
  toHex(atecc.signature, 64, sigHex);
  return true;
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
  oled.printf("W:%s P:%s Q:%lu", WiFi.status() == WL_CONNECTED ? "ok" : "--",
              !chipOk ? "noKey" : lastPostOk ? "ok" : (lastHttp ? String(lastHttp).c_str() : "--"),
              (unsigned long)backlog.count());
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
  Serial.printf("OK temp=%s C  threshold=%.1f C  alert=%s%s  wifi=%s  last_post=%d  seq=%lu  buffered=%lu  chip=%s\n",
                isnan(lastTemp) ? "--" : String(lastTemp, 2).c_str(), thresholdC,
                alertOn ? "ON" : "off", (alertOn && muted) ? " (muted)" : "",
                WiFi.status() == WL_CONNECTED ? "connected" : "down", lastHttp, (unsigned long)seq,
                (unsigned long)backlog.count(), chipOk ? "ok" : "NOT READY");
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
    Serial.println("  PUBKEY        show the ATECC608A public key for the server");
    Serial.println("  MUTE          silence the buzzer for the current alert (same as button 1)");
  } else if (!strcasecmp(cmd, "STATUS") && !arg) {
    printStatus();
  } else if (!strcasecmp(cmd, "PUBKEY") && !arg) {
    if (chipOk) Serial.printf("OK %s\n", pubKeyHex); else Serial.println("ERR ATECC608A not ready");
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
// Non-blocking Wi-Fi supervision. While the link is down, retry with a growing wait, and log every
// loss and reconnect so that gaps in the data can be explained.
void superviseWifi() {
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiUp) {
      wifiUp = true;
      wifiBackoff = WIFI_RETRY_MIN_MS;
      sendBackoff = 0;                          // link is back: try the waiting readings right away
      Serial.printf("WiFi: connected (#%lu) after %lu s\n", (unsigned long)++wifiConnects,
                    (unsigned long)((now - wifiDownAt) / 1000));
    }
    return;
  }
  if (wifiUp) {
    wifiUp = false;
    wifiDownAt = now;
    lastWifiTry = now ? now : 1;                // give auto-reconnect one wait period first
    Serial.printf("WiFi: lost at uptime %lu s\n", (unsigned long)(now / 1000));
    return;
  }
  if (lastWifiTry != 0) {
    if (now - lastWifiTry < wifiBackoff) return;
    wifiBackoff = min(wifiBackoff * 2, WIFI_RETRY_MAX_MS);
  }
  lastWifiTry = now ? now : 1;
  Serial.printf("WiFi: (re)connecting, next try in %lu s\n", (unsigned long)(wifiBackoff / 1000));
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

// POSTs one signed message. Returns the HTTP status, or a negative number if it never got there.
int sendMessage(const char *sig, const char *body) {
  HTTPClient http;
  WiFiClientSecure tls;
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  bool ok;
  if (strncmp(SERVER_URL, "https://", 8) == 0) {
    if (SERVER_CA_CERT == nullptr) {
      Serial.println("TLS: https URL but no SERVER_CA_CERT pinned; refusing to send");
      return -2;
    }
    tls.setCACert(SERVER_CA_CERT);          // verifies chain, hostname/IP and validity dates (needs NTP time)
    ok = http.begin(tls, SERVER_URL);
  } else {
    ok = http.begin(SERVER_URL);            // plain HTTP: signed but readable on the network
  }
  if (!ok) return -1;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Signature", sig);
  int code = http.POST((uint8_t *)body, strlen(body));
  http.end();
  return code;
}

bool delivered(int code) { return code == 200 || code == 409; }                  // 409: server already has it
bool refused(int code) { return code == 400 || code == 413 || code == 422; }     // will never be accepted

void noteSendResult(int code) {
  lastHttp = code;
  lastPostOk = delivered(code);
  if (delivered(code) || refused(code)) { sendBackoff = 0; return; }
  sendBackoff = sendBackoff ? min(sendBackoff * 2, SEND_RETRY_MAX_MS) : SEND_RETRY_MIN_MS;
  lastSendFail = millis();
}

void saveForLater(const char *sig, const char *body) {
  char record[520];
  snprintf(record, sizeof record, "%s\t%s", sig, body);
  uint32_t dropped = 0;
  if (!queueOk || !backlog.push(record, &dropped)) {
    Serial.println("BUFFER: could not save the reading, it is lost");
    return;
  }
  if (dropped) Serial.printf("BUFFER: full, discarded the %lu oldest readings\n", (unsigned long)dropped);
  Serial.printf("BUFFER: seq=%lu saved, %lu waiting\n", (unsigned long)seq, (unsigned long)backlog.count());
}

// Builds and signs the message for one reading, then sends it, or queues it behind older ones.
void publishReading(float tempC, float presHpa) {
  char ts[24] = "null";
  time_t t = time(nullptr);
  if (t > CLOCK_VALID_AFTER) {
    struct tm utc;
    gmtime_r(&t, &utc);
    strftime(ts, sizeof ts, "\"%Y-%m-%dT%H:%M:%SZ\"", &utc);
  }
  char rssi[8] = "null";
  if (WiFi.status() == WL_CONNECTED) snprintf(rssi, sizeof rssi, "%d", (int)WiFi.RSSI());
  char body[384];
  int n = snprintf(body, sizeof(body),
                   "{\"device_id\":\"%s\",\"boot_id\":\"%s\",\"seq\":%lu,\"ts\":%s,\"uptime_s\":%lu,"
                   "\"temp_c\":%.2f,\"pressure_hpa\":%.2f,\"rssi_dbm\":%s,\"buffered\":%lu,"
                   "\"threshold_c\":%.1f,\"alert\":%s}",
                   DEVICE_ID, bootId, (unsigned long)seq, ts, (unsigned long)(millis() / 1000), tempC, presHpa,
                   rssi, (unsigned long)backlog.count(),
                   thresholdC, alertOn ? "true" : "false");
  if (n <= 0 || n >= (int)sizeof(body)) { Serial.println("MSG: too long, skipped"); lastPostOk = false; return; }
  char sig[129];
  if (!chipOk || !signMessage(body, n, sig)) {
    // The server rejects unsigned readings, so there is nothing useful to send or store.
    Serial.printf("SIGN: seq=%lu not signed (ATECC608A not ready), reading lost\n", (unsigned long)seq);
    chipOk = false; lastPostOk = false; lastHttp = 0;
    return;
  }
  if (backlog.count() == 0 && WiFi.status() == WL_CONNECTED) {     // nothing older waiting: send now
    int code = sendMessage(sig, body);
    noteSendResult(code);
    Serial.printf("POST seq=%lu T=%.2fC P=%.2fhPa alert=%d -> %d\n", (unsigned long)seq, tempC, presHpa,
                  alertOn, code);
    if (delivered(code) || refused(code)) return;
  } else {
    lastPostOk = false;
  }
  saveForLater(sig, body);
}

// Sends at most one waiting reading per call (oldest first), so the button and buzzer stay responsive.
void drainBacklog() {
  if (!backlog.count() || WiFi.status() != WL_CONNECTED) return;
  if (sendBackoff && millis() - lastSendFail < sendBackoff) return;
  char record[520];
  if (!backlog.peek(record, sizeof record)) return;
  size_t len = strlen(record);
  char *tab = strchr(record, '\t');
  if (!tab || tab - record != 128 || record[len - 1] != '}') {
    Serial.println("BUFFER: discarded a damaged record");
    backlog.pop();
    return;
  }
  *tab = 0;
  int code = sendMessage(record, tab + 1);
  noteSendResult(code);
  if (!delivered(code) && !refused(code)) {
    Serial.printf("BUFFER: send failed (%d), %lu waiting, retry in %lu s\n", code,
                  (unsigned long)backlog.count(), (unsigned long)(sendBackoff / 1000));
    return;
  }
  if (refused(code)) Serial.printf("BUFFER: server refused a record (%d), discarded\n", code);
  backlog.pop();
  if (!backlog.count()) {
    Serial.println("BUFFER: all waiting readings delivered");
    updateLeds();
    draw();
  }
}

// ---- Arduino -------------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Room temperature monitor: BMP280 -> Wi-Fi -> server ===");

  pinMode(LED_RED, OUTPUT); pinMode(LED_YELLOW, OUTPUT); pinMode(LED_GREEN, OUTPUT);
  pinMode(BUTTON_1, INPUT_PULLUP);
  digitalWrite(LED_YELLOW, HIGH);           // "not working yet" until the first good POST

  snprintf(bootId, sizeof(bootId), "%08lx", (unsigned long)esp_random());  // hardware RNG
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");  // wall clock, needed for TLS cert validity

  Serial.printf("Reset reason: %d (1 power-on, 3 software, 4 crash, 5-7 watchdog, 9 brownout)\n",
                (int)esp_reset_reason());
  queueOk = backlog.begin();
  if (!queueOk) Serial.println("BUFFER: flash filesystem failed, offline readings will be lost");
  else Serial.printf("BUFFER: %lu readings waiting from before (capacity %lu)\n",
                     (unsigned long)backlog.count(), (unsigned long)FlashQueue::CAPACITY);

  prefs.begin(NVS_NAMESPACE, false);
  float saved = prefs.getFloat("thresh_c", DEFAULT_THRESHOLD_C);
  thresholdC = (isnan(saved) || saved < THRESHOLD_MIN_C || saved > THRESHOLD_MAX_C) ? DEFAULT_THRESHOLD_C : saved;
  Serial.printf("Alert threshold: %.1f C (type THRESH <C> to change, HELP for commands)\n", thresholdC);

  SPI.begin();
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC);
  if (!oledOk) Serial.println("OLED: not found (continuing without it)");

  Wire.begin(I2C_SDA, I2C_SCL);
  bmpOk = initBmp();
  chipOk = initSecureElement();
  lastChipTry = millis();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  superviseWifi();
  draw();

  esp_task_wdt_init(WATCHDOG_S, true);      // true: reboot on timeout
  esp_task_wdt_add(NULL);                   // watch this (the loop) task
}

void loop() {
  esp_task_wdt_reset();
  // These run on every pass so the console, button and beep pattern stay responsive between readings.
  handleSerial();
  handleButton();
  driveBuzzer();
  superviseWifi();
  drainBacklog();

  uint32_t now = millis();
  if (now - lastSample < SAMPLE_PERIOD_MS && lastSample != 0) return;
  lastSample = now;

  if (!bmpOk) bmpOk = initBmp();             // sensor may have been loose at boot: keep trying
  if (!chipOk && now - lastChipTry >= CHIP_RETRY_MS) {
    lastChipTry = now;
    chipOk = initSecureElement();
  }
  if (bmpOk) {
    float t = bmp.readTemperature();         // degrees C
    float p = bmp.readPressure() / 100.0f;   // Pa -> hPa
    if (isnan(t) || isnan(p) || p < 300 || p > 1100) {
      Serial.println("BMP280: bad reading, skipping");
    } else {
      lastTemp = t; lastPres = p;
      updateAlert(t);                        // local alert first: works even with no network
      publishReading(t, p);
      seq++;                                 // consumed even on failure, so the server sees the gap
    }
  } else {
    lastPostOk = false;
  }
  updateLeds();
  draw();
}
