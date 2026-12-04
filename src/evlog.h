// Power-on event log: what LeafDash did and when (Bluetooth, Wi-Fi, car).
//
// Kept in flash so it survives a power cycle: each power-on starts a new log
// and the previous three are kept. If something didn't connect, power-cycle,
// then open the web page: Diagnostics shows what happened last time.
//
// Small on purpose: at most EVLOG_MAX bytes per power-on, and a message that
// repeats is written once with a count ("x12").
#pragma once
#include <Arduino.h>

#define EVLOG_MAX 6144
#define EVLOG_KEEP 4                        // power-ons kept: this one and the three before

void evlogBegin();                          // after storageBegin()
void evlog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));   // also printed to Serial
String evlogRead(int age);                  // 0 = this power-on, 1 = the one before, ... ("" if none)
