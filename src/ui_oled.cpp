// LeafDash UI for an ESP32 dev board + 128x64 I2C OLED (SSD1306/SSD1315/SH1106).
#include "shared.h"
#if !BOARD_CROWPANEL_213
#include <U8g2lib.h>
#include <Wire.h>
#include "trip.h"
#include "net.h"
#include "units.h"
#include "storage.h"
#include "clock.h"
#include "metrics.h"

// =====================================================================
// Display
// =====================================================================
#if OLED_SH1106
U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
#else
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
#endif

enum Page : uint8_t { PAGE_MAIN, PAGE_TRIP, PAGE_HEALTH, PAGE_CELLS, PAGE_INFO, PAGE_COUNT };
static uint8_t page = PAGE_MAIN;

// =====================================================================
// UI
// =====================================================================


// Heartbeat dots, same idea as the e-paper UI: the filled dot steps along
// with each fresh reading; "no data" if readings stop.
static void header(const char* title) {
  static uint8_t beat = 0;
  static uint32_t beatG1At = 0;
  oled.setFont(u8g2_font_6x10_tr);
  oled.drawStr(0, 8, title);
  bool live = leaf.g1 && millis() - leaf.g1At < 5000 && linkState == LINK_RUN;
  if (live) {
    if (leaf.g1At != beatG1At) { beatG1At = leaf.g1At; beat = (beat + 1) & 3; }
    for (int k = 0; k < 4; k++) {
      int x = 128 - 4 - 7 * (3 - k);
      if (k == beat) oled.drawDisc(x, 4, 2); else oled.drawCircle(x, 4, 2);
    }
    // Live power next to the heartbeat
    if (fresh(leaf.g2, leaf.g2At) && leaf.packV > 0) {
      String kw = String((int)lroundf(leaf.packV * leaf.currentA / 1000.0f)) + "kW";
      oled.drawStr(128 - 30 - oled.getStrWidth(kw.c_str()), 8, kw.c_str());
    }
  } else {
    const char* s = linkState == LINK_RUN ? "no data" : linkText();
    oled.drawStr(128 - oled.getStrWidth(s), 8, s);
  }
  oled.drawHLine(0, 10, 128);
}

static void row(int y, const char* label, const String& value) {
  oled.drawStr(0, y, label);
  oled.drawStr(128 - oled.getStrWidth(value.c_str()), y, value.c_str());
}


static void drawMain() {
  header("LEAF");
  const bool g1 = fresh(leaf.g1, leaf.g1At);
  const bool g2 = fresh(leaf.g2, leaf.g2At);
  const bool g4 = fresh(leaf.g4, leaf.g4At);
  float kwh = 0;
  const bool haveKwh = packKwh(kwh);
  (void)haveKwh;
  String big, bigUnit, bigSuffix;
  metricValue(settings.slots[SLOT_BIG], big, bigUnit, bigSuffix);
  const char* unit = bigUnit.length() ? bigUnit.c_str() : metricShort(settings.slots[SLOT_BIG]);

  oled.setFont(u8g2_font_logisoso28_tn);
  int w = oled.getStrWidth(big.c_str());
  oled.drawStr((118 - w) / 2, 46, big.c_str());
  oled.setFont(u8g2_font_6x10_tr);
  oled.drawStr((118 - w) / 2 + w + 2, 46, unit);

  float lo = 0, hi = 0;
  String tires = tireRange(lo, hi) ? String((int)lroundf(lo)) + "-" + String((int)lroundf(hi)) + "psi" : String("--psi");
  String t   = val(g4, fmtTemp(leaf.tMax) + tempUnit());
  String soh = String("SOH") + val(g1, String(leaf.sohPct, 2));      // two decimals, as everywhere; no "%" so it fits next to the temperature
  (void)g2;
  oled.drawStr(0, 63, tires.c_str());
  oled.drawStr((128 - oled.getStrWidth(t.c_str())) / 2, 63, t.c_str());
  oled.drawStr(128 - oled.getStrWidth(soh.c_str()), 63, soh.c_str());
}

