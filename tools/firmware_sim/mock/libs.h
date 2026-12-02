// PC stand-ins for the ESP32 libraries main.cpp uses. Each tiny header (Wire.h, WiFi.h, ...) includes this.
#pragma once
#include "Arduino.h"
#include <map>
#include <memory>

namespace sim {
// I2C / SPI / sensor
void i2cBegin(int sda, int scl);
void spiBegin();
bool bmpBegin(uint8_t addr, uint8_t chipid);
float bmpTemp();
float bmpPressurePa();
// OLED
void oledCreated(int w, int h, int dc, int rst, int cs);
bool oledBegin();
struct OledItem { int x, y, size; bool inverted; std::string text; };
void oledShow(const std::vector<OledItem> &frame, bool topBarWhite);
void oledOverflow(const std::string &text, int x_end);
// Wi-Fi / HTTP
enum WlStatus { WL_IDLE = 0, WL_CONN = 3, WL_DISC = 6 };
int wifiStatus();
void wifiBegin(const char *ssid, const char *pass);
void wifiDisconnect();
int rssi();
int httpPost(const std::string &url, const std::string &body, const std::string &sig);
// NVS
bool prefGet(const std::string &ns, const std::string &key, float &out);
void prefPut(const std::string &ns, const std::string &key, float v);
uint32_t random32();
// Flash filesystem: path -> contents
extern std::map<std::string, std::string> flash;
// Secure element
extern bool chipPresent, chipLocked;
extern int signCount;
// Watchdog
void wdtInit(uint32_t seconds, bool panic);
void wdtAdd();
void wdtReset();
}  // namespace sim

// ---- Wire ----
class TwoWire {
 public:
  bool begin(int sda, int scl) { sim::i2cBegin(sda, scl); return true; }
};
extern TwoWire Wire;

// ---- SPI (ESP32 VSPI defaults: SCK 18, MISO 19, MOSI 23, SS 5) ----
class SPIClass {
 public:
  void begin() { sim::spiBegin(); }
};
extern SPIClass SPI;

// ---- WiFi ----
typedef enum { WL_IDLE_STATUS = 0, WL_CONNECTED = 3, WL_DISCONNECTED = 6 } wl_status_t;
#define WIFI_STA 1
class WiFiClass {
 public:
  wl_status_t status() { return (wl_status_t)sim::wifiStatus(); }
  bool mode(int) { return true; }
  bool setAutoReconnect(bool) { return true; }
  bool disconnect() { sim::wifiDisconnect(); return true; }
  int begin(const char *ssid, const char *pass) { sim::wifiBegin(ssid, pass); return 0; }
  int8_t RSSI() { return (int8_t)sim::rssi(); }
};
extern WiFiClass WiFi;

class WiFiClientSecure {
 public:
  void setCACert(const char *) {}
};

class HTTPClient {
  std::string url_, sig_;
 public:
  void setConnectTimeout(int32_t) {}
  void setTimeout(uint16_t) {}
  bool begin(const char *url) { url_ = url; return true; }
  bool begin(WiFiClientSecure &, const char *url) { url_ = url; return true; }
  void addHeader(const char *k, const char *v) { if (!strcmp(k, "X-Signature")) sig_ = v; }
  int POST(uint8_t *body, size_t n) { return sim::httpPost(url_, std::string((const char *)body, n), sig_); }
  void end() {}
};

// ---- Preferences (NVS) ----
class Preferences {
  std::string ns_;
 public:
  bool begin(const char *ns, bool = false) { ns_ = ns; return true; }
  void end() {}
  float getFloat(const char *k, float dflt) { float v; return sim::prefGet(ns_, k, v) ? v : dflt; }
  size_t putFloat(const char *k, float v) { sim::prefPut(ns_, k, v); return sizeof v; }
};

// ---- esp_random ----
inline uint32_t esp_random() { return sim::random32(); }

// ---- mbedtls SHA-256 (implemented in sim.cpp) ----
typedef enum { MBEDTLS_MD_SHA256 = 6 } mbedtls_md_type_t;
typedef struct { int type; } mbedtls_md_info_t;
const mbedtls_md_info_t *mbedtls_md_info_from_type(mbedtls_md_type_t t);
int mbedtls_md(const mbedtls_md_info_t *info, const unsigned char *input, size_t ilen, unsigned char *output);

