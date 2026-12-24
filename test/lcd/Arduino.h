// The e-paper test's Arduino stand-in, plus what the color LCD code needs.
#pragma once
#include "../epd/Arduino.h"
#define FALLING 2
#define IRAM_ATTR
#define digitalPinToInterrupt(p) (p)
inline void attachInterrupt(int, void (*)(), int) {}
