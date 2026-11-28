// Wall-clock time for trip dates.
//
// Sources, best first:
//   1. DS3231 RTC module (optional, keeps time with its own coin cell)
//   2. Internet time (NTP) whenever the board is on home Wi-Fi
//   3. The browser's clock when you open the LeafDash web page
//
// Without an RTC the time is lost when USB power drops. Trips recorded before
// the clock is set in the same power-on session get their dates filled in
// once it is set ("backfill"). Trips from a session that never got the time
// stay undated.
#pragma once
#include <Arduino.h>

void clockBegin();               // call once after the I2C bus is up
bool clockValid();               // true when the wall clock is known
uint32_t clockNow();             // UTC seconds since 1970, 0 if unknown
uint32_t clockUptime();          // seconds since boot
uint32_t clockBootId();          // counts power-ons; ties trips to a session
bool clockHasRtc();
const char* clockSource();       // "RTC" (clock chip), "NTP" (internet), "browser" (phone/computer) or "none"

// Set the clock from a trusted source. Writes the RTC if one is fitted and
// backfills undated trips from this session.
void clockSet(uint32_t epoch, const char* source);
