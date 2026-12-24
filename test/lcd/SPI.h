#pragma once
#include "Arduino.h"
struct SPISettings { SPISettings(uint32_t, int, int) {} };
struct SPIClass {
  size_t bytes = 0;
  void begin(int, int, int, int) {} void beginTransaction(SPISettings) {} void endTransaction() {}
  uint8_t transfer(uint8_t b) { bytes++; return b; }
  void writeBytes(const uint8_t*, uint32_t n) { bytes += n; }
};
static SPIClass SPI;
