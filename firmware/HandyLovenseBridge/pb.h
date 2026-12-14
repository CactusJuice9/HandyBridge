#pragma once
// Minimal protobuf (proto3) writer/reader - just enough for the Handy hdy_rpc protocol.
#include <Arduino.h>

class PbWriter {
 public:
  uint8_t buf[256];
  size_t len = 0;
  bool overflow = false;

  void clear() { len = 0; overflow = false; }
  void byte(uint8_t b) {
    if (len < sizeof(buf)) buf[len++] = b; else overflow = true;
  }
  void varint(uint64_t v) {
    while (v >= 0x80) { byte((uint8_t)(v | 0x80)); v >>= 7; }
    byte((uint8_t)v);
  }
  void tag(uint32_t field, uint8_t wt) { varint(((uint64_t)field << 3) | wt); }
  // proto3: default (zero) values are simply omitted
  void u32(uint32_t f, uint32_t v) { if (v) { tag(f, 0); varint(v); } }
  void i32(uint32_t f, int32_t v)  { if (v) { tag(f, 0); varint((uint64_t)(int64_t)v); } }
  void boolean(uint32_t f, bool v) { if (v) { tag(f, 0); varint(1); } }
  void f32(uint32_t f, float v) {
    if (v == 0.0f) return;
    tag(f, 5);
    uint8_t p[4]; memcpy(p, &v, 4);
    for (int i = 0; i < 4; i++) byte(p[i]);
  }
  void f64(uint32_t f, double v) {
    if (v == 0.0) return;
    tag(f, 1);
    uint8_t p[8]; memcpy(p, &v, 8);
    for (int i = 0; i < 8; i++) byte(p[i]);
  }
  void bytes(uint32_t f, const uint8_t* d, size_t n) {
    tag(f, 2); varint(n);
    for (size_t i = 0; i < n; i++) byte(d[i]);
  }
  // Embedded message. Always written, even when empty (needed for oneof selection).
  void sub(uint32_t f, const PbWriter* w) {
    if (w) bytes(f, w->buf, w->len); else bytes(f, nullptr, 0);
  }
};

struct PbField {
  uint32_t num = 0;
  uint8_t wt = 0;
  uint64_t v = 0;
  const uint8_t* p = nullptr;
  size_t n = 0;
  float asFloat() const { uint32_t u = (uint32_t)v; float f; memcpy(&f, &u, 4); return f; }
  int64_t asSint() const { return (int64_t)(v >> 1) ^ -(int64_t)(v & 1); }
};

class PbReader {
  const uint8_t* p;
  const uint8_t* end;
 public:
  PbReader(const uint8_t* d, size_t n) : p(d), end(d + n) {}
  bool varint(uint64_t& out) {
    out = 0; int s = 0;
    while (p < end && s < 64) {
      uint8_t b = *p++;
      out |= (uint64_t)(b & 0x7F) << s;
      if (!(b & 0x80)) return true;
      s += 7;
    }
    return false;
  }
  bool next(PbField& f) {
    if (p >= end) return false;
    uint64_t key;
    if (!varint(key)) return false;
    f.num = (uint32_t)(key >> 3); f.wt = key & 7; f.v = 0; f.p = nullptr; f.n = 0;
    switch (f.wt) {
      case 0: return varint(f.v);
      case 1: if (end - p < 8) return false; memcpy(&f.v, p, 8); p += 8; return true;
      case 2: {
        uint64_t n;
        if (!varint(n) || (uint64_t)(end - p) < n) return false;
        f.p = p; f.n = (size_t)n; p += n; return true;
      }
      case 5: {
        if (end - p < 4) return false;
        uint32_t u; memcpy(&u, p, 4); f.v = u; p += 4; return true;
      }
      default: return false;
    }
  }
};
