// Distance units and date/time formats for the screen, web page and exports.
//
// Trip records always store the odometer in metres, converted when it is
// read using the car's odometer units (CAN 0x355: fixed by the car's market;
// the dash display setting doesn't change it, per OVMS). Changing the
// LeafDash setting never mixes units inside the log: everything is
// converted only when shown.
#pragma once
#include <Arduino.h>
#include <time.h>
#include "settings.h"
#include "storage.h"

static const double M_PER_MI = 1609.344;

// Units to show: the setting, or the car's own when set to "same as the car".
inline uint8_t distUnit() {
  uint8_t u = settings.distUnits ? settings.distUnits : settings.carUnits;
  return u == ODO_KM ? ODO_KM : ODO_MI;
}
inline const char* distName() { return distUnit() == ODO_KM ? "km" : "mi"; }
inline double metresTo(double m) { return m / (distUnit() == ODO_KM ? 1000.0 : M_PER_MI); }
inline uint32_t odoToMetres(uint32_t odo, uint8_t units) {
  return (uint32_t)llround(odo * (units == ODO_KM ? 1000.0 : M_PER_MI));
}

// A distance for the screen: one decimal under 100 ("12.4"), whole above ("231").
inline String fmtDist(double d) { return d < 99.95 ? String(d, 1) : String((long)lround(d)); }

// Trip distance in metres, false if the odometer wasn't read at both ends.
inline bool tripMetres(const TripRec& r, uint32_t& m) {
  if (r.odoStartM == ODO_NONE || r.odoEndM == ODO_NONE || r.odoEndM < r.odoStartM) { m = 0; return false; }
  m = r.odoEndM - r.odoStartM;
  return true;
}

// "8:12 PM" / "20:12"
inline String fmtClock(const struct tm& t) {
  char b[32];                     // sized for any int, so the compiler can't warn about truncation
  if (settings.clock24) snprintf(b, sizeof b, "%d:%02d", t.tm_hour, t.tm_min);
  else snprintf(b, sizeof b, "%d:%02d%s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? "a" : "p");
  return b;
}
// Short date without the year: "11/24", "24/11", "11-24"
inline String fmtShortDate(const struct tm& t) {
  char b[32];
  if (settings.dateFmt == 1)      snprintf(b, sizeof b, "%d/%d", t.tm_mday, t.tm_mon + 1);
  else if (settings.dateFmt == 2) snprintf(b, sizeof b, "%02d-%02d", t.tm_mon + 1, t.tm_mday);
  else                            snprintf(b, sizeof b, "%d/%d", t.tm_mon + 1, t.tm_mday);
  return b;
}
