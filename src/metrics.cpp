#include "metrics.h"
#include "units.h"
#include "shared.h"
#include "settings.h"
#include "storage.h"
#include "trip.h"
#include "clock.h"

static const char* NAMES[M_COUNT] = {
  "Pack energy (kWh)", "State of charge", "GIDs", "Range (estimate)", "State of health", "Hx",
  "Capacity (Ah)", "Pack temperature", "Tire pressures", "Cell spread", "Lowest cell",
  "Pack voltage", "12V battery", "Power", "Trip distance", "Trip efficiency", "Blank",
  "Trip energy used (kWh)", "Trip regen (kWh)", "Time", "Date", "Speed",
};
static const char* SHORT[M_COUNT] = {
  "kWh", "SOC", "GIDs", "Range", "SOH", "Hx", "Ah", "Temp", "Tires",
  "Spread", "Low", "Pack", "12V", "Power", "Trip", "Eff", "",
  "Used", "Regen", "Time", "Date", "Speed",
};
static const char* MENU[M_COUNT] = {
  "Pack kWh", "SOC", "GIDs", "Range", "SOH", "Hx", "Capacity Ah", "Pack temp", "Tires",
  "Cell spread", "Lowest cell", "Pack volts", "12V battery", "Power", "Trip distance", "Trip eff", "Blank",
  "Trip kWh used", "Trip regen", "Time", "Date", "Speed",
};

const uint8_t METRIC_ORDER[M_COUNT] = {
  M_KWH, M_SOC, M_GIDS, M_RANGE, M_SOH, M_HX, M_AH, M_TEMP, M_TIRES, M_SPREAD, M_LOWCELL,
  M_PACKV, M_V12, M_POWER, M_TRIPDIST, M_TRIPEFF, M_TRIPKWH, M_TRIPREGEN, M_SPEED, M_TIME, M_DATE, M_BLANK,
};

uint8_t metricNext(uint8_t id, int dir) {
  int pos = 0;
  for (int i = 0; i < M_COUNT; i++) if (METRIC_ORDER[i] == id) pos = i;
  return METRIC_ORDER[(pos + (dir > 0 ? 1 : M_COUNT - 1)) % M_COUNT];
}
static const char* SLOTS[SLOT_COUNT] = { "Left upper", "Left lower", "Right 1", "Right 2", "Right 3", "Right 4" };

const char* metricName(uint8_t id) { return id < M_COUNT ? NAMES[id] : "?"; }
const char* metricShort(uint8_t id) { return id < M_COUNT ? SHORT[id] : ""; }
const char* metricMenu(uint8_t id) { return id < M_COUNT ? MENU[id] : "?"; }
const char* slotName(uint8_t slot) { return slot < SLOT_COUNT ? SLOTS[slot] : "?"; }

// Average efficiency of the last 10 drives with a distance, weighted by
// distance (sum of metres / sum of net kWh). Recomputed when a trip is added.
static bool recentEfficiency(float& metresPerKwh) {
  static uint32_t cachedCount = UINT32_MAX;
  static float cEff = 0;
  uint32_t n = storageTripCount();
  if (n != cachedCount) {
    cachedCount = n;
    double dist = 0, kwh = 0;
    int used = 0;
    for (uint32_t i = n; i-- > 0 && used < 10;) {
      TripRec r;
      uint32_t m;
      if (!storageReadTrip(i, r) || (r.flags & TRIP_CHARGE) || !tripMetres(r, m) || !m) continue;
      float net = ((float)r.whUsed - (float)r.whIn) / 1000.0f;
      if (net < 0.5f) continue;
      dist += m;
      kwh += net;
      used++;
    }
    cEff = kwh > 0 ? dist / kwh : 0;
  }
  metresPerKwh = cEff;
  return cEff > 0;
}

