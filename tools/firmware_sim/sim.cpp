// Simulated breadboard for firmware/src/main.cpp, compiled and run on a PC (no ESP32 needed).
//
// The firmware is compiled UNMODIFIED against the stand-in headers in mock/. This file models the
// Lab 1 breadboard: LEDs (active HIGH through 220 ohm), button to GND (needs INPUT_PULLUP), passive
// buzzer, 7-pin SPI OLED, BMP280 on I2C at 0x76, Wi-Fi and the server. It then plays scenarios against
// the firmware and checks what the board would do: LEDs, beeps, OLED text, Serial replies, POSTs.
//
//   ./sim 1 out/   run the main scenarios (fresh NVS)
//   ./sim 2 out/   "reboot": NVS kept from run 1, sensor missing at boot, BME280-clone chip id
//
// Outputs in out/: transcript_<run>.txt (Serial + LED/buzzer events), posts.tsv (sig<TAB>body),
// nvs.txt (simulated flash). Exit code = number of failed checks.
#include "Arduino.h"
#include "libs.h"
#include "secrets.h"   // mock/secrets.h: the same simulation values main.cpp is built with
#include <map>
#include <set>
#include <deque>
#include <algorithm>
#include <fstream>
#include <sstream>

HardwareSerial Serial;
TwoWire Wire;
SPIClass SPI;
WiFiClass WiFi;
LittleFSClass LittleFS;

