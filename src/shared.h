// State shared between the BLE/decoder core (main.cpp) and the display UI.
#pragma once
#include <Arduino.h>
#include <algorithm>
#include "config.h"
#include "settings.h"

struct LeafData {
  // Group 0x01
  bool g1 = false; uint32_t g1At = 0;
  float socPct = 0, hxPct = 0, ah = 0, sohPct = 0, currentA = 0, v12 = 0;
  float current2A = 0;             // the reply's second current value (p[8..11]); compared with the first, see trip.cpp
  uint8_t g1Len = 0;               // ISO-TP length seen, for the info page
  // Group 0x02
  bool g2 = false; uint32_t g2At = 0;
  uint16_t cellMin = 0, cellMax = 0; float packV = 0;
  uint16_t cells[96] = {};         // mV, 0 = no reading
  // Group 0x04
  bool g4 = false; uint32_t g4At = 0;
  int8_t tMin = 0, tMax = 0;
  // Tire pressures from the car's TPMS broadcast (0x385): FL, FR, RR, RL.
  // 0 = no reading from that sensor yet. Sensors report only now and then.
  bool tpms = false; uint32_t tpmsAt = 0;
  float psi[4] = { 0, 0, 0, 0 };
  // GIDs from the car's 0x5B3 broadcast (energy left, ~80 Wh each)
  uint16_t gids = 0; uint32_t gidsAt = 0;
  // Lifetime charge counters from the VCM (0xFFFF = not read yet)
  uint16_t qcCount = 0xFFFF, l1l2Count = 0xFFFF;
  // Car generation, from the length of the LBC's group-1 reply (or the setting)
  uint8_t gen = 0;                 // GEN_* below, 0 = not known yet
  // Group 0x61 (health block): the LBC's own SOH (what Leaf Spy shows), all models
  float sohLbc = 0; uint32_t sohLbcAt = 0;
  // From the VCM: climate (A/C system) and other accessory power, W
  float climateW = 0, auxW = 0; uint32_t accAt = 0;
  // Outside temperature from the VCM, deg C
  float outsideC = 0; uint32_t outsideAt = 0;
};


enum LinkState : uint8_t { LINK_SCAN, LINK_CONNECT, LINK_INIT, LINK_RUN };

extern LeafData leaf;

enum : uint8_t { GEN_UNKNOWN = 0, GEN_ZE0 = 1, GEN_AZE0 = 2, GEN_ZE1 = 3 };
inline const char* genName(uint8_t g) {
  return g == GEN_ZE0 ? "2011-2012 (ZE0)" : g == GEN_AZE0 ? "2013-2017 (AZE0)" : g == GEN_ZE1 ? "2018-2025 (ZE1)" : "not known yet";
}
// Generation in use: the setting if forced, else what the battery reported.
inline uint8_t carGen() { return settings.carGen ? settings.carGen : leaf.gen; }
// 2018+ cars have a gateway that passes only diagnostic requests and replies to
// the OBD port, so the car's own broadcasts (gear, odometer, tires, GIDs) can't
// be heard there; those are asked for instead.
inline bool broadcastsReachable() { return carGen() != GEN_ZE1; }

// Diagnostics shown on the web page (Diagnostics box): the last raw replies
// for the readings that depend on less-certain sources, so they can be
// checked without a serial cable.
struct Diag { String tpms, gear, odo, speed; };
extern Diag diag;
extern LinkState linkState;
extern uint8_t failsInRow;     // LBC requests in a row with no usable reply
extern uint32_t lastReplyAt;
extern String dongleName;
extern String dongleAddr;
extern String lastError;

// Energy left in the pack, kWh. From GIDs when we have them (like Leaf Spy),
// otherwise estimated from SOC x capacity x nominal pack voltage.
inline bool packKwh(float& kwh) {
  if (leaf.gids && millis() - leaf.gidsAt < 60000) { kwh = leaf.gids * WH_PER_GID / 1000.0f; return true; }
  if (leaf.g1 && millis() - leaf.g1At < STALE_MS && leaf.ah > 0) {
    const float nominalV = carGen() == GEN_ZE1 ? 350.4f : PACK_NOMINAL_V;   // Battery-Emulator
    kwh = leaf.socPct / 100.0f * leaf.ah * nominalV / 1000.0f;
    return true;
  }
  return false;
}

// Battery current with the learned correction (trip.cpp learns it from the
// battery's own SOC drop: the raw reading ran ~25-30% high on the owner's
// car). Use this for power and energy; leaf.currentA stays the raw reading.
inline float currentCal() { return leaf.currentA * (settings.curK > 0 ? settings.curK : 1.0f); }
inline float powerCalKw() { return leaf.packV * currentCal() / 1000.0f; }

// Lowest / highest tire pressure we have, false if none.
inline bool tireRange(float& lo, float& hi) {
  lo = 999; hi = 0;
  for (float p : leaf.psi) if (p > 0) { lo = std::min(lo, p); hi = std::max(hi, p); }
  return hi > 0;
}

// Bluetooth devices seen in the last scan (for the dongle picker and web page).
struct SeenDevice { String name; String addr; int rssi; bool obd; };
static const int MAX_SEEN = 10;
extern SeenDevice seenDevices[MAX_SEEN];
extern uint8_t seenCount;
extern uint32_t scanCount;          // scans since power-on

// Dongle picker (on-screen or web): while active, scan but don't connect.
extern bool pickerActive;
void chooseDongle(const String& addr, const String& name);   // "" = automatic

// Implemented by the UI file for the selected board.
void uiBegin();
void uiService();   // call often: reads buttons, redraws when due

// ---- Small helpers used by both UIs ----
inline bool fresh(bool valid, uint32_t at) { return valid && (millis() - at) < STALE_MS; }

inline String val(bool ok, const String& s) { return ok ? s : String("--"); }

inline String fmtTemp(int8_t c) {
  if (settings.tempF) return String((int)lroundf(c * 9.0f / 5.0f + 32.0f));
  return String((int)c);
}

inline const char* tempUnit() { return settings.tempF ? "F" : "C"; }

inline const char* linkText() {
  switch (linkState) {
    case LINK_SCAN:    return "scan";
    case LINK_CONNECT: return "conn";
    case LINK_INIT:    return "init";
    case LINK_RUN:     return failsInRow >= 3 ? "car off?" : "live";
  }
  return "";
}
