// Plays the touch chip: g_touch is the 6-byte reply (finger count in [1]).
#pragma once
#include "Arduino.h"
static uint8_t g_touch[6];
struct TwoWire {
  int at = 0;
  void begin(int, int) {} void beginTransmission(uint8_t) {} size_t write(uint8_t) { return 1; }
  uint8_t endTransmission() { return 0; }
  uint8_t requestFrom(uint8_t, uint8_t n) { at = 0; return n; }
  int read() { return g_touch[at++]; }
};
static TwoWire Wire;
