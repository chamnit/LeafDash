// Things the main screen's six areas can show. The user picks one per area
// (settings.slots[]), on the device's settings menu or the setup web page.
#pragma once
#include <Arduino.h>

enum MetricId : uint8_t {
  M_KWH, M_SOC, M_GIDS, M_RANGE, M_SOH, M_HX, M_AH, M_TEMP, M_TIRES,
  M_SPREAD, M_LOWCELL, M_PACKV, M_V12, M_POWER, M_TRIPDIST, M_TRIPEFF, M_BLANK,
  // Added later. New ids always go at the end, because the numbers are saved
  // in settings; metricNext() gives the order they're offered in.
  M_TRIPKWH, M_TRIPREGEN, M_TIME, M_DATE, M_SPEED,
  M_TRIPOUT,     // energy out of the pack this trip (before regen); M_TRIPKWH is the net
  M_CHGEFF,      // efficiency since the last charge
  M_DRVEFF,      // trip efficiency without heat/A/C and accessories
  M_KWHMEAS,     // energy left by the measured SOC curve (soccurve.h)
  M_COUNT
};

// Main-screen areas
enum SlotId : uint8_t { SLOT_BIG, SLOT_SMALL, SLOT_ROW1, SLOT_ROW2, SLOT_ROW3, SLOT_ROW4, SLOT_COUNT };

const char* metricName(uint8_t id);      // for menus: "Pack energy (kWh)"
const char* metricShort(uint8_t id);     // row label: "SOH"
const char* metricMenu(uint8_t id);      // compact menu name: "Pack kWh"
const char* slotName(uint8_t slot);      // "Left upper", "Left lower", "Right 1"...

// The order choices are offered in (menus, setup page): Blank last.
extern const uint8_t METRIC_ORDER[M_COUNT];
uint8_t metricNext(uint8_t id, int dir); // next / previous choice in that order

// Current value. value = "72.4", unit = "%", suffix = "% SOC" (for the big /
// small areas, where there's no row label). Returns false if no data ("--").
bool metricValue(uint8_t id, String& value, String& unit, String& suffix);

// Efficiency since the last charge (metres per net kWh) and the distance it
// covers: every drive since the battery was last charged, including the one
// running now. A charge is a trip that charged (car on), or the battery
// gaining over 6 GIDs (Leaf Spy's rule) between one trip's end and the next
// one's start; over 3% SOC when GIDs weren't read. False until 1 km is driven.
bool chargeEfficiency(float& metresPerKwh, float& metres);
