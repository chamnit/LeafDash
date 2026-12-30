// User settings, stored in flash (NVS). Set on the setup web page or the device menu.
// The values in config.h are only the first-boot defaults.
#pragma once
#include <Arduino.h>

// Cards (pages) the user can turn on or off. The main LEAF card is always on.
enum : uint16_t {
  CARD_TRIP = 1 << 0, CARD_BATTERY = 1 << 1, CARD_CELLS = 1 << 2, CARD_TIRES = 1 << 3,
  CARD_TRIPS = 1 << 4, CARD_TREND = 1 << 5, CARD_EFF = 1 << 6, CARD_LINK = 1 << 7,
};
static const uint16_t CARDS_ALL = 0x00FF;

struct Settings {
  String ssid;          // home Wi-Fi name ("" = not set up yet)
  String pass;          // home Wi-Fi password
  String hsSsid;        // phone hotspot name ("" = not used)
  String hsPass;        // phone hotspot password
  String dongleMac;     // "" = auto-find (the first dongle that works is then remembered)
  String dongleName;    // for display only
  uint8_t dongleType;   // its Bluetooth address type (0 public, 1 random): needed to connect without a scan
  String dongleSvc;     // its serial service UUID, learned on the first connection ("" = look it up)
  uint8_t dongleStyle = 0;   // how to connect to it (linkStyle in main.cpp), learned too
  float speedK;         // wheel-speed calibration learned from the odometer (metres per raw unit per ms), 0 = not yet
  float newPackAh;      // capacity of a new pack, for the SOH estimate
  bool tempF;           // show °F
  uint8_t distUnits;    // 0 = same as the car, 1 = km, 2 = mi (display and export only)
  uint8_t carUnits;     // car's odometer units, last seen on CAN 0x355: 1 = km, 2 = mi
  bool clock24;         // 24-hour clock on screen and web page (exports are always 24-hour)
  uint8_t dateFmt;      // 0 = M/D/Y, 1 = D/M/Y, 2 = Y-M-D (screen and web page)
  bool bigKwh;          // old setting, only used to seed slots[] once
  uint8_t slots[6];     // main screen: MetricId per area (big, under it, right rows 1-4)
  uint16_t cards;       // CARD_* bits: which pages are in the rotation
  bool chargeScreen;    // show the charging screen automatically while charging
  String name;          // device name = its Wi-Fi network name ("" = "LeafDash-XXXX")
  String apPass;        // password for its own Wi-Fi network ("" = open; setup mode is always open)
  String chart;         // battery health chart on the web page: "y,x,fit,color" ("" = Ah against odometer, no fit line, one color)
  String cols;          // trips table on the web page: visible column keys in order ("" = default)
  bool ownNet;          // run LeafDash's own Wi-Fi network while parked (off unless the user turns it on)
  uint8_t carGen;       // 0 = detect from the battery, else GEN_ZE0 / GEN_AZE0 / GEN_ZE1
  uint8_t odoUnits;     // car's odometer units if it can't be read (2018+): 0 = auto, 1 = km, 2 = mi
  uint8_t tireMap[4];   // tire rotation: for each wheel (FL, FR, RR, RL), which sensor the car reports for it
  uint8_t screenRot;    // color LCD only: 0 landscape, 1 portrait, 2 / 3 the same upside down
  uint8_t accent;       // color LCD only: color of the dividing line, 0 white, 1 blue, 2 indigo, 3 green, 4 amber, 5 red, 6 none
  uint8_t nightPct;     // color LCD only: brightness at night in %, 100 = no dimming
  uint16_t nightFrom, nightTo;   // night starts / ends, minutes after midnight, local time
  String tz;            // POSIX time zone, e.g. "EST5EDT,M3.2.0,M11.1.0"
};

static const uint8_t ACCENT_COLORS = 7;
extern Settings settings;

void settingsLoad();
void settingsApplyTimezone();   // after changing settings.tz

// Time zones offered on the device (MENU -> Time zone). The same list as the
// setup page (web/setup.html); keep the two in step.
struct TzChoice { const char* posix; const char* name; };
static const TzChoice TZ_CHOICES[] = {
  { "EST5EDT,M3.2.0,M11.1.0", "US Eastern" },   { "CST6CDT,M3.2.0,M11.1.0", "US Central" },
  { "MST7MDT,M3.2.0,M11.1.0", "US Mountain" },  { "MST7", "Arizona" },
  { "PST8PDT,M3.2.0,M11.1.0", "US Pacific" },   { "AKST9AKDT,M3.2.0,M11.1.0", "Alaska" },
  { "HST10", "Hawaii" },                         { "GMT0BST,M3.5.0/1,M10.5.0", "UK / Ireland" },
  { "CET-1CEST,M3.5.0,M10.5.0/3", "Central Europe" }, { "AEST-10AEDT,M10.1.0,M4.1.0/3", "Australia East" },
  { "JST-9", "Japan" },                          { "UTC0", "UTC" },
};
static const int TZ_COUNT = sizeof(TZ_CHOICES) / sizeof(TZ_CHOICES[0]);
// Index of the current time zone in TZ_CHOICES, -1 if it's not one of them.
inline int tzIndex(const String& tz) {
  for (int i = 0; i < TZ_COUNT; i++) if (tz == TZ_CHOICES[i].posix) return i;
  return -1;
}
void settingsSave();

// Tire positions. Wheels: 0 FL, 1 FR, 2 RR, 3 RL. 2011-2017 cars never
// relearn which sensor is on which wheel, so after a rotation the car keeps
// labelling each pressure with the tire's old position. The fix is to swap
// wheels until each pressure shows where it belongs (setup page or MENU).
void settingsSwapTires(uint8_t a, uint8_t b);   // swaps the two wheels' sensors, saves
void settingsResetTires();                       // back to the car's own positions, saves

// Ask for the setup portal on next boot, then restart.
void settingsRequestSetup();
// True once per boot if setup was requested (flag is cleared when read).
bool settingsTakeSetupRequest();
