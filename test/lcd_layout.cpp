// Layout test for the color LCD UI (Waveshare C6), landscape and portrait:
// draws every page with typical and worst-case values, checks that nothing
// overlaps, runs off the screen or gets cut off, and checks which side a tap lands on.
// Writes lcd_*.ppm pictures. Build and run: make -C test ui-lcd
#define BOARD_WAVESHARE_C6_147 1
#define UI_TEST 1
#include "Arduino.h"
#include "ui_lcd.cpp"
#include <set>
std::vector<Box> g_boxes;
Settings settings; TripLive tripLive; ChargeLive chargeLive; NetStatus netStatus;
LeafData leaf; LinkState linkState = LINK_RUN; uint8_t failsInRow = 0; uint32_t lastReplyAt = 0, scanCount = 0;
String dongleName = "OBDII", lastError;
static bool SETUP = false, HAVE_TRIP = true;
bool netSetupMode() { return SETUP; }
String netShortText() { return "hotspot 172.20.10.13"; }
static int SETUPS = 0, SAVES = 0, SPLITS = 0, ENDS = 0, RETRIES = 0;
void settingsRequestSetup() { SETUPS++; }
void settingsSave() { SAVES++; }
void settingsApplyTimezone() {}
void tripEnd(const char*) { ENDS++; tripLive.active = false; }
void tripNew() { SPLITS++; }
void netRetry() { RETRIES++; }
bool netJoining() { return false; }
SeenDevice seenDevices[MAX_SEEN]; uint8_t seenCount = 0; bool pickerActive = false;
static String CHOSEN = "none";
void chooseDongle(const String& a, const String&) { CHOSEN = a; pickerActive = false; }
uint32_t storageTotalKB() { return 5000; }
static uint32_t USED_KB = 4999;
uint32_t storageUsedKB() { return USED_KB; }
static bool CLOCK_SET = true;
static uint32_t NOW = 1764340000;           // 9:26 am in New York
bool clockValid() { return CLOCK_SET; }
uint32_t clockNow() { return NOW; }
uint32_t storageTripCount() { return HAVE_TRIP ? 1234 : 0; }
bool storageReadTrip(uint32_t, TripRec& r) {
  memset(&r, 0, sizeof r); r.odoStartM = 100000000; r.odoEndM = r.odoStartM + 160770; r.whUsed = 48900; r.whIn = 2300;
  r.socStart = 10000; r.socEnd = 450; r.durationS = 11 * 3600 + 59 * 60; return true; }
uint32_t storageReadRange(uint32_t, TripRec*, uint32_t) { return 0; }
bool tripDrivingKwh(float& k) { k = 9.9f; return true; }
bool tripGidKwh(float& k) { k = 11.2f; return true; }
bool socCurveKwhLeft(float s, float& k) { k = s * 0.24f; return true; }

static uint16_t picture[320 * 172];
void testStrip(const uint16_t* px, int top, int rows, int w) { memcpy(picture + top * w, px, rows * w * 2); }

static int problems = 0;
static std::set<std::string> seen;
static void problem(const std::string& s) { if (seen.insert(s).second) { printf("%s\n", s.c_str()); problems++; } }