namespace sim {
uint32_t now_ms = 0;

// ---------------- Lab 1 pin map (the breadboard) ----------------
const std::map<int, const char *> LAB1_MAP = {
  {2, "LED red"}, {4, "LED yellow"}, {15, "LED green"}, {32, "Button 1"}, {33, "Button 2"},
  {34, "Potentiometer"}, {27, "Buzzer"}, {13, "Servo"}, {5, "OLED CS"}, {16, "OLED DC"}, {17, "OLED RES"},
  {18, "SPI SCK"}, {23, "SPI MOSI"}, {21, "I2C SDA"}, {22, "I2C SCL"}, {35, "MPU-6050 INT"},
  {19, "LoRa MISO"}, {14, "LoRa CS"}, {26, "LoRa RST"}, {25, "LoRa G0"}};
const std::set<int> LEAVE_FREE = {1, 3, 12, 36, 39};   // TX0, RX0, D12 (boot strap), VP, VN
const int PIN_RED = 2, PIN_YELLOW = 4, PIN_GREEN = 15, PIN_BUTTON = 32, PIN_BUZZER = 27;

// ---------------- board state ----------------
std::map<int, int> pinModes, pinLevels;
std::vector<std::string> pinProblems;
bool buttonPressed = false;
struct ToneEvt { uint32_t t; int pin; unsigned freq; unsigned long dur; };
std::vector<ToneEvt> tones;
int i2cSda = -1, i2cScl = -1;
bool spiStarted = false;
int oledDc = -1, oledRst = -1, oledCs = -1;
std::vector<OledItem> oledFrame;
bool oledTopBar = false;
int oledFrames = 0;
std::vector<std::string> oledOverflows;
bool bmpPresent = true;
uint8_t bmpChipId = 0x58;
uint8_t bmpAddrSeen = 0;
float tempC = 24.0f, pressHpa = 1012.6f;
bool networkUp = true, serverUp = true;
uint32_t wifiConnectAt = 0;
std::string wifiSsidSeen;
struct Post { uint32_t t; std::string body, sig; int code; };
std::vector<Post> posts;
std::string serialLog, outDir;
std::deque<char> serialIn;
std::ofstream transcript;
std::map<std::string, float> nvs;
uint32_t rngSeed = 1;
std::map<std::string, std::string> flash;
bool chipPresent = true, chipLocked = true;
int signCount = 0;
uint32_t wdtTimeout = 0, wdtLast = 0, wdtWorstGap = 0;
bool wdtPanic = false, wdtWatching = false;
void wdtInit(uint32_t s, bool panic) { wdtTimeout = s; wdtPanic = panic; }
void wdtAdd() { wdtWatching = true; wdtLast = now_ms; }
void wdtReset() { if (wdtWatching) { wdtWorstGap = std::max(wdtWorstGap, now_ms - wdtLast); wdtLast = now_ms; } }
std::map<std::string, long> serverTop;     // boot_id -> highest seq the (simulated) server has stored
std::string field(const std::string &body, const std::string &key) {
  size_t a = body.find("\"" + key + "\":");
  if (a == std::string::npos) return "";
  a += key.size() + 3;
  std::string v = body.substr(a, body.find_first_of(",}", a) - a);
  if (!v.empty() && v[0] == '"') v = v.substr(1, v.size() - 2);
  return v;
}

std::string stamp() { char b[24]; snprintf(b, sizeof b, "[%7.2fs] ", now_ms / 1000.0); return b; }
void event(const std::string &s) { transcript << stamp() << "** " << s << "\n"; }

void pinMode(int pin, int mode) {
  pinModes[pin] = mode;
  if (LEAVE_FREE.count(pin)) pinProblems.push_back("pin " + std::to_string(pin) + " should be left free (Lab 1)");
  else if (!LAB1_MAP.count(pin)) pinProblems.push_back("pin " + std::to_string(pin) + " is not on the Lab 1 map");
}
void digitalWrite(int pin, int v) {
  if (pinModes[pin] != OUTPUT) pinProblems.push_back("digitalWrite to pin " + std::to_string(pin) + " not set as OUTPUT");
  v = v ? 1 : 0;
  if (pinLevels.count(pin) && pinLevels[pin] == v) return;
  pinLevels[pin] = v;
  auto it = LAB1_MAP.find(pin);
  event(std::string(it != LAB1_MAP.end() ? it->second : "pin ?") + (v ? " ON" : " off"));
}
int digitalRead(int pin) {
  if (pin == PIN_BUTTON) {
    // Button wired from D32 to GND, no resistor: without the internal pull-up the input floats.
    if (pinModes[pin] != INPUT_PULLUP) { pinProblems.push_back("button pin read without INPUT_PULLUP (floats)"); return (now_ms / 7) & 1; }
    return buttonPressed ? LOW : HIGH;
  }
  return LOW;
}
void tone(int pin, unsigned f, unsigned long d) {
  tones.push_back({now_ms, pin, f, d});
  if (pin != PIN_BUZZER) pinProblems.push_back("tone() on pin " + std::to_string(pin) + ", buzzer is on D27");
  event("buzzer beep " + std::to_string(f) + " Hz " + std::to_string(d) + " ms");
}
void noTone(int) {}
void serialOut(const char *s) {
  serialLog += s;
  static std::string line;
  for (const char *p = s; *p; p++) {
    if (*p == '\n') { transcript << stamp() << line << "\n"; line.clear(); } else line += *p;
  }
}
int serialAvailable() { return (int)serialIn.size(); }
int serialRead() { if (serialIn.empty()) return -1; char c = serialIn.front(); serialIn.pop_front(); return c; }

void i2cBegin(int sda, int scl) { i2cSda = sda; i2cScl = scl; }
void spiBegin() { spiStarted = true; }
bool bmpBegin(uint8_t addr, uint8_t chipid) {
  bmpAddrSeen = addr;
  if (i2cSda != 21 || i2cScl != 22) return false;    // wrong bus pins: sensor never answers
  return bmpPresent && addr == 0x76 && chipid == bmpChipId;
}
float bmpTemp() { return bmpPresent ? tempC : NAN; }
float bmpPressurePa() { return bmpPresent ? pressHpa * 100.0f : NAN; }

void oledCreated(int, int, int dc, int rst, int cs) { oledDc = dc; oledRst = rst; oledCs = cs; }
bool oledBegin() { return spiStarted && oledDc == 16 && oledRst == 17 && oledCs == 5; }
void oledShow(const std::vector<OledItem> &f, bool top) { oledFrame = f; oledTopBar = top; oledFrames++; }
void oledOverflow(const std::string &t, int x) { oledOverflows.push_back("\"" + t + "\" runs to x=" + std::to_string(x)); }

int wifiStatus() {
  if (!networkUp) { wifiConnectAt = 0; return WL_DISC; }
  return (wifiConnectAt && now_ms >= wifiConnectAt) ? WL_CONN : WL_DISC;
}
void wifiBegin(const char *ssid, const char *) { wifiSsidSeen = ssid; wifiConnectAt = networkUp ? now_ms + 1500 : 0; }
void wifiDisconnect() { wifiConnectAt = 0; }
int rssi() { return -58; }
int httpPost(const std::string &url, const std::string &body, const std::string &sig) {
  int code = (!serverUp || url != SERVER_URL) ? -1 : 200;
  if (code == 200) {
    std::string boot = field(body, "boot_id");
    long seq = atol(field(body, "seq").c_str());
    if (serverTop.count(boot) && seq <= serverTop[boot]) code = 409; else serverTop[boot] = seq;
  }
  posts.push_back({now_ms, body, sig, code});
  if (code == 200) {
    std::ofstream f(outDir + "/posts.tsv", std::ios::app);
    f << sig << "\t" << body << "\n";
  }
  return code;
}

bool prefGet(const std::string &ns, const std::string &k, float &out) {
  auto it = nvs.find(ns + "/" + k);
  if (it == nvs.end()) return false;
  out = it->second; return true;
}
void prefPut(const std::string &ns, const std::string &k, float v) {
  nvs[ns + "/" + k] = v;
  std::ofstream f(outDir + "/nvs.txt");
  for (auto &kv : nvs) f << kv.first << " " << kv.second << "\n";
}
uint32_t random32() { return 0x1a2b3c4du * rngSeed + 0x5e6f7081u; }
}  // namespace sim