// ---- LittleFS (kept in memory) ----
class File {
  std::string path_, name_;
  size_t pos_ = 0;
  bool open_ = false, dir_ = false;
  std::vector<std::string> entries_;
  size_t next_ = 0;
 public:
  File() {}
  File(const std::string &path, bool dir) : path_(path), open_(true), dir_(dir) {
    name_ = path.substr(path.rfind('/') + 1);
    if (dir_) for (auto &kv : sim::flash) if (kv.first.rfind(path + "/", 0) == 0) entries_.push_back(kv.first);
  }
  explicit operator bool() const { return open_; }
  const char *name() const { return name_.c_str(); }
  File openNextFile() { return next_ < entries_.size() ? File(entries_[next_++], false) : File(); }
  bool seek(uint32_t pos) { if (pos > sim::flash[path_].size()) return false; pos_ = pos; return true; }
  int read() { const std::string &d = sim::flash[path_]; return pos_ < d.size() ? (unsigned char)d[pos_++] : -1; }
  size_t print(const char *s) { sim::flash[path_] += s; return strlen(s); }
  void close() { open_ = false; }
};
class LittleFSClass {
 public:
  bool begin(bool = false) { return true; }
  bool mkdir(const char *) { return true; }
  File open(const char *path, const char *mode = "r") {
    if (!strcmp(path, "/q")) return File(path, true);
    if (strcmp(mode, "a") && !sim::flash.count(path)) return File();
    sim::flash[path];
    return File(path, false);
  }
  bool remove(const char *path) { return sim::flash.erase(path) > 0; }
};
extern LittleFSClass LittleFS;

// ---- SparkFun ATECCX08a: only the read and sign calls exist, so the firmware cannot compile if it
// ever tries to configure or lock the chip. The "signature" is the digest followed by zeros; the
// replay script checks the digest and then signs the body with a real P-256 key in the chip's place.
class ATECCX08A {
 public:
  uint8_t serialNumber[10] = {0}, publicKey64Bytes[64] = {0}, signature[64] = {0};
  bool configLockStatus = false, dataOTPLockStatus = false;
  bool begin(uint8_t addr, TwoWire &, HardwareSerial &) { return sim::chipPresent && addr == 0x60; }
  bool readConfigZone(bool) {
    if (!sim::chipPresent) return false;
    serialNumber[0] = 0x01; serialNumber[1] = 0x23; serialNumber[8] = 0xEE;
    configLockStatus = dataOTPLockStatus = sim::chipLocked;
    return true;
  }
  bool generatePublicKey(uint16_t, bool) { memset(publicKey64Bytes, 0xAB, 64); return sim::chipPresent; }
  bool createSignature(uint8_t *digest, uint16_t) {
    if (!sim::chipPresent) return false;
    memset(signature, 0, 64); memcpy(signature, digest, 32); sim::signCount++;
    return true;
  }
};

// ---- watchdog / reset reason ----
inline int esp_task_wdt_init(uint32_t s, bool panic) { sim::wdtInit(s, panic); return 0; }
inline int esp_task_wdt_add(void *) { sim::wdtAdd(); return 0; }
inline int esp_task_wdt_reset() { sim::wdtReset(); return 0; }
inline int esp_reset_reason() { return 1; }

// ---- Adafruit SSD1306 (128x64, 6x8 px font per text size unit) ----
#define SSD1306_SWITCHCAPVCC 0x02
#define SSD1306_BLACK 0
#define SSD1306_WHITE 1
class Adafruit_SSD1306 : public Print {
  std::vector<sim::OledItem> items_;
  int cx_ = 0, cy_ = 0, size_ = 1, color_ = SSD1306_WHITE;
  bool topBar_ = false;
 public:
  Adafruit_SSD1306(int w, int h, SPIClass *, int dc, int rst, int cs) { sim::oledCreated(w, h, dc, rst, cs); }
  bool begin(int) { return sim::oledBegin(); }
  void clearDisplay() { items_.clear(); topBar_ = false; }
  void setTextSize(int s) { size_ = s; }
  void setTextColor(int c) { color_ = c; }
  void setCursor(int x, int y) { cx_ = x; cy_ = y; }
  void fillRect(int x, int y, int w, int, int c) { if (c == SSD1306_WHITE && x == 0 && y == 0 && w >= 128) topBar_ = true; }
  void write_str(const char *s) override {
    items_.push_back({cx_, cy_, size_, color_ == SSD1306_BLACK, s});
    cx_ += (int)strlen(s) * 6 * size_;
    if (cx_ > 128) sim::oledOverflow(s, cx_);
  }
  void display() { sim::oledShow(items_, topBar_); }
};

// ---- Adafruit BMP280 ----
class Adafruit_BMP280 {
 public:
  enum sensor_mode { MODE_NORMAL = 3 };
  enum sensor_sampling { SAMPLING_X2 = 2, SAMPLING_X16 = 5 };
  enum sensor_filter { FILTER_X4 = 2 };
  enum standby_duration { STANDBY_MS_500 = 4 };
  Adafruit_BMP280(TwoWire *) {}
  bool begin(uint8_t addr, uint8_t chipid) { return sim::bmpBegin(addr, chipid); }
  void setSampling(sensor_mode, sensor_sampling, sensor_sampling, sensor_filter, standby_duration) {}
  float readTemperature() { return sim::bmpTemp(); }
  float readPressure() { return sim::bmpPressurePa(); }
};
