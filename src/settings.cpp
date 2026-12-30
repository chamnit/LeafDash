#include "settings.h"
#include "config.h"
#include <Preferences.h>
#include <utility>
#include "metrics.h"

Settings settings;

static const char* NS = "leafdash";

void settingsLoad() {
  Preferences p;
  p.begin(NS, true);
  settings.ssid      = p.getString("ssid", "");
  settings.pass      = p.getString("pass", "");
  settings.hsSsid    = p.getString("hsid", "");
  settings.hsPass    = p.getString("hpass", "");
  settings.dongleMac = p.getString("mac", DONGLE_MAC);
  settings.dongleName = p.getString("mname", "");
  settings.dongleType = p.getUChar("mtype", 0);
  settings.dongleSvc = p.getString("msvc", "");
  settings.dongleStyle = p.getUChar("mstyle", 0);
  settings.newPackAh = p.getFloat("ah", NEW_PACK_AH);
  settings.speedK = p.getFloat("spdk", 0);
  settings.tempF     = p.getBool("tempF", TEMP_FAHRENHEIT);
  settings.bigKwh    = p.getBool("bigKwh", BIG_KWH);
  settings.distUnits = p.getUChar("distU", DIST_UNITS);
  settings.carUnits  = p.getUChar("carU", CAR_UNITS);
  settings.clock24   = p.getBool("clk24", CLOCK_24H);
  settings.dateFmt   = p.getUChar("datef", DATE_FORMAT);
  // Main screen areas. Default: SOC big, kWh under it, SOH / Hx / Temp / Tires
  // on the right (or kWh big if the old "big number" setting said so).
  const uint8_t def[6] = { (uint8_t)(settings.bigKwh ? M_KWH : M_SOC), (uint8_t)(settings.bigKwh ? M_SOC : M_KWH),
                           M_SOH, M_HX, M_TEMP, M_TIRES };
  if (p.getBytes("slots", settings.slots, 6) != 6) memcpy(settings.slots, def, 6);
  for (uint8_t& v : settings.slots) if (v >= M_COUNT) v = M_BLANK;
  settings.cards     = p.getUShort("cards", CARDS_ALL);
  settings.chargeScreen = p.getBool("chgScr", true);
  settings.tz        = p.getString("tz", TZ_DEFAULT);
  settings.name      = p.getString("name", "");
  settings.carGen    = p.getUChar("gen", 0);
  settings.odoUnits  = p.getUChar("odoU", 0);
  if (p.getBytes("tires", settings.tireMap, 4) != 4) for (uint8_t i = 0; i < 4; i++) settings.tireMap[i] = i;
  settings.apPass    = p.getString("appass", "");
  settings.ownNet    = p.getBool("ownNet", false);
  settings.cols      = p.getString("cols", "");
  settings.chart     = p.getString("chart", "");
  settings.screenRot = p.getUChar("rot", SCREEN_ROT);
  settings.accent    = p.getUChar("accent", 0);
  settings.nightPct  = p.getUChar("nightPct", 30);
  settings.nightFrom = p.getUShort("nightFrom", 19 * 60);
  settings.nightTo   = p.getUShort("nightTo", 7 * 60);
  p.end();
  if (settings.distUnits > 2) settings.distUnits = 0;
  if (settings.carUnits != 1 && settings.carUnits != 2) settings.carUnits = CAR_UNITS;
  if (settings.dateFmt > 2) settings.dateFmt = 0;
  if (settings.accent >= ACCENT_COLORS) settings.accent = 0;
  if (settings.nightPct < 5 || settings.nightPct > 100) settings.nightPct = 30;
  if (settings.nightFrom >= 1440) settings.nightFrom = 19 * 60;
  if (settings.nightTo >= 1440) settings.nightTo = 7 * 60;
  if (settings.screenRot > 3) settings.screenRot = SCREEN_ROT;
  if (settings.carGen > 3) settings.carGen = 0;
  if (settings.odoUnits > 2) settings.odoUnits = 0;
  { // tire map must be a permutation of 0..3
    uint8_t seen = 0;
    for (uint8_t v : settings.tireMap) if (v < 4) seen |= 1 << v;
    if (seen != 0x0F) for (uint8_t i = 0; i < 4; i++) settings.tireMap[i] = i;
  }
  if (settings.newPackAh < 10 || settings.newPackAh > 300) settings.newPackAh = NEW_PACK_AH;
  settingsApplyTimezone();
}

// Local time for the screen (trip dates). Stored times stay UTC.
void settingsApplyTimezone() {
  setenv("TZ", settings.tz.length() ? settings.tz.c_str() : "UTC0", 1);
  tzset();
}

void settingsSwapTires(uint8_t a, uint8_t b) {
  if (a > 3 || b > 3 || a == b) return;
  std::swap(settings.tireMap[a], settings.tireMap[b]);
  settingsSave();
}

void settingsResetTires() {
  for (uint8_t i = 0; i < 4; i++) settings.tireMap[i] = i;
  settingsSave();
}

void settingsSave() {
  Preferences p;
  p.begin(NS, false);
  p.putString("ssid", settings.ssid);
  p.putString("pass", settings.pass);
  p.putString("hsid", settings.hsSsid);
  p.putString("hpass", settings.hsPass);
  p.putString("mac", settings.dongleMac);
  p.putString("mname", settings.dongleName);
  p.putUChar("mtype", settings.dongleType);
  p.putString("msvc", settings.dongleSvc);
  p.putUChar("mstyle", settings.dongleStyle);
  p.putFloat("ah", settings.newPackAh);
  p.putFloat("spdk", settings.speedK);
  p.putBool("tempF", settings.tempF);
  p.putBool("bigKwh", settings.bigKwh);
  p.putUChar("distU", settings.distUnits);
  p.putUChar("carU", settings.carUnits);
  p.putBool("clk24", settings.clock24);
  p.putUChar("datef", settings.dateFmt);
  p.putBytes("slots", settings.slots, 6);
  p.putUShort("cards", settings.cards);
  p.putBool("chgScr", settings.chargeScreen);
  p.putString("tz", settings.tz);
  p.putString("name", settings.name);
  p.putUChar("gen", settings.carGen);
  p.putUChar("odoU", settings.odoUnits);
  p.putBytes("tires", settings.tireMap, 4);
  p.putString("appass", settings.apPass);
  p.putBool("ownNet", settings.ownNet);
  p.putString("cols", settings.cols);
  p.putString("chart", settings.chart);
  p.putUChar("rot", settings.screenRot);
  p.putUChar("accent", settings.accent);
  p.putUChar("nightPct", settings.nightPct);
  p.putUShort("nightFrom", settings.nightFrom);
  p.putUShort("nightTo", settings.nightTo);
  p.end();
}

void settingsRequestSetup() {
  Preferences p;
  p.begin(NS, false);
  p.putBool("setup", true);
  p.end();
  delay(100);
  ESP.restart();
}

bool settingsTakeSetupRequest() {
  Preferences p;
  p.begin(NS, false);
  bool want = p.getBool("setup", false);
  if (want) p.putBool("setup", false);
  p.end();
  return want;
}
