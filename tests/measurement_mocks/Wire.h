#pragma once
#include <cstdint>
struct MockWire {
  uint16_t registers[256] = {};
  uint8_t bytes[3] = {};
  uint8_t size = 0;
  uint8_t selected = 0;
  uint8_t readCount = 0;
  bool fail = false;
  bool mismatch = false;
  void (*onRead)(uint8_t) = nullptr;
  int transmissions = 0;
  int failOnTransmission = -1;
  void setTimeOut(uint32_t) {}
  bool begin(int, int) { return true; }
  void beginTransmission(int) { size = 0; }
  void write(uint8_t value) { bytes[size++] = value; }
  uint8_t endTransmission(bool = true) {
    ++transmissions;
    if (fail || transmissions == failOnTransmission) return 2;
    selected = bytes[0];
    if (size == 3) registers[selected] = (uint16_t(bytes[1]) << 8) | bytes[2];
    return 0;
  }
  uint8_t requestFrom(int, int) {
    if (onRead) onRead(selected);
    readCount = 0;
    return 2;
  }
  int available() { return 2 - readCount; }
  int read() {
    const uint16_t value = registers[selected] ^ (mismatch ? 8 : 0);
    return readCount++ == 0 ? value >> 8 : value & 255;
  }
};
extern MockWire Wire;
