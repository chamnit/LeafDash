// The e-paper test's Arduino stand-in, plus what the color LCD code needs.
#pragma once
#define millis epd_millis
#include "../epd/Arduino.h"
#undef millis
inline uint32_t millis() { static uint32_t t = 100000; return ++t; }   // 1 ms per look at the clock
#define FALLING 2
#define IRAM_ATTR
#define digitalPinToInterrupt(p) (p)
inline void attachInterrupt(int, void (*)(), int) {}
