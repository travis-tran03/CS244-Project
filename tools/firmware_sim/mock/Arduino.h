// PC stand-in for the Arduino/ESP32 core, just enough for firmware/src/main.cpp.
// The functions forward to the simulated breadboard in sim.cpp.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <strings.h>
#include <math.h>
#include <string>
#include <vector>
#include <algorithm>
#include <time.h>
using std::min;

#define HIGH 1
#define LOW 0
#define INPUT 0x01
#define OUTPUT 0x03
#define INPUT_PULLUP 0x05

namespace sim {
extern uint32_t now_ms;
void pinMode(int pin, int mode);
void digitalWrite(int pin, int value);
int digitalRead(int pin);
void tone(int pin, unsigned freq, unsigned long duration_ms);
void noTone(int pin);
void serialOut(const char *s);
int serialAvailable();
int serialRead();
}  // namespace sim

inline uint32_t millis() { return sim::now_ms; }
inline void delay(uint32_t ms) { sim::now_ms += ms; }
inline void pinMode(int pin, int mode) { sim::pinMode(pin, mode); }
inline void digitalWrite(int pin, int value) { sim::digitalWrite(pin, value); }
inline int digitalRead(int pin) { return sim::digitalRead(pin); }
inline void tone(int pin, unsigned freq, unsigned long duration = 0) { sim::tone(pin, freq, duration); }
inline void noTone(int pin) { sim::noTone(pin); }
inline void configTime(long, int, const char *, const char * = nullptr, const char * = nullptr) {}

class String {
  std::string s_;
 public:
  String(const char *c = "") : s_(c) {}
  String(int v) : s_(std::to_string(v)) {}
  String(float v, unsigned char decimals) {
    char b[40];
    snprintf(b, sizeof b, "%.*f", (int)decimals, v);
    s_ = b;
  }
  const char *c_str() const { return s_.c_str(); }
};

class Print {
 public:
  virtual ~Print() {}
  virtual void write_str(const char *s) = 0;
  size_t print(const char *s) { write_str(s); return strlen(s); }
  size_t println(const char *s = "") { write_str(s); write_str("\n"); return strlen(s) + 1; }
  // format attribute: g++ checks every printf in main.cpp against its arguments (-Wformat).
  size_t printf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    write_str(b);
    return strlen(b);
  }
};

class HardwareSerial : public Print {
 public:
  void begin(unsigned long) {}
  int available() { return sim::serialAvailable(); }
  int read() { return sim::serialRead(); }
  void write_str(const char *s) override { sim::serialOut(s); }
};
extern HardwareSerial Serial;

void setup();
void loop();
