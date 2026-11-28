#pragma once
#include "Arduino.h"
struct SPISettings{SPISettings(uint32_t,int,int){}};
struct SPIClass{void begin(int,int,int,int){} void beginTransaction(SPISettings){} void endTransaction(){} uint8_t transfer(uint8_t b){return b;}};
static SPIClass SPI;