// ---------------- SHA-256 (stands in for mbedtls) ----------------
namespace {
const uint32_t K[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
void sha256(const std::string &msg, unsigned char out[32]) {
  uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  std::string m = msg;
  uint64_t bits = (uint64_t)msg.size() * 8;
  m += (char)0x80;
  while (m.size() % 64 != 56) m += (char)0;
  for (int i = 7; i >= 0; i--) m += (char)((bits >> (i * 8)) & 0xff);
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
      w[i] = ((uint8_t)m[off+4*i] << 24) | ((uint8_t)m[off+4*i+1] << 16) | ((uint8_t)m[off+4*i+2] << 8) | (uint8_t)m[off+4*i+3];
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = ror(w[i-15], 7) ^ ror(w[i-15], 18) ^ (w[i-15] >> 3);
      uint32_t s1 = ror(w[i-2], 17) ^ ror(w[i-2], 19) ^ (w[i-2] >> 10);
      w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
    for (int i = 0; i < 64; i++) {
      uint32_t t1 = hh + (ror(e,6) ^ ror(e,11) ^ ror(e,25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
      uint32_t t2 = (ror(a,2) ^ ror(a,13) ^ ror(a,22)) + ((a & b) ^ (a & c) ^ (b & c));
      hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
  }
  for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) out[4*i+j] = (h[i] >> (24 - 8*j)) & 0xff;
}
}  // namespace

const mbedtls_md_info_t *mbedtls_md_info_from_type(mbedtls_md_type_t t) {
  static mbedtls_md_info_t info{MBEDTLS_MD_SHA256};
  return t == MBEDTLS_MD_SHA256 ? &info : nullptr;
}
int mbedtls_md(const mbedtls_md_info_t *, const unsigned char *in, size_t ilen, unsigned char *out) {
  sha256(std::string((const char *)in, ilen), out);
  return 0;
}

// ---------------- scenario helpers ----------------
using namespace sim;
int fails = 0, passes = 0;
void check(bool ok, const std::string &what) {
  printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  (ok ? passes : fails)++;
  transcript << stamp() << (ok ? "PASS " : "FAIL ") << what << "\n";
}
void section(const char *title) { printf("\n%s\n", title); transcript << "\n===== " << title << " =====\n"; }
void run(uint32_t ms) { uint32_t end = now_ms + ms; while (now_ms < end) { loop(); now_ms += 10; } }
void type(const std::string &line) { transcript << stamp() << "> " << line << "\n"; for (char c : line) serialIn.push_back(c); serialIn.push_back('\n'); run(50); }
void press(uint32_t ms) { event("button 1 pressed"); buttonPressed = true; run(ms); buttonPressed = false; event("button 1 released"); run(50); }
bool led(int pin) { return pinLevels.count(pin) && pinLevels[pin]; }
size_t mark() { return serialLog.size(); }
bool said(size_t from, const std::string &s) { return serialLog.find(s, from) != std::string::npos; }
int countSince(size_t from, const std::string &s) { int n = 0; for (size_t p = serialLog.find(s, from); p != std::string::npos; p = serialLog.find(s, p + 1)) n++; return n; }
// Only beeps on D27 count: the buzzer is wired there, a tone on any other pin makes no sound.
int beepsSince(uint32_t t) { int n = 0; for (auto &e : tones) if (e.t >= t && e.pin == PIN_BUZZER) n++; return n; }
int postsSince(uint32_t t) { int n = 0; for (auto &p : posts) if (p.t >= t && p.code == 200) n++; return n; }
std::string oledText() { std::string s; for (auto &i : oledFrame) s += i.text + "|"; return s; }
bool oledHas(const std::string &s) { return oledText().find(s) != std::string::npos; }
int countCode(uint32_t t, int code) { int n = 0; for (auto &p : posts) if (p.t >= t && p.code == code) n++; return n; }
// Waiting readings according to the board itself (STATUS).
long waiting() {
  size_t m = serialLog.size();
  for (char c : std::string("STATUS\n")) serialIn.push_back(c);
  loop();
  size_t a = serialLog.find("buffered=", m);
  return a == std::string::npos ? -1 : atol(serialLog.c_str() + a + 9);
}
// Within each boot, accepted seqs must only go up: that is "sent in order".
bool deliveredInOrder() {
  std::map<std::string, long> top;
  for (auto &p : posts) if (p.code == 200) {
    std::string b = field(p.body, "boot_id"); long q = atol(field(p.body, "seq").c_str());
    if (top.count(b) && q <= top[b]) return false;
    top[b] = q;
  }
  return true;
}
void saveWorld() {   // what survives a reboot: the board's flash and the server's database
  std::ofstream f(outDir + "/flash.bin", std::ios::binary);
  for (auto &kv : flash) f << kv.first << " " << kv.second.size() << "\n" << kv.second;
  std::ofstream s(outDir + "/server.txt");
  for (auto &kv : serverTop) s << kv.first << " " << kv.second << "\n";
}
void loadWorld() {
  std::ifstream f(outDir + "/flash.bin", std::ios::binary);
  std::string path; size_t n;
  while (f >> path >> n) { f.get(); std::string d(n, 0); f.read(&d[0], n); flash[path] = d; }
  std::ifstream s(outDir + "/server.txt");
  std::string b; long q;
  while (s >> b >> q) serverTop[b] = q;
}
std::string lastBody() { return posts.empty() ? "" : posts.back().body; }
void loadNvs() { std::ifstream f(outDir + "/nvs.txt"); std::string k; float v; while (f >> k >> v) nvs[k] = v; }
void dumpOled() {
  transcript << stamp() << "OLED: " << (oledTopBar ? "[white top bar] " : "") << oledText() << "\n";
}

// ---------------- run 1: main scenarios ----------------
void run1() {
  section("1. Boot on the Lab 1 breadboard (Wi-Fi up, 24.0 C room)");
  tempC = 24.0f;
  setup();
  check(pinProblems.empty(), "every pin used is on the Lab 1 map, none of the leave-free pins touched");
  check(pinModes[PIN_RED] == OUTPUT && pinModes[PIN_YELLOW] == OUTPUT && pinModes[PIN_GREEN] == OUTPUT, "LEDs D2/D4/D15 set as outputs");
  check(pinModes[PIN_BUTTON] == INPUT_PULLUP, "button 1 (D32) uses INPUT_PULLUP, matching the no-resistor wiring");
  check(i2cSda == 21 && i2cScl == 22 && bmpAddrSeen == 0x76, "BMP280 on I2C SDA 21 / SCL 22 at 0x76");
  check(oledDc == 16 && oledRst == 17 && oledCs == 5 && spiStarted, "OLED on SPI: CS 5, DC 16, RES 17 (SCK 18, MOSI 23)");
  check(said(0, "BMP280: found at 0x76 (chip id 0x58)"), "sensor found at boot");
  check(said(0, "Alert threshold: 28.0 C"), "default threshold 28.0 C");
  check(led(PIN_YELLOW) && !led(PIN_GREEN), "yellow on before the first upload");
  check(said(0, "ATECC608A: ready"), "secure element found, provisioned, public key printed");
  check(wdtTimeout == 30 && wdtPanic && wdtWatching, "watchdog armed: reboot after 30 s without a loop pass");
  run(12000);
  check(postsSince(0) >= 2, "readings uploaded every 5 s once Wi-Fi joins (" + std::to_string(postsSince(0)) + " so far)");
  check(led(PIN_GREEN) && !led(PIN_YELLOW) && !led(PIN_RED), "green on, yellow and red off");
  check(tones.empty(), "buzzer silent at 24.0 C (below 28.0 C)");
  check(lastBody().find("\"alert\":false") != std::string::npos && lastBody().find("\"threshold_c\":28.0") != std::string::npos,
        "message says alert=false, threshold 28.0");
  check(oledHas("normal") && oledHas("24.00 C") && !oledTopBar, "OLED shows 'normal', 24.00 C, no alert bar");
  dumpOled();

  section("2. Alert test from the proposal: THRESH 15 (below room temperature)");
  size_t m = mark(); uint32_t t0 = now_ms;
  type("THRESH 15");
  check(said(m, "OK threshold 15.0 C (saved)"), "console replies OK and saves the threshold");
  check(said(m, "ALERT: 24.00 C is at/above the 15.0 C threshold"), "alert starts right away (no wait for next reading)");
  check(led(PIN_RED), "red LED on");
  check(oledTopBar && oledHas("TOO HOT"), "OLED top bar turns white with TOO HOT");
  dumpOled();
  run(5000);
  int b = beepsSince(t0);
  check(b >= 4 && b <= 6, "buzzer beeps about once a second on D27 (" + std::to_string(b) + " beeps in 5 s)");
  check(lastBody().find("\"alert\":true") != std::string::npos && lastBody().find("\"threshold_c\":15.0") != std::string::npos,
        "next upload says alert=true, threshold 15.0");

  section("3. Button 1 mutes the buzzer");
  m = mark();
  press(150);
  uint32_t t1 = now_ms;
  run(4000);
  check(said(m, "buzzer muted (button 1)"), "press is detected (debounced) and logged");
  check(beepsSince(t1) == 0, "no beeps after muting");
  check(led(PIN_RED), "red LED stays on while still too hot");
  check(oledHas("HOT/mute"), "OLED shows HOT/mute");

  section("4. Bad console input is rejected and the board keeps running");
  m = mark(); uint32_t t2 = now_ms;
  type("THRESH abc"); type("THRESH 500"); type("THRESH -5"); type("THRESH 20 30");
  type("LED 1 ON"); type(std::string(200, 'x')); type("");
  check(countSince(m, "ERR") == 6, "6 bad lines -> 6 ERR replies (" + std::to_string(countSince(m, "ERR")) + ")");
  check(said(m, "ERR line too long"), "200-character line rejected without overflow");
  m = mark();
  type("status");
  check(said(m, "OK temp=24.00 C  threshold=15.0 C  alert=ON (muted)"), "STATUS works (case-insensitive) and the threshold was not changed by bad input");
  run(6000);
  check(postsSince(t2) >= 1, "uploads continue after bad input");

  section("5. Hysteresis: clears only 0.5 C below the threshold, re-alerts unmuted");
  type("THRESH 23.8");
  tempC = 23.5f; m = mark(); run(6000);
  check(led(PIN_RED) && !said(m, "ALERT cleared"), "23.5 C with threshold 23.8: still alerting (inside the 0.5 C band)");
  tempC = 23.2f; m = mark(); run(6000);
  check(said(m, "ALERT cleared") && !led(PIN_RED), "23.2 C: alert clears, red LED off");
  check(oledHas("normal") && !oledTopBar, "OLED back to normal");
  tempC = 25.0f; uint32_t t3 = now_ms; run(6000);
  check(led(PIN_RED) && beepsSince(t3) >= 1, "25.0 C: new alert, buzzer beeps again (mute was only for the last alert)");
  m = mark(); type("MUTE");
  check(said(m, "OK muted"), "MUTE command also silences it");

  section("6. Wi-Fi drops: local alert still works, readings are buffered in flash");
  tempC = 22.0f; run(6000);                       // clear the alert first
  check(!led(PIN_RED), "alert cleared at 22.0 C");
  networkUp = false; size_t postsBefore = posts.size(); m = mark();
  uint32_t t4 = now_ms;
  tempC = 25.0f; run(22000);
  check(said(m, "WiFi: lost"), "the Wi-Fi loss is logged");
  check(posts.size() == postsBefore, "nothing uploaded while offline");
  long held = waiting();
  check(held >= 4 && !flash.empty(), "readings saved to flash (" + std::to_string(held) + " waiting)");
  check(led(PIN_RED) && beepsSince(t4) >= 5, "red LED + buzzer still alert with no network");
  check(led(PIN_YELLOW) && !led(PIN_GREEN), "yellow on, green off while offline");
  networkUp = true; uint32_t t5 = now_ms; run(45000);
  check(said(m, "WiFi: connected"), "reconnects on its own and logs it");
  check(waiting() == 0 && said(m, "BUFFER: all waiting readings delivered") && flash.empty(), "all waiting readings delivered, flash emptied");
  check(postsSince(t5) >= held && deliveredInOrder(), "delivered oldest first");
  run(6000);
  check(led(PIN_GREEN) && !led(PIN_YELLOW), "green again");

  section("7. Server down for 5 minutes: retries back off, nothing is lost");
  serverUp = false; m = mark(); uint32_t t6 = now_ms; run(300000);
  int tries = countCode(t6, -1);
  check(said(m, "-> -1"), "failed POST is logged with -1");
  check(tries >= 4 && tries <= 12, "retries back off to one a minute (" + std::to_string(tries) + " attempts in 300 s)");
  check(led(PIN_YELLOW) && !led(PIN_GREEN), "yellow on, green off");
  held = waiting();
  check(held >= 58, "every reading kept (" + std::to_string(held) + " waiting)");
  serverUp = true; uint32_t t7 = now_ms; run(70000);
  check(waiting() == 0 && postsSince(t7) >= held && deliveredInOrder(), "backlog delivered in order after the server returns");

  section("8. Secure element unplugged: alert works, nothing unsigned is sent");
  chipPresent = false; m = mark(); size_t before = posts.size(); tempC = 26.0f; run(12000);
  check(said(m, "not signed") && posts.size() == before && waiting() == 0, "nothing sent or stored without a signature");
  check(led(PIN_RED) && led(PIN_YELLOW), "local alert still on, yellow shows the problem");
  chipPresent = true; run(16000);
  check(posts.size() > before && posts.back().code == 200, "chip plugged back in is picked up and uploads resume");
  chipPresent = false; run(6000); chipLocked = false; chipPresent = true; m = mark(); before = posts.size(); run(16000);
  check(said(m, "NOT PROVISIONED") && posts.size() == before, "an unlocked chip is reported and left alone");
  chipLocked = true; run(16000);

  section("9. Very long outage: the buffer fills, the oldest readings are dropped");
  serverUp = false; m = mark(); run(5500000);
  held = waiting();
  check(said(m, "BUFFER: full, discarded the 50 oldest"), "dropping old readings is logged");
  check(held > 900 && held <= 1000, "buffer stays within 1000 readings (" + std::to_string(held) + ")");
  serverUp = true; t7 = now_ms; run(120000);
  check(waiting() == 0 && deliveredInOrder(), "the rest is delivered in order");

  section("10. OLED text fits on the 128 px screen");
  check(oledOverflows.empty(), oledOverflows.empty() ? "no line runs off the screen" : "line runs off the screen: " + oledOverflows[0]);
  check(wdtWorstGap < 30000, "watchdog fed on every pass");
  check(oledFrames > 10, "display refreshed on every reading (" + std::to_string(oledFrames) + " frames)");
  check(pinProblems.empty(), pinProblems.empty() ? "no pin misuse during the whole run" : "pin misuse: " + pinProblems[0]);

  section("11. Power cut while a backlog is half sent");
  serverUp = false; run(60000);
  long held2 = waiting();
  serverUp = true;
  uint32_t t = now_ms; while (countCode(t, 200) < 3 && now_ms < t + 120000) { loop(); now_ms += 10; }
  serverUp = false;
  check(held2 > 5 && !flash.empty(), "cut power with readings still in flash");
}

// ---------------- run 2: reboot ----------------
void run2() {
  section("12. Reboot: threshold kept in NVS, sensor missing at boot, BME280 clone (chip id 0x60)");
  loadNvs();
  loadWorld();
  bmpPresent = false; bmpChipId = 0x60; tempC = 24.0f;
  setup();
  check(said(0, "Alert threshold: 23.8 C"), "threshold 23.8 C from before the reboot is restored from NVS");
  check(said(0, "BMP280: NOT FOUND"), "missing sensor is reported");
  run(7000);
  check(said(0, "readings waiting from before") && !said(0, "BUFFER: 0 readings"), "readings from before the reboot are still in flash");
  check(countCode(0, 200) > 0 && flash.empty(), "and are delivered after the reboot");
  check(countCode(0, 409) == 3, "the 3 already delivered come back as 409 and are dropped (" + std::to_string(countCode(0, 409)) + ")");
  check(led(PIN_YELLOW), "yellow on without a sensor");
  posts.clear();
  bmpPresent = true; size_t m = mark(); run(7000);
  check(said(m, "found at 0x76 (chip id 0x60)"), "sensor plugged in later is picked up (clone chip id accepted)");
  check(!posts.empty() && posts.back().code == 200, "uploads start");
  check(led(PIN_RED), "24.0 C is above the restored 23.8 C threshold: red LED on");
}

int main(int argc, char **argv) {
  int which = argc > 1 ? atoi(argv[1]) : 1;
  outDir = argc > 2 ? argv[2] : ".";
  rngSeed = which;
  transcript.open(outDir + "/transcript_" + std::to_string(which) + ".txt");
  if (which == 1) { std::remove((outDir + "/nvs.txt").c_str()); std::remove((outDir + "/posts.tsv").c_str()); run1(); saveWorld(); }
  else run2();
  printf("\nRun %d: %d passed, %d failed. Transcript: %s/transcript_%d.txt\n", which, passes, fails, outDir.c_str(), which);
  return fails;
}