// A long dongle name may lose its end; nothing else may.
static void check(const std::string& what, Mode m) {
  const std::string name = std::string(landscape() ? "landscape " : "portrait ") + what;
  g_boxes.clear(); g_cutText.clear(); render(m);
  if (!g_cutText.empty() && g_cutText.rfind("OBDII-VEE", 0) != 0) problem(name + " CUT OFF '" + g_cutText + "'");
  // The glass has rounded corners (radius about 25 pixels, measured in Waveshare's
  // drawing): nothing may be drawn in the cut-off part. 26 leaves a little room.
  {
    const int R = 26; int lost = 0, lx = 0, ly = 0;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
      const float dx = R - (std::min(x, W - 1 - x) + 0.5f), dy = R - (std::min(y, H - 1 - y) + 0.5f);
      if (dx > 0 && dy > 0 && dx * dx + dy * dy > R * R && picture[y * W + x]) { if (!lost++) { lx = x; ly = y; } }
    }
    if (lost) problem(name + " CORNER cuts off " + std::to_string(lost) + " pixels near " + std::to_string(lx) + "," + std::to_string(ly));
  }
  // Text may sit fully inside a "... box]" (tile, ring), not across its edge.
  auto holds = [](const Box& o, const Box& b) { return o.s.size() > 4 && o.s.compare(o.s.size() - 4, 4, "box]") == 0 &&
    b.x >= o.x && b.y >= o.y && b.x + b.w <= o.x + o.w && b.y + b.h <= o.y + o.h; };
  for (size_t i = 0; i < g_boxes.size(); i++) {
    const Box& a = g_boxes[i];
    if (a.x < 0 || a.y < 0 || a.x + a.w > W || a.y + a.h > H) problem(name + " OFF-SCREEN '" + a.s + "'");
    for (size_t j = i + 1; j < g_boxes.size(); j++) {
      const Box& b = g_boxes[j];
      if (holds(a, b) || holds(b, a)) continue;
      if (a.s == "[ring box]" || b.s == "[ring box]") {      // round, and open at the bottom
        const Box &o = a.s == "[ring box]" ? a : b, &t = a.s == "[ring box]" ? b : a;
        const int r = o.w / 2, cx = o.x + r, cy = o.y + r;
        const int dx = std::max(0, std::max(t.x - cx, cx - (t.x + t.w))), dy = std::max(0, std::max(t.y - cy, cy - (t.y + t.h)));
        if (dx * dx + dy * dy > r * r || dy > r * 7 / 10 && t.y > cy) continue;
      }
      if (a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h) problem(name + " OVERLAP '" + a.s + "' x '" + b.s + "'");
    }
  }
}
static void snap(const std::string& name) {
  FILE* o = fopen(("lcd_" + name + (landscape() ? "_landscape" : "_portrait") + ".ppm").c_str(), "wb");
  fprintf(o, "P6\n%d %d\n255\n", W, H);
  for (int i = 0; i < W * H; i++) {
    const uint16_t c = picture[i];
    const uint8_t p[3] = { (uint8_t)((c >> 11) * 255 / 31), (uint8_t)((c >> 5 & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31) };
    fwrite(p, 1, 3, o);
  }
  fclose(o);
}
static void setLive(float kw, bool worst) {
  leaf.g1 = leaf.g2 = leaf.g4 = true; leaf.g1At = leaf.g2At = leaf.g4At = leaf.gidsAt = leaf.tpmsAt = leaf.outsideAt = leaf.accAt = millis();
  linkState = LINK_RUN; leaf.packV = worst ? 398.6 : 378.2; leaf.currentA = kw * 1000 / leaf.packV; leaf.tpms = true;
  leaf.socPct = worst ? 100 : 72.4; leaf.sohPct = worst ? 100 : 93.4; leaf.hxPct = worst ? 105.27 : 95.1; leaf.ah = worst ? 115.33 : 73.6;
  leaf.v12 = 14.42; leaf.tMin = worst ? -12 : 13; leaf.tMax = worst ? 41 : 15; leaf.cellMin = 3905; leaf.cellMax = worst ? 4188 : 3930;
  for (int i = 0; i < 96; i++) leaf.cells[i] = leaf.cellMin + (leaf.cellMax - leaf.cellMin) * (50 + (int)(50 * sin(i / 5.0))) / 100;
  leaf.cells[36] = leaf.cellMin; leaf.gids = worst ? 388 : 224;
  for (int i = 0; i < 4; i++) leaf.psi[i] = worst ? 29.75f + 5 * i : 36.25f + 0.5f * i;
}
static void touchAt(int x, int y, bool hold = false) {        // where a tap at screen x, y arrives from the touch chip
  int rx = 0, ry = 0;
  switch (panelRotation()) {
    case 0: rx = 171 - x; ry = y; break;
    case 1: rx = y; ry = x; break;
    case 2: rx = x; ry = 319 - y; break;
    case 3: rx = 171 - y; ry = 319 - x; break;
  }
  const uint8_t d[6] = { 0, 1, (uint8_t)(rx >> 8), (uint8_t)rx, (uint8_t)(ry >> 8), (uint8_t)ry };
  memcpy(g_touch, d, 6);
  lcd::touchEvent = true;
  for (const uint32_t t0 = millis(); millis() - t0 < (hold ? 1100 : 150);) uiService();
  memset(g_touch, 0, 6);
  for (int i = 0; i < 300; i++) uiService();
}

// The settings menu: every list and page fits, and taps do what they say.
static void expect(bool ok, const char* what) { if (!ok) problem(std::string("menu: ") + what + ", direction " + std::to_string(settings.screenRot)); }
static void tapRow(int item) {             // turns pages of rows until the item is showing, then taps it
  for (int k = 0; k < 20 && (item < menuFirst || item >= menuFirst + menuRows()); k++) touchAt(W - 15, 15);
  touchAt(W / 2, MENU_HEAD + (item - menuFirst) * menuRowH() + menuRowH() / 2);
}
static void allRows(const std::string& what) {
  for (menuFirst = 0; menuFirst < std::max(1, menuCount()); menuFirst += menuRows()) {
    check(what, MODE_MENU);
    if (settings.screenRot < 2 && !menuFirst) snap("menu_" + what);
  }
  menuFirst = 0;
}
static void testMenu() {
  const Settings before = settings;
  seenCount = 3;
  seenDevices[0] = { "OBDII", "aa:01", -52, true }; seenDevices[1] = { "Very Long Speaker Name 12", "aa:02", -70, false }; seenDevices[2] = { "VEEPEAK", "aa:03", -60, true };
  settings.dongleName = "OBDII-VEEPEAK-12"; settings.dongleMac = "aa:01"; settings.tz = TZ_CHOICES[8].posix;
  tripLive.active = true; tripLive.moving = false; page = PAGE_MAIN; wakeUntil = 0; setLive(10, false);
  menuOpen(MENU_MAIN); allRows("main_menu");
  for (const char* n : { "No trip running", "Park first", "Not during a trip", "Connected", "Connecting..." }) { note(n); check("note", MODE_MENU); }
  menuOpen(MENU_PAGES); allRows("screens"); menuOpen(MENU_SHOW);
  for (int a = ACCENT_COLORS - 1; a >= 0; a--) { settings.accent = a; allRows("display"); }
  settings.accent = 0; menuOpen(MENU_UNITS);
  for (int k = 0; k < TZ_COUNT; k++) { settings.tz = TZ_CHOICES[k].posix; allRows("units"); }
  menuOpen(MENU_SLOTS);
  for (int m = 0; m < M_COUNT; m++) { memset(settings.slots, m, 6); allRows("areas"); }
  memcpy(settings.slots, before.slots, 6); allRows("areas");
  for (pickSlot = 0; pickSlot < SLOT_COUNT; pickSlot++) { openPick(PICK_SLOT); allRows("pick"); }
  for (PickWhat w : { PICK_TZ, PICK_ACCENT, PICK_NIGHT, PICK_FROM, PICK_TO }) { openPick(w); allRows("pick" + std::to_string(w)); }
  menuOpen(MENU_DONGLE); allRows("dongle"); seenCount = 0; allRows("dongle_none"); seenCount = 3;
  menuOpen(MENU_SPLIT); allRows("split"); menuOpen(MENU_SETUP); allRows("setup_network"); menuOpen(MENU_ABOUT); allRows("about");
  menuClose(); settings.tz = TZ_CHOICES[0].posix;

  // By touch
  touchAt(W / 2, H / 2, true); expect(menu == MENU_MAIN && page == PAGE_MAIN, "a hold opens it");
  tapRow(ITEM_UNITS); expect(menu == MENU_UNITS, "Units opens");
  const bool f = settings.tempF; const int saves = SAVES;
  tapRow(0); expect(settings.tempF != f && SAVES == saves + 1, "Temperature changes and is saved");
  tapRow(4); expect(menu == MENU_PICK, "Time zone opens a list");
  tapRow(4); expect(settings.tz == TZ_CHOICES[4].posix && menu == MENU_UNITS, "Time zone picked");
  touchAt(12, 15); expect(menu == MENU_MAIN, "back");
  tapRow(ITEM_SLOTS); tapRow(5); tapRow(3); expect(settings.slots[5] == METRIC_ORDER[3] && menu == MENU_SLOTS, "main screen area picked");
  touchAt(12, 15); tapRow(ITEM_PAGES); tapRow(1); expect(!(settings.cards & CARD_BATTERY), "Battery page off");
  tapRow(1); expect(settings.cards & CARD_BATTERY, "Battery page on again"); touchAt(12, 15);
  tapRow(ITEM_SHOW);
  for (int k = 0; k < 4; k++) { const int r = settings.screenRot; tapRow(0); expect(settings.screenRot == ((r + 1) & 3) && landscape() == !(settings.screenRot & 1), "Direction turns the screen"); }
  tapRow(3); tapRow(2); expect(settings.nightFrom == 18 * 60, "night starts at 6 pm"); touchAt(12, 15);
  tapRow(ITEM_DONGLE); expect(menu == MENU_MAIN && !pickerActive, "no dongle search during a trip");
  tripLive.moving = true; tapRow(ITEM_SETUP); tapRow(ITEM_SPLIT); expect(menu == MENU_MAIN, "no setup or split while driving"); tripLive.moving = false;
  tapRow(ITEM_SPLIT); expect(menu == MENU_SPLIT, "Split asks first"); touchAt(20, H - 20); expect(menu == MENU_MAIN && !SPLITS, "Split cancelled");
  tapRow(ITEM_SPLIT); touchAt(W - 20, H - 20); expect(menu == MENU_NONE && SPLITS == 1, "Split done"); SPLITS = 0;
  touchAt(W / 2, H / 2, true); tapRow(ITEM_SETUP); touchAt(W - 20, H - 20); expect(SETUPS == 1 && ENDS == 1, "Setup network saves the trip and starts"); SETUPS = ENDS = 0;
  menuClose(); tripLive.active = false;
  touchAt(W / 2, H / 2, true); tapRow(ITEM_DONGLE); expect(menu == MENU_DONGLE && pickerActive, "dongle search");
  tapRow(3); expect(CHOSEN == "aa:03" && menu == MENU_MAIN && !pickerActive, "dongle picked");
  tapRow(ITEM_DONGLE); for (const uint32_t t0 = millis(); millis() - t0 < MENU_MS + 2000;) uiService();
  expect(menu == MENU_NONE && !pickerActive, "closes by itself, and stops the dongle search");
  settings = before; seenCount = 0; wakeUntil = 0;
}

// The README's pictures (make -C test snapshots-lcd): same readings as the
// e-paper ones (ui_snapshots.cpp), so the two displays can be compared.
static void readme() {
  settings.tz = "EST5EDT"; settings.dongleName = dongleName = "VEEPEAK"; settings.dongleMac = "aa:03"; settings.name = "LeafDash";
  const uint8_t slots[6] = { M_KWH, M_SOC, M_SOH, M_HX, M_TEMP, M_TIRES };
  memcpy(settings.slots, slots, 6);
  USED_KB = 120;
  for (int rot = 0; rot < 2; rot++) {
    settings.screenRot = rot; uiBegin();
    auto reading = [](float kw) {
      setLive(kw, false); lastReplyAt = millis(); netStatus.staOn = true;
      for (int i = 0; i < 96; i++) leaf.cells[i] = 3918 + (int)(8 * sin(i / 5.0)) - (i == 36 ? 18 : 0);
    };
    tripLive = TripLive(); chargeLive = ChargeLive();
    tripLive.active = tripLive.moving = tripLive.distanceKnown = tripLive.accKnown = true;
    tripLive.distanceM = 12.4f * 1609.344f; tripLive.whUsed = 3900; tripLive.whIn = 650; tripLive.socStart = 84.1f;
    tripLive.startMs = millis() - 24 * 60000;
    const char* names[PAGE_COUNT] = { "main", "trip", "battery", "cells", "link" };
    for (int p = 0; p < PAGE_COUNT; p++) { reading(18.2f); page = p; check(names[p], MODE_DATA); snap(std::string("readme_") + names[p]); }
    reading(0.4f); check("saved", MODE_SAVED); snap("readme_saved");
    chargeLive.active = true; chargeLive.kw = 6.4f; chargeLive.whAdded = 8200; reading(-6.4f); check("charging", MODE_CHARGE); snap("readme_charging");
    menuOpen(MENU_MAIN); check("menu", MODE_MENU); snap("readme_menu"); menuClose();
  }
}

int main(int argc, char** argv) {
  settings.nightPct = 30; settings.nightFrom = 19 * 60; settings.nightTo = 7 * 60;
  settings.tempF = true; settings.cards = CARDS_ALL; settings.carUnits = ODO_MI; settings.newPackAh = 79; settings.chargeScreen = true;
  setenv("TZ", "EST5EDT", 1); tzset();
  if (argc > 1 && !strcmp(argv[1], "readme")) { readme(); printf("%d problems\n", problems); return problems ? 1 : 0; }
  const uint8_t def[6] = { M_SOC, M_KWH, M_SOH, M_HX, M_TEMP, M_TIRES };
  const char* pages[PAGE_COUNT] = { "main", "trip", "battery", "cells", "link" };
  for (int rot = 0; rot < 4; rot++) {
    settings.screenRot = rot; memcpy(settings.slots, def, 6); page = PAGE_MAIN; wakeUntil = 0; SETUP = false;
    chargeLive = ChargeLive(); tripLive = TripLive();
    uiBegin();
    tripLive.active = tripLive.moving = tripLive.distanceKnown = tripLive.accKnown = true; tripLive.startMs = 0;
    for (int worst = 0; worst < 2; worst++) {
      settings.name = worst ? "My Very Long Leaf Name12" : "LeafDash";
      dongleName = worst ? "OBDII-VEEPEAK-12-LONG" : "OBDII"; lastError = "";
      tripLive.distanceM = worst ? 188.4f * 1609.3f : 12.4f * 1609.3f; tripLive.whUsed = worst ? 48500 : 3900; tripLive.whIn = 650; tripLive.socStart = worst ? 100 : 84.1f;
      const std::string w = worst ? " (worst)" : "";
      for (float kw : { 18.2f, -45.0f, 120.0f }) for (int p = 0; p < PAGE_COUNT; p++) {
        setLive(kw, worst); page = p; check(pages[p] + w, MODE_DATA);
        if (!worst && kw == 18.2f && rot < 2) snap(pages[p]);
      }
      if (worst) for (int s = 0; s < 6; s++) for (int m = 0; m < M_COUNT; m++) {
        page = PAGE_MAIN; memcpy(settings.slots, def, 6); settings.slots[s] = m; setLive(120, true);
        check(std::string("main slot ") + slotName(s) + " = " + metricName(m), MODE_DATA);
      }
      memcpy(settings.slots, def, 6);
      chargeLive.kw = worst ? 146.8f : 6.4f; chargeLive.whAdded = 27800; setLive(-6.4f, worst);
      check("charge" + w, MODE_CHARGE); if (!worst && rot < 2) snap("charging");
      // Title icons: Wi-Fi, clock not set, no dongle, one or two at a time.
      for (int k = 1; k < 8; k++) for (int p = 0; p < PAGE_COUNT; p++) {
        netStatus.staOn = k & 1; CLOCK_SET = !(k & 2); setLive(120, worst);
        if (k & 4) { linkState = LINK_SCAN; lastError = "dongle not found"; }
        page = p; check(std::string(pages[p]) + " icons " + std::to_string(k) + w, MODE_DATA);
        if (!worst && rot < 2 && p == PAGE_MAIN) snap("icons" + std::to_string(k));
      }
      netStatus.staOn = false; CLOCK_SET = true; lastError = ""; setLive(-6.4f, worst); page = PAGE_MAIN;
      check("saved", MODE_SAVED);       if (!worst && rot < 2) snap("saved");
      netStatus.apName = worst ? "My Very Long Leaf Name12" : "LeafDash-1A2B";
      check("setup" + w, MODE_SETUP);   if (!worst && rot < 2) snap("setup");
      for (LinkState l : { LINK_SCAN, LINK_CONNECT, LINK_INIT, LINK_RUN }) for (int e = 0; e < 2; e++) {
        leaf.g1 = leaf.g2 = leaf.g4 = false; linkState = l; lastError = e ? "dongle not found" : "";
        check("status" + w, MODE_STATUS); if (!worst && rot < 2 && l == LINK_CONNECT) snap("status");
        for (int p = 0; p < PAGE_COUNT; p++) { page = p; check(std::string(pages[p]) + " no data", MODE_DATA); }
      }
    }
    tripLive.active = false; HAVE_TRIP = true; page = PAGE_TRIP; setLive(0, true); check("last trip", MODE_DATA);
    HAVE_TRIP = false; check("no trips", MODE_DATA); HAVE_TRIP = true;
    // Taps: right = next page, left = previous, in every direction.
    tripLive.active = true; page = PAGE_MAIN; setLive(10, false);
    touchAt(W - 20, H / 2); if (page != PAGE_TRIP) problem("tap right didn't go to the next page, direction " + std::to_string(rot));
    touchAt(10, H / 2);     if (page != PAGE_MAIN) problem("tap left didn't go back, direction " + std::to_string(rot));
  }
  for (int rot = 0; rot < 4; rot++) { settings.screenRot = rot; uiBegin(); testMenu(); }
  // Night dimming: day, night, after midnight, morning, clock not set, turned off, a night within one day.
  settings.nightPct = 30; settings.nightFrom = 19 * 60; settings.nightTo = 7 * 60;
  const uint32_t midnight = 1764306000;    // Nov 28 2025, 0:00 in New York
  auto lightAt = [&](int minutes, int want, const char* what) {
    NOW = midnight + minutes * 60;
    if (wantedLight() != want) problem(std::string("brightness wrong: ") + what + " " + std::to_string(wantedLight()));
  };
  lightAt(12 * 60, 255, "noon"); lightAt(19 * 60 - 1, 255, "18:59"); lightAt(19 * 60, 76, "19:00"); lightAt(23 * 60, 76, "23:00");
  lightAt(60, 76, "1:00"); lightAt(7 * 60 - 1, 76, "6:59"); lightAt(7 * 60, 255, "7:00");
  CLOCK_SET = false; lightAt(60, 255, "clock not set"); CLOCK_SET = true;
  settings.nightPct = 100; lightAt(60, 255, "dimming off"); settings.nightPct = 30;
  settings.nightFrom = 60; settings.nightTo = 5 * 60; lightAt(120, 76, "same-day night"); lightAt(23 * 60, 255, "outside same-day night");
  NOW = midnight + 23 * 60 * 60; settings.nightFrom = 19 * 60; settings.nightTo = 7 * 60;
  for (int i = 0; i < 20000; i++) uiService();
  if (g_light != 76) problem("fade ended at " + std::to_string(g_light));
  printf("%d problems\n", problems);
  return problems ? 1 : 0;
}