static void drawHealth() {
  header("HEALTH");
  const bool g1 = fresh(leaf.g1, leaf.g1At);
  row(24, "SOH",       val(g1, String(leaf.sohPct, 2) + " %"));      // the battery's own SOH once read (group 0x61), else Ah / new Ah
  row(37, "Hx",        val(g1, String(leaf.hxPct, 2) + " %"));
  row(50, "Capacity",  val(g1, String(leaf.ah, 2) + " Ah"));
  row(63, "12V batt",  val(g1 && leaf.v12 > 0, String(leaf.v12, 2) + " V"));
}

static void drawCells() {
  header("CELLS");
  const bool g2 = fresh(leaf.g2, leaf.g2At);
  const bool g4 = fresh(leaf.g4, leaf.g4At);
  row(24, "Min/Max", val(g2, String(leaf.cellMin) + "/" + String(leaf.cellMax) + "mV"));
  row(37, "Spread",  val(g2, String(leaf.cellMax - leaf.cellMin) + " mV"));
  row(50, "Pack",    val(g2, String(leaf.packV, 1) + " V"));
  row(63, "Temp",    val(g4, fmtTemp(leaf.tMin) + "-" + fmtTemp(leaf.tMax) + " " + tempUnit()));
}

static void drawTrip() {
  const bool live = tripLive.active;
  header(live ? "TRIP" : "LAST TRIP");
  bool distOk; float dist, kwh, soc; uint32_t mins;
  if (live) {
    distOk = tripLive.distanceKnown; dist = metresTo(tripLive.distanceM);
    kwh = (tripLive.whUsed - tripLive.whIn) / 1000.0f; soc = tripLive.socStart - leaf.socPct;
    mins = (millis() - tripLive.startMs) / 60000;
  } else {
    TripRec r;
    uint32_t n = storageTripCount();
    if (!n || !storageReadTrip(n - 1, r)) { oled.drawStr(0, 30, "No trips yet"); return; }
    uint32_t m;
    distOk = tripMetres(r, m);
    dist = metresTo(m);
    kwh = ((float)r.whUsed - (float)r.whIn) / 1000.0f; soc = (r.socStart - (int)r.socEnd) / 100.0f;
    mins = r.durationS / 60;
  }
  const char* u = distName();
  row(24, "Distance", val(distOk, fmtDist(dist) + " " + u));
  row(37, "Energy",   String(kwh, 1) + " kWh");
  row(50, "Eff",      val(distOk && kwh > 0.05f, String(dist / kwh, 1) + " " + u + "/kWh"));
  row(63, "SOC/time", String(soc, 1) + "% " + String(mins) + "m");
}

static void drawSetup() {
  oled.setFont(u8g2_font_6x10_tr);
  oled.drawStr(0, 9, "LeafDash setup");
  oled.drawHLine(0, 11, 128);
  oled.drawStr(0, 24, "Join Wi-Fi:");
  oled.drawStr(0, 36, netStatus.apName.c_str());
  oled.drawStr(0, 50, "then open");
  oled.drawStr(0, 62, "http://192.168.4.1");
}

static void drawInfo() {
  header("LINK");
  row(24, "Dongle", dongleName.substring(0, 12));
  row(37, "Wi-Fi", netShortText().substring(0, 15));
  String now = "not set";
  if (clockValid()) { time_t t = clockNow(); struct tm lt; localtime_r(&t, &lt); now = fmtShortDate(lt) + " " + fmtClock(lt); }
  row(50, "Clock", now);
  if (lastError.length()) {
    oled.drawStr(0, 63, lastError.substring(0, 21).c_str());
  } else {
    String age = lastReplyAt ? String((millis() - lastReplyAt) / 1000) + "s ago" : String("never");
    row(63, "Reply", age);
  }
}

// Same rules as the e-paper UI: data only while a trip runs and not parked,
// "Trip saved" after Park, a status screen at power-on.
enum Mode : uint8_t { MODE_DATA, MODE_SAVED, MODE_STATUS, MODE_SETUP };
static uint32_t wakeUntil = 0;