bool metricValue(uint8_t id, String& value, String& unit, String& suffix) {
  const bool g1 = fresh(leaf.g1, leaf.g1At), g2 = fresh(leaf.g2, leaf.g2At), g4 = fresh(leaf.g4, leaf.g4At);
  value = "--"; unit = ""; suffix = "";
  float kwh = 0, lo = 0, hi = 0;
  switch (id) {
    case M_KWH:
      unit = "kWh"; suffix = " kWh";
      if (!packKwh(kwh)) return false;
      value = String(kwh, 1); return true;
    case M_SOC:
      unit = "%"; suffix = "% SOC";
      if (!g1) return false;
      value = leaf.socPct >= 99.95f ? String("100") : String(leaf.socPct, 1); return true;
    case M_GIDS:
      unit = "GIDs"; suffix = " GIDs";
      if (!leaf.gids || millis() - leaf.gidsAt > 60000) return false;
      value = String(leaf.gids); return true;
    case M_RANGE: {
      float eff;
      bool ok = recentEfficiency(eff);
      unit = distName(); suffix = String(" ") + distName() + " range";
      if (!ok || !packKwh(kwh)) return false;
      value = String((int)lround(metresTo(kwh * eff))); return true;
    }
    case M_SOH:
      unit = "%"; suffix = "% SOH";
      if (!g1) return false;
      value = String(leaf.sohPct, 1); return true;
    case M_HX:
      unit = "%"; suffix = "% Hx";
      if (!g1) return false;
      value = String(leaf.hxPct, 2); return true;
    case M_AH:
      unit = "Ah"; suffix = " Ah";
      if (!g1) return false;
      value = String(leaf.ah, 2); return true;
    case M_TEMP:
      unit = tempUnit(); suffix = String(tempUnit()) + " pack";
      if (!g4) return false;
      value = fmtTemp(leaf.tMax); return true;
    case M_TIRES:
      unit = ""; suffix = " psi";
      if (!tireRange(lo, hi)) return false;
      value = String((int)lroundf(lo)) + "-" + String((int)lroundf(hi)); return true;
    case M_SPREAD:
      unit = "mV"; suffix = " mV spread";
      if (!g2) return false;
      value = String(leaf.cellMax - leaf.cellMin); return true;
    case M_LOWCELL:
      unit = "mV"; suffix = " mV low cell";
      if (!g2) return false;
      value = String(leaf.cellMin); return true;
    case M_PACKV:
      unit = "V"; suffix = " V pack";
      if (!g2) return false;
      value = String(leaf.packV, 1); return true;
    case M_V12:
      unit = "V"; suffix = " V 12V batt";
      if (!g1 || leaf.v12 <= 0) return false;
      value = String(leaf.v12, 2); return true;
    case M_POWER:
      unit = "kW"; suffix = " kW";
      if (!g1 || !g2 || leaf.packV <= 0) return false;
      value = String((int)lroundf(leaf.packV * leaf.currentA / 1000.0f)); return true;
    case M_TRIPDIST:
      unit = distName(); suffix = String(" ") + distName() + " trip";
      if (!tripLive.active || !tripLive.distanceKnown) return false;
      value = fmtDist(metresTo(tripLive.distanceM)); return true;
    case M_TRIPEFF: {
      unit = ""; suffix = String(" ") + distName() + "/kWh";
      float net = (tripLive.whUsed - tripLive.whIn) / 1000.0f;
      if (!tripLive.active || !tripLive.distanceKnown || net < 0.05f) return false;
      value = String(metresTo(tripLive.distanceM) / net, 1); return true;
    }
    case M_TRIPKWH:                      // net: out of the pack minus regen, like the TRIP page
      unit = "kWh"; suffix = " kWh used";
      if (!tripLive.active) return false;
      value = String((tripLive.whUsed - tripLive.whIn) / 1000.0f, 1); return true;
    case M_TRIPREGEN:
      unit = "kWh"; suffix = " kWh regen";
      if (!tripLive.active) return false;
      value = String(tripLive.whIn / 1000.0f, 1); return true;
    case M_SPEED: {
      // From the wheel-speed signal (2011-2017), once calibrated on a drive.
      unit = distUnit() == ODO_KM ? "km/h" : "mph"; suffix = String(" ") + unit;
      if (!tripLive.active) return false;
      if (!tripLive.moving) { value = "0"; return true; }
      if (tripLive.speedKmh < 0 || millis() - tripLive.speedAt > 6000) return false;
      value = String((int)lroundf(distUnit() == ODO_KM ? tripLive.speedKmh : tripLive.speedKmh / 1.609344f));
      return true;
    }
    case M_TIME: case M_DATE: {
      unit = ""; suffix = "";
      if (!clockValid()) return false;
      time_t t = clockNow(); struct tm lt; localtime_r(&t, &lt);
      if (id == M_TIME) { value = fmtClock(lt); return true; }
      static const char* wd[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
      value = fmtShortDate(lt); suffix = String(" ") + wd[lt.tm_wday];   // "11/28 Sat" in the big areas
      return true;
    }
    default:
      value = ""; return false;            // M_BLANK
  }
}
