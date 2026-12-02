// First-in, first-out queue of unsent readings, kept in flash (LittleFS) so it survives reboots.
//
// Records are one line each, appended to small segment files /q/00000001.log, /q/00000002.log, ...
// A segment is deleted once every record in it has been delivered. The read position is only kept
// in RAM, so after a reboot a half-sent segment is sent again from its start; the server answers
// 409 for the ones it already has, and the caller drops those. This avoids rewriting files.
// When the queue is full, the oldest segment is thrown away so that new readings are still kept.
#pragma once
#include <Arduino.h>
#include <FS.h>
#include <LittleFS.h>

class FlashQueue {
 public:
  static const uint32_t SEG_RECORDS = 50;
  static const uint32_t MAX_SEGMENTS = 20;                     // 1000 readings
  static const uint32_t CAPACITY = SEG_RECORDS * MAX_SEGMENTS;

  bool begin() {
    ok_ = LittleFS.begin(true);                                // true: format on first use
    if (!ok_) return false;
    LittleFS.mkdir("/q");
    uint32_t lo = 0, hi = 0;
    File dir = LittleFS.open("/q");
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      const char *name = f.name();
      const char *slash = strrchr(name, '/');
      uint32_t id = strtoul(slash ? slash + 1 : name, nullptr, 10);
      if (!id) continue;
      if (!lo || id < lo) lo = id;
      if (id > hi) hi = id;
    }
    dir.close();
    first_ = lo ? lo : 1;
    last_ = lo ? hi : 0;                                       // last_ < first_ means empty
    while (segments() > MAX_SEGMENTS) removeSegment(first_++);
    count_ = 0;
    for (uint32_t id = first_; id <= last_; id++) {
      left_[id % MAX_SEGMENTS] = countRecords(id);
      count_ += left_[id % MAX_SEGMENTS];
    }
    offset_ = 0;
    sealed_ = true;                       // never append after a line a power cut may have torn
    dropEmptyHead();
    return true;
  }

  uint32_t count() const { return count_; }

  // Appends one record (no newline in it). *dropped = old records discarded to make room.
  bool push(const char *line, uint32_t *dropped) {
    *dropped = 0;
    if (!ok_) return false;
    if (sealed_ || last_ < first_ || written_ >= SEG_RECORDS) {
      while (segments() >= MAX_SEGMENTS) {
        *dropped += left_[first_ % MAX_SEGMENTS];
        count_ -= left_[first_ % MAX_SEGMENTS];
        removeSegment(first_++);
        offset_ = 0;
      }
      last_++;
      written_ = 0;
      left_[last_ % MAX_SEGMENTS] = 0;
      sealed_ = false;
    }
    char path[24];
    segmentPath(last_, path);
    File f = LittleFS.open(path, "a");
    if (!f) { sealed_ = true; return false; }
    size_t n = f.print(line);
    n += f.print("\n");
    f.close();
    if (n != strlen(line) + 1) { sealed_ = true; return false; }   // flash full or write error
    written_++;
    left_[last_ % MAX_SEGMENTS]++;
    count_++;
    return true;
  }

  // Copies the oldest record into buf. Returns false when empty. A record that does not fit or
  // cannot be read comes back as "" so that the caller can discard it with pop().
  bool peek(char *buf, size_t size) {
    if (!count_) return false;
    buf[0] = 0;
    headBytes_ = 0;
    char path[24];
    segmentPath(first_, path);
    File f = LittleFS.open(path, "r");
    if (!f || !f.seek(offset_)) return true;
    size_t n = 0;
    bool fits = true;
    for (int c = f.read(); c >= 0; c = f.read()) {
      headBytes_++;
      if (c == '\n') break;
      if (n + 1 < size) buf[n++] = (char)c; else fits = false;
    }
    buf[fits ? n : 0] = 0;
    f.close();
    return true;
  }

  // Removes the record last returned by peek().
  void pop() {
    if (!count_) return;
    offset_ += headBytes_;
    headBytes_ = 0;
    left_[first_ % MAX_SEGMENTS]--;
    count_--;
    dropEmptyHead();
  }

 private:
  uint32_t first_ = 1, last_ = 0;       // oldest and newest segment ids
  uint32_t left_[MAX_SEGMENTS] = {0};   // undelivered records per segment
  uint32_t count_ = 0, written_ = 0, offset_ = 0, headBytes_ = 0;
  bool ok_ = false, sealed_ = true;

  uint32_t segments() const { return last_ + 1 - first_; }
  static void segmentPath(uint32_t id, char out[24]) { snprintf(out, 24, "/q/%08lu.log", (unsigned long)id); }
  static void removeSegment(uint32_t id) { char p[24]; segmentPath(id, p); LittleFS.remove(p); }

  void dropEmptyHead() {
    while (segments() && left_[first_ % MAX_SEGMENTS] == 0) {
      removeSegment(first_++);
      offset_ = 0;
    }
  }

  static uint32_t countRecords(uint32_t id) {
    char path[24];
    segmentPath(id, path);
    File f = LittleFS.open(path, "r");
    if (!f) return 0;
    uint32_t n = 0;
    int c, prev = '\n';
    while ((c = f.read()) >= 0) { if (c == '\n') n++; prev = c; }
    if (prev != '\n') n++;                // torn last line: counted, then rejected by the caller
    f.close();
    return n;
  }
};