static Mode currentMode() {
  static bool tripSeen = false;
  if (netSetupMode()) return MODE_SETUP;
  if (wakeUntil && (int32_t)(wakeUntil - millis()) > 0) return MODE_DATA;
  if (tripLive.active) { tripSeen = true; return tripLive.savedInPark ? MODE_SAVED : MODE_DATA; }
  if (tripSeen) return MODE_SAVED;
  bool carOn = linkState == LINK_RUN && failsInRow < 3 && fresh(leaf.g1, leaf.g1At);
  return carOn ? MODE_DATA : MODE_STATUS;
}

static void drawStatus() {
  oled.setFont(u8g2_font_helvB14_tr);
  oled.drawStr((128 - oled.getStrWidth("LeafDash")) / 2, 24, "LeafDash");
  // Progress dots: connecting = 1, setting up = 2, loading data = 3.
  const int filled = linkState == LINK_SCAN ? 0 : linkState == LINK_CONNECT ? 1 : linkState == LINK_INIT ? 2 : 3;
  for (int k = 0; k < 3; k++) {
    int x = 64 - 12 + 12 * k;
    if (k < filled) oled.drawDisc(x, 38, 3); else oled.drawCircle(x, 38, 3);
  }
  String msg;
  switch (linkState) {
    case LINK_SCAN:
      msg = lastError.indexOf("found") >= 0 ? String((scanCount & 1) ? "Dongle not found" : "Phone app using it?")
                                            : String("Searching dongle...");
      break;
    case LINK_CONNECT: msg = "Connecting..."; break;
    case LINK_INIT:    msg = "Setting up dongle..."; break;
    case LINK_RUN:     msg = "Loading data..."; break;
  }
  oled.setFont(u8g2_font_6x10_tr);
  oled.drawStr((128 - oled.getStrWidth(msg.c_str())) / 2, 58, msg.c_str());
}

static void drawScreen() {
  Mode mode = currentMode();
  oled.clearBuffer();
  if (mode == MODE_SETUP) { drawSetup(); oled.sendBuffer(); return; }
  if (mode == MODE_STATUS) { drawStatus(); oled.sendBuffer(); return; }
  if (mode == MODE_SAVED) {
    oled.setFont(u8g2_font_logisoso16_tr);
    oled.drawStr(4, 30, "Trip saved");
    oled.setFont(u8g2_font_6x10_tr);
    oled.drawStr(4, 52, "Safe to switch off");
    oled.sendBuffer();
    return;
  }
  switch (page) {
    case PAGE_MAIN:   drawMain();   break;
    case PAGE_TRIP:   drawTrip();   break;
    case PAGE_HEALTH: drawHealth(); break;
    case PAGE_CELLS:  drawCells();  break;
    case PAGE_INFO:   drawInfo();   break;
  }
  oled.sendBuffer();
}

// Called from main loop and from inside blocking waits.
void uiService() {
  static bool lastLevel = HIGH;
  static uint32_t lastEdge = 0, lastDraw = 0;
  bool level = digitalRead(BUTTON_PIN);
  bool redraw = false;
  if (level != lastLevel && millis() - lastEdge > 40) {
    lastEdge = millis();
    lastLevel = level;
    if (level == LOW) {
      bool showing = currentMode() == MODE_DATA;
      wakeUntil = millis() + 30000;              // a press shows the pages for 30 s
      if (showing) {
        // Skip pages turned off in settings (main page always on).
        static const uint16_t card[PAGE_COUNT] = { 0, CARD_TRIP, CARD_BATTERY, CARD_CELLS, CARD_LINK };
        for (int k = 0; k < PAGE_COUNT; k++) {
          page = (page + 1) % PAGE_COUNT;
          if (page == PAGE_MAIN || (settings.cards & card[page])) break;
        }
      }
      redraw = true;
    }
  }
  // Hold the button 5 s: restart as the setup network.
  if (lastLevel == LOW && millis() - lastEdge > 5000 && !netSetupMode()) {
    oled.clearBuffer(); oled.drawStr(0, 30, "Starting setup..."); oled.sendBuffer();
    settingsRequestSetup();
  }
  if (redraw || millis() - lastDraw > 250) { lastDraw = millis(); drawScreen(); }
}


void uiBegin() {
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  Wire.begin(OLED_SDA, OLED_SCL);
  oled.begin();
  drawScreen();
}
#endif  // !BOARD_CROWPANEL_213
