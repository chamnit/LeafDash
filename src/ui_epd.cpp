// LeafDash UI for the Elecrow CrowPanel ESP32-S3 2.13" e-paper (250 x 122).
//
// Elecrow ships this board with one of two display controllers:
//   - SSD1680  (older boards)  BUSY pin HIGH while busy
//   - JD79661  (newer boards)  BUSY pin LOW  while busy
// Both use the same pins and the same 4000-byte framebuffer layout, so one
// driver handles both and picks at boot from the BUSY pin's idle level.
//
// Pins, power-enable pin, button pins, init register values and the JD79661
// waveform values are taken from Elecrow's demo code:
//   github.com/Elecrow-RD/CrowPanel-ESP32-2.13-E-paper-HMI-Display-with-122-250
//   (example/arduino = SSD1680 boards, example/arduino-v1.2 = JD79661 boards)

#include "shared.h"
#if BOARD_CROWPANEL_213
// Layout test hook (test/ui_overlap.cpp builds this file with -DUI_TEST and
// checks every logged box for overlaps and clipping). Free in the firmware.
#ifdef UI_TEST
#include "ui_testlog.h"
#else
static inline void logBox(int, int, int, int, const char*) {}
#endif
#include <SPI.h>
#include <algorithm>
#include <time.h>
#include <Adafruit_GFX.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include "trip.h"
#include "net.h"
#include "units.h"
#include "storage.h"
#include "clock.h"
#include "metrics.h"
#include "soccurve.h"

// =====================================================================
// Board pins (from Elecrow's spi.h / main.ino)
// =====================================================================
static const int PIN_SCK = 12, PIN_MOSI = 11, PIN_RST = 10, PIN_DC = 13, PIN_CS = 14, PIN_BUSY = 9;
static const int PIN_EPD_PWR = 7;       // HIGH = display powered
static const int KEY_MENU = 2, KEY_EXIT = 1, KEY_UP = 6, KEY_DOWN = 4, KEY_OK = 5;   // active LOW

// =====================================================================
// Display driver
// =====================================================================
namespace epd {

enum Ctrl : uint8_t { NONE = 0, SSD1680 = 1, JD79661 = 2 };
static Ctrl ctrl = NONE;

// Panel framebuffer: 250 rows of 16 bytes, MSB first, bit 1 = black.
static const int ROWS = 250, ROW_BYTES = 16;
static const size_t FB_BYTES = ROWS * ROW_BYTES;   // 4000
static uint8_t fb[FB_BYTES];
static uint8_t shown[FB_BYTES];                    // what is on the glass now

static bool refreshing = false;                    // a refresh is running
static bool pendingPrevRam = false;                // SSD1680: copy image to 0x26 when done
static uint16_t quickCount = 0;
static uint32_t lastStart = 0, lastFullAt = 0;

static SPISettings spiCfg(4000000, MSBFIRST, SPI_MODE0);

static inline void cs(bool low) { digitalWrite(PIN_CS, low ? LOW : HIGH); }

static void cmd(uint8_t c) {
  SPI.beginTransaction(spiCfg);
  digitalWrite(PIN_DC, LOW); cs(true); SPI.transfer(c); cs(false); digitalWrite(PIN_DC, HIGH);
  SPI.endTransaction();
}

static void data(uint8_t d) {
  SPI.beginTransaction(spiCfg);
  cs(true); SPI.transfer(d); cs(false);
  SPI.endTransaction();
}

static void dataBurst(const uint8_t* p, size_t n, bool invert) {
  SPI.beginTransaction(spiCfg);
  for (size_t i = 0; i < n; i++) { cs(true); SPI.transfer(invert ? (uint8_t)~p[i] : p[i]); cs(false); }
  SPI.endTransaction();
}

static bool busy() {
  int b = digitalRead(PIN_BUSY);
  return (ctrl == JD79661) ? (b == LOW) : (b == HIGH);
}

static void waitIdle(uint32_t timeoutMs = 5000) {
  uint32_t t0 = millis();
  while (busy() && millis() - t0 < timeoutMs) delay(1);
}

static void hwReset(uint32_t settleMs) {
  digitalWrite(PIN_RST, HIGH); delay(10);
  digitalWrite(PIN_RST, LOW);  delay(10);
  digitalWrite(PIN_RST, HIGH); delay(settleMs);
}

// ---------- SSD1680 ----------
static void ssdInit() {
  hwReset(10);
  waitIdle();
  cmd(0x12); waitIdle();                                   // software reset
  cmd(0x01); data(0xF9); data(0x00); data(0x00);           // 250 gate lines
  cmd(0x11); data(0x03);                                   // X+, Y+ address increment
  cmd(0x44); data(0x00); data(0x0F);                       // RAM X: bytes 0..15
  cmd(0x45); data(0x00); data(0x00); data(0xF9); data(0x00); // RAM Y: 0..249
  cmd(0x3C); data(0x01);                                   // border
  cmd(0x18); data(0x80);                                   // internal temp sensor
  waitIdle();
}

static void ssdWriteRam(uint8_t reg) {
  cmd(0x4E); data(0x00);
  cmd(0x4F); data(0x00); data(0x00);
  cmd(reg);
  dataBurst(fb, FB_BYTES, !EPD_INVERT);                    // SSD1680 RAM: 0 = black
}

static void ssdStart(bool full) {
  ssdWriteRam(0x24);
  if (full) { ssdWriteRam(0x26); cmd(0x22); data(0xF4); }  // full refresh (mode 1)
  else      { cmd(0x22); data(0xFC); }                     // partial refresh (mode 2)
  cmd(0x20);
  pendingPrevRam = !full;                                  // 0x26 must hold the new image
}

// ---------- JD79661 ----------
static void jdInit() {
  hwReset(100);
  cmd(0x00); data(0xF7); data(0x8A);
  cmd(0x01); data(0x03); data(0x00); data(0x3F); data(0x3F); data(0x03);
  cmd(0x03); data(0x00);
  cmd(0x06); data(0x27); data(0x27); data(0x2F);
  cmd(0x30); data(0x0D);
  cmd(0x60); data(0x22);
  cmd(0x82); data(0x07);
  cmd(0xE3); data(0x88);
  cmd(0x41); data(0x00);
  cmd(0x61); data(0x80); data(0x00); data(0xFA);           // 128 x 250
  cmd(0x65); data(0x00); data(0x00); data(0x00);
  cmd(0x50); data(0xB7);
}

// Waveform tables. Each is 56 bytes; only the first 8 are non-zero.
// GC = full refresh, DU = quick refresh. Elecrow swaps the 0x22/0x23 tables
// on every refresh; we do the same.
static void jdLut(bool gc) {
  static bool flip = false;
  auto put = [&](uint8_t reg, uint8_t b1) {
    const uint8_t gcHead[8] = { 0x01, b1, 0x14, 0x14, 0x01, 0x00, 0x00, 0x01 };
    const uint8_t duHead[8] = { 0x01, b1, 0x14, 0x01, 0x01, 0x00, 0x00, 0x00 };
    const uint8_t* h = gc ? gcHead : duHead;
    cmd(reg);
    for (int i = 0; i < 56; i++) data(i < 8 ? h[i] : 0x00);
  };
  const uint8_t r21 = gc ? 0x60 : 0x00, r22 = gc ? 0x20 : 0x80, r23 = gc ? 0x10 : 0x40, r24 = gc ? 0x90 : 0x00;
  put(0x20, 0x00);
  put(0x21, r21);
  put(0x24, r24);
  if (!flip) { put(0x22, r22); put(0x23, r23); }
  else       { put(0x23, r22); put(0x22, r23); }
  flip = !flip;
}

static void jdStart(bool full) {
  cmd(0x50); data(0xD7);
  cmd(0x13);
  // JD79661 with 0x50 = 0xD7: a 1 bit is WHITE (Elecrow's v1.2 EPD_Clear writes
  // 0xFF to blank the screen). Our framebuffer uses 1 = black, so invert.
  dataBurst(fb, FB_BYTES, !EPD_INVERT);
  jdLut(full);
  cmd(0x17); data(0xA5);                                   // display refresh
}

// ---------- Common ----------
static const char* name() { return ctrl == SSD1680 ? "SSD1680" : ctrl == JD79661 ? "JD79661" : "?"; }

static void begin() {
  pinMode(PIN_EPD_PWR, OUTPUT); digitalWrite(PIN_EPD_PWR, HIGH);
  pinMode(PIN_RST, OUTPUT); pinMode(PIN_DC, OUTPUT); pinMode(PIN_CS, OUTPUT);
  pinMode(PIN_BUSY, INPUT);
  digitalWrite(PIN_CS, HIGH); digitalWrite(PIN_DC, HIGH);
  SPI.begin(PIN_SCK, -1, PIN_MOSI, PIN_CS);
  delay(50);

#if EPD_CONTROLLER == 1
  ctrl = SSD1680;
#elif EPD_CONTROLLER == 2
  ctrl = JD79661;
#else
  // After a hardware reset both chips go idle: SSD1680 drives BUSY low,
  // JD79661 drives it high.
  hwReset(200);
  ctrl = (digitalRead(PIN_BUSY) == HIGH) ? JD79661 : SSD1680;
#endif
  Serial.printf("[epd] controller: %s\n", name());
  if (ctrl == SSD1680) ssdInit(); else jdInit();
  memset(shown, 0xAA, sizeof shown);                       // force the first draw
}

// Call often. Finishes a running refresh; returns true when ready for a new one.
static bool poll() {
  if (refreshing) {
    if (busy() && millis() - lastStart < 8000) return false;
    refreshing = false;
    if (pendingPrevRam) { ssdWriteRam(0x26); pendingPrevRam = false; }
  }
  return true;
}

// Start showing fb[] if it changed. Non-blocking.
static void show(bool forceFull, uint32_t minMs = EPD_MIN_UPDATE_MS) {
  if (!poll()) return;
  bool changed = memcmp(fb, shown, FB_BYTES) != 0;
  bool full = forceFull || quickCount >= EPD_FULL_EVERY || lastFullAt == 0 ||
              millis() - lastFullAt > 10UL * 60 * 1000;
  if (!changed && !forceFull) return;
  if (!full && millis() - lastStart < minMs) return;

  if (ctrl == SSD1680) ssdStart(full); else jdStart(full);
  memcpy(shown, fb, FB_BYTES);
  refreshing = true;
  lastStart = millis();
  if (full) { quickCount = 0; lastFullAt = millis(); } else quickCount++;
}

}  // namespace epd

// =====================================================================
// Drawing (landscape 250 x 122 canvas, then rotated into the panel buffer)
// =====================================================================
static const int W = 250, H = 122;
static GFXcanvas1 cv(W, H);

enum Page : uint8_t { PAGE_MAIN, PAGE_TRIP, PAGE_DETAIL, PAGE_CELLS, PAGE_TIRES, PAGE_TRIPS,
                      PAGE_TREND, PAGE_EFF, PAGE_LINK, PAGE_COUNT };
static uint8_t page = PAGE_MAIN;

// Which settings bit turns each page on (the main page is always on).
static const uint16_t PAGE_CARD[PAGE_COUNT] = { 0, CARD_TRIP, CARD_BATTERY, CARD_CELLS, CARD_TIRES,
                                                CARD_TRIPS, CARD_TREND, CARD_EFF, CARD_LINK };
static bool pageOn(uint8_t p) { return p == PAGE_MAIN || (settings.cards & PAGE_CARD[p]); }
static void stepPage(int dir) {
  for (int i = 0; i < PAGE_COUNT; i++) {
    page = (page + PAGE_COUNT + dir) % PAGE_COUNT;
    if (pageOn(page)) return;
  }
  page = PAGE_MAIN;
}
static bool forceFull = false;

// What the screen shows. Trip numbers only while the car is on and not
// parked. E-paper keeps its picture with no power, so "Trip saved" is the
// last thing drawn after a trip and simply stays on the glass: one screen
// change at Park, nothing after it.
//   STATUS  power-on screen: what LeafDash is doing until the car answers
//   PICKER  choose which Bluetooth dongle to use
//   MENU    on-device settings
//   CHARGE  shown by itself while charging (if turned on)
enum Mode : uint8_t { MODE_DATA, MODE_SAVED, MODE_STATUS, MODE_PICKER, MODE_SETUP, MODE_MENU, MODE_CHARGE };
enum MenuLevel : uint8_t { MENU_NONE, MENU_MAIN, MENU_PAGES, MENU_SLOTS, MENU_TIRES, MENU_SETUP, MENU_SPLIT, MENU_TREND, MENU_ABOUT };
static MenuLevel menu = MENU_NONE;
static uint8_t menuSel = 0;
static bool slotEdit = false;              // MENU_SLOTS: turning the rotary changes the selected area
static bool tripSeen = false;              // a trip ran since power-on
static uint32_t wakeUntil = 0;             // a button press shows the pages for 30 s
static bool statusShown = false;           // EXIT while not driving: back to the connection screen
static const uint32_t WAKE_MS = 30000;
static uint8_t pickSel = 0;                // picker: 0 = automatic, n = seenDevices[n-1]

static bool carAnswering() { return linkState == LINK_RUN && failsInRow < 3 && fresh(leaf.g1, leaf.g1At); }

static Mode currentMode() {
  if (netSetupMode()) return MODE_SETUP;
  if (pickerActive) return MODE_PICKER;
  if (menu != MENU_NONE) return MODE_MENU;
  if (tripLive.moving) statusShown = false;  // driving always shows the data
  if (statusShown) return MODE_STATUS;
  if (wakeUntil && (int32_t)(wakeUntil - millis()) > 0) return MODE_DATA;
  if (settings.chargeScreen && chargeLive.active) return MODE_CHARGE;
  if (tripLive.active) { tripSeen = true; return tripLive.savedInPark ? MODE_SAVED : MODE_DATA; }
  if (tripSeen) return MODE_SAVED;           // trip ended (and saved): keep "Trip saved"
  return carAnswering() ? MODE_DATA : MODE_STATUS;
}

// Canvas pixel (x, y) -> panel: row = 249 - x, bit column = y (Elecrow's
// "USE_HORIZONTIAL 2" orientation).
static void canvasToPanel() {
  const uint8_t* c = cv.getBuffer();
  const int cRow = (W + 7) / 8;
  memset(epd::fb, 0, epd::FB_BYTES);
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      if (!(c[y * cRow + (x >> 3)] & (0x80 >> (x & 7)))) continue;
      int px = x, py = y;
#if EPD_ROTATE_180
      px = W - 1 - x; py = H - 1 - y;
#endif
      // The JD79661 (with Elecrow's 0x00 = F7 setting) runs its rows the other
      // way from the SSD1680, so its picture would come out mirrored.
      bool mirror = (epd::ctrl == epd::JD79661) != (EPD_MIRROR != 0);
      int xpoint = py, ypoint = mirror ? px : W - 1 - px;
      epd::fb[ypoint * epd::ROW_BYTES + (xpoint >> 3)] |= (0x80 >> (xpoint & 7));
    }
  }
}

static void text(const GFXfont* f, int x, int y, const String& s, bool alignRight = false) {
  cv.setFont(f);
  if (alignRight) {
    int16_t x1, y1; uint16_t w, h;
    cv.getTextBounds(s.c_str(), 0, y, &x1, &y1, &w, &h);
    x = x - (int)w - x1;
  }
  cv.setCursor(x, y);
  cv.print(s);
#ifdef UI_TEST
  { int16_t bx, by; uint16_t bw, bh; cv.getTextBounds(s.c_str(), x, y, &bx, &by, &bw, &bh); if (bw) logBox(bx, by, bw, bh, s.c_str()); }
#endif
}

static int textWidth(const GFXfont* f, const String& s) {
  int16_t x1, y1; uint16_t w, h;
  cv.setFont(f);
  cv.getTextBounds(s.c_str(), 0, 50, &x1, &y1, &w, &h);
  return (int)w + x1;
}

// Shorten s (adding "...") until it fits in maxW pixels.
static String fitText(const GFXfont* f, const String& s, int maxW) {
  if (textWidth(f, s) <= maxW) return s;
  String t = s;
  while (t.length() > 1 && textWidth(f, t + "...") > maxW) t.remove(t.length() - 1);
  while (t.length() && t[t.length() - 1] == ' ') t.remove(t.length() - 1);
  return t + "...";
}

// Header power bar: live power with its value. Zero sits a third of the way
// in; power out fills right (full = 80 kW), regen fills left (full = 30 kW).
// A row of ticks under the bar steps along with every fresh reading, so even
// at zero power a live screen visibly changes and a frozen one doesn't
// (e-paper keeps its last picture when power is lost). If data stops while we
// still have power, "no data" replaces the bar.
static uint8_t beat = 0;
static uint32_t beatG1At = 0, beatAtMs = 0;
static const uint32_t LIVE_MS = 5000;           // data older than this = "no data"

static bool dataLive() { return leaf.g1 && millis() - leaf.g1At < LIVE_MS && linkState == LINK_RUN; }

static float liveKw() {
  return (fresh(leaf.g2, leaf.g2At) && leaf.packV > 0) ? livePowerKw() : 0;
}

static void advanceBeat() {
  if (dataLive() && leaf.g1At != beatG1At && millis() - beatAtMs >= EPD_MIN_UPDATE_MS) {
    beat = (beat + 1) & 3;
    beatG1At = leaf.g1At;
    beatAtMs = millis();
  }
}

static void powerBar(int x0, int w) {
  logBox(x0, 1, w, 16, "[power bar]");
  const int zero = x0 + w / 3;
  const float kw = liveKw();
  cv.drawRect(x0, 3, w, 11, 1);
  int len = kw >= 0 ? (int)lroundf(kw / 80.0f * (x0 + w - 2 - zero)) : -(int)lroundf(-kw / 30.0f * (zero - x0 - 2));
  len = std::max(-(zero - x0 - 2), std::min(len, x0 + w - 2 - zero));
  if (len > 0) cv.fillRect(zero, 5, len, 7, 1);
  else if (len < 0) cv.fillRect(zero + len, 5, -len, 7, 1);
  cv.drawFastVLine(zero, 1, 15, 1);                         // zero mark
  for (int x = x0 + 2 + beat * 2; x < x0 + w - 1; x += 8)   // marching ticks
    cv.drawPixel(x, 16, 1);
}

// Status icons, top-right corner (each 11 px wide, drawn right to left):
//   Wi-Fi: three arcs when connected (home Wi-Fi or hotspot); while joining
//          the arcs step up one at a time; nothing when Wi-Fi is off.
//   Clock: the date/time isn't set yet (trips get no date until it is).
//          Nothing once it's set.
//   Crossed-out Bluetooth: no dongle found. Nothing otherwise.
// Returns the x where the icons start.
static const int ICON_W = 15;

// Wi-Fi symbol in a 13 x 11 box: a dot and up to three 90-degree arcs,
// worked out per pixel so it stays crisp at this size.
static void wifiIcon(int x, int arcs) {
  logBox(x, 3, 13, 12, "[wifi icon]");
  const float cx = x + 6, cy = 14;
  static const float ring[3][2] = { { 3.0f, 4.6f }, { 6.0f, 7.6f }, { 9.0f, 10.6f } };
  for (int py = 3; py <= 14; py++)
    for (int px = x; px <= x + 12; px++) {
      const float dx = px - cx, dy = cy - py, d = sqrtf(dx * dx + dy * dy);
      bool on = d < 1.6f;                                      // the dot
      if (dy >= fabsf(dx) * 0.95f)                             // within 45 degrees of straight up
        for (int i = 0; i < arcs && i < 3; i++) if (d >= ring[i][0] && d < ring[i][1]) on = true;
      if (on) cv.drawPixel(px, py, 1);
    }
}

static void clockUnsetIcon(int x) {
  logBox(x, 3, 13, 13, "[clock icon]");
  const int cx = x + 6, cy = 9;
  cv.drawCircle(cx, cy, 6, 1);
  cv.drawCircle(cx, cy, 5, 1);                                 // 2 px rim
  cv.drawLine(cx, cy, cx - 2, cy - 3, 1);                      // hands at 10:10
  cv.drawLine(cx, cy, cx + 3, cy - 2, 1);
  cv.drawPixel(cx, cy, 1);
}

// Crossed-out Bluetooth rune, 9 x 13, at (x, 3): no dongle found.
static void linkIcon(int x) {
  logBox(x - 1, 3, 13, 13, "[link icon]");
  const int c = x + 4, t = 3, b = t + 12;
  cv.drawFastVLine(c, t, 13, 1);
  cv.drawLine(c, t, c + 3, t + 3, 1);     cv.drawLine(c + 3, t + 3, c - 3, t + 9, 1);
  cv.drawLine(c - 3, t + 3, c + 3, t + 9, 1); cv.drawLine(c + 3, t + 9, c, b, 1);
  for (int d = 0; d < 2; d++) cv.drawLine(x - 1 + d, b, x + 10 + d, t, 1);   // slash
}

static int statusIcons() {
  int x = W - ICON_W;
  if (!clockValid()) { clockUnsetIcon(x); x -= ICON_W; }
  if (netStatus.staOn) { wifiIcon(x, 3); x -= ICON_W; }
  else if (netShortText() == "joining...") { wifiIcon(x, 1 + beat % 3); x -= ICON_W; }
  // Dongle: only when it can't be found (crossed-out Bluetooth symbol).
  if (linkState == LINK_SCAN && lastError.indexOf("found") >= 0) { linkIcon(x); x -= ICON_W; }
  return x + ICON_W;                                           // left edge of the icons (W if none)
}

static void header(const char* title) {
  text(&FreeSansBold9pt7b, 2, 14, title);
  statusIcons();
  if (dataLive()) {
    String v = String((int)lroundf(liveKw())) + " kW";
    // Value left of the bar, unless a long page title leaves no room for it.
    if (textWidth(&FreeSansBold9pt7b, title) + textWidth(&FreeSans9pt7b, v) < 136)
      text(&FreeSans9pt7b, 146, 14, v, true);
    // Bar: fixed size (room for two icons), so it doesn't jump around as icons come and go.
    powerBar(150, W - 2 * ICON_W - 1 - 150);
  }
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
}

static void row(int y, int xl, int xr, const char* label, const String& value) {
  text(&FreeSans9pt7b, xl, y, label);
  text(&FreeSansBold9pt7b, xr, y, value, true);
}

static void centered(const GFXfont* f, int y, const String& s);

// Live screens with nothing to show: say why instead of a page of "--".
static String noDataReason() {
  switch (linkState) {
    case LINK_SCAN:    return lastError.indexOf("found") >= 0 ? "Dongle not found" : "Searching for dongle...";
    case LINK_CONNECT: return "Connecting to dongle...";
    case LINK_INIT:    return "Setting up dongle...";
    default:           return "Car not sending data";
  }
}

static void drawNoData(const char* title) {
  header(title);
  centered(&FreeSansBold12pt7b, 66, "No live data");
  centered(&FreeSans9pt7b, 92, noDataReason());
}

static void drawMain() {
  if (!fresh(leaf.g1, leaf.g1At)) { drawNoData("LEAF"); return; }
  header("LEAF");
  String v, unit, suffix;

  // Big number: 24 pt, or 18 pt if it would run into the divider.
  metricValue(settings.slots[SLOT_BIG], v, unit, suffix);
  if (settings.slots[SLOT_BIG] != M_BLANK) {
    String u = suffix; u.trim();
    const GFXfont* uf = u.length() <= 3 ? &FreeSansBold12pt7b : &FreeSansBold9pt7b;
    const GFXfont* vf = &FreeSansBold24pt7b;
    if (textWidth(vf, v) + 4 + textWidth(uf, u) > 142) vf = &FreeSansBold18pt7b;
    if (textWidth(vf, v) + 4 + textWidth(uf, u) > 142) { u = unit; uf = &FreeSansBold12pt7b; }   // "mV" instead of "mV low cell"
    if (textWidth(vf, v) + 4 + textWidth(uf, u) > 142) u = "";
    text(vf, 2, 66, v);
    text(uf, 4 + textWidth(vf, v), 66, u);
  }
  // Line under it: value + what it is
  metricValue(settings.slots[SLOT_SMALL], v, unit, suffix);
  if (settings.slots[SLOT_SMALL] != M_BLANK) {
    // Fit left of the divider: full label, else the short unit, else none.
    const int vw = 3 + textWidth(&FreeSansBold12pt7b, v);
    String sfx = suffix;
    if (vw + textWidth(&FreeSans9pt7b, sfx) > 142) sfx = " " + unit;
    if (vw + textWidth(&FreeSans9pt7b, sfx) > 142) sfx = "";
    text(&FreeSansBold12pt7b, 2, 104, v);
    text(&FreeSans9pt7b, vw, 104, sfx);
  }
  // Right column: four label / value rows
  logBox(146, 22, 1, H - 24, "[divider 146]"); cv.drawFastVLine(146, 22, H - 24, 1);
  static const int ys[4] = { 40, 63, 86, 109 };
  for (int r = 0; r < 4; r++) {
    uint8_t id = settings.slots[SLOT_ROW1 + r];
    if (id == M_BLANK) continue;
    bool ok = metricValue(id, v, unit, suffix);
    // Fit label + value in the column: with the unit if it fits ("92.9%",
    // "16mV"), else without it, else without decimals ("372.6" -> "373").
    const int room = (W - 2) - 152 - textWidth(&FreeSans9pt7b, metricShort(id)) - 5;
    if (ok && unit.length() && textWidth(&FreeSansBold9pt7b, v + unit) <= room) v += unit;
    else if (ok && textWidth(&FreeSansBold9pt7b, v) > room && v.indexOf('.') >= 0) v = String((int)lroundf(v.toFloat()));
    row(ys[r], 152, W - 2, metricShort(id), v);
  }
}

static void drawDetail() {
  if (!fresh(leaf.g1, leaf.g1At) && !fresh(leaf.g2, leaf.g2At)) { drawNoData("BATTERY"); return; }
  header("BATTERY");
  const bool g1 = fresh(leaf.g1, leaf.g1At);
  const bool g2 = fresh(leaf.g2, leaf.g2At);
  const bool g4 = fresh(leaf.g4, leaf.g4At);
  // Cell voltages live on the CELLS card, so this one has room for SOH and Hx.
  row(38,  2, W - 2, "Capacity",   val(g1, String(leaf.ah, 2) + " Ah"));
  row(58,  2, W - 2, "SOH / Hx",   val(g1, String(leaf.sohPct, 2) + " / " + String(leaf.hxPct, 2) + " %"));
  row(78,  2, W - 2, "Pack",       val(g2, String(leaf.packV, 1) + " V"));
  row(98,  2, W - 2, "Pack temp",  val(g4, fmtTemp(leaf.tMin) + " - " + fmtTemp(leaf.tMax) + " " + tempUnit()));
  row(117, 2, W - 2, "12V battery", val(g1 && leaf.v12 > 0, String(leaf.v12, 2) + " V"));
}

// kWh: net (out of the pack minus regen), with the regen part after it.
// Efficiency: distance per net kWh, like Leaf Spy's trip figure; in
// parentheses, the same from the car's GIDs (its own energy meter, ~80 Wh
// each), once enough are used to mean something. gidKwh <= 0 = none.
// SOC used: with the energy between the start and end SOC by the measured
// battery curve (the SOC isn't linear in energy), once it has enough steps.
static void tripRows(bool distOk, float metres, float netKwh, float regenKwh, float gidKwh, float socFrom, float socTo, uint32_t minutes) {
  const float dist = metresTo(metres);
  row(38,  2, W - 2, "Distance",   val(distOk, fmtDist(dist) + " " + distName()));
  row(58,  2, W - 2, "kWh",        String(netKwh, 1) + " net" + (regenKwh >= 0.05f ? ", " + String(regenKwh, 1) + " regen" : String("")));
  String eff = "--";
  if (distOk && netKwh > 0.05f) {
    eff = String(dist / netKwh, 1);
    if (gidKwh > 0) eff += " (" + String(dist / gidKwh, 1) + ")";
    eff += String(" ") + distName() + "/kWh";
  }
  row(78,  2, W - 2, "Efficiency", eff);
  String soc = String(socFrom - socTo, 1) + " %";
  float kFrom, kTo;
  if (socFrom > 0 && socCurveKwhLeft(socFrom, kFrom) && socCurveKwhLeft(socTo, kTo)) soc += " (" + String(kFrom - kTo, 1) + " kWh)";
  row(98,  2, W - 2, "SOC used",   soc);
  row(117, 2, W - 2, "Time",       String(minutes) + " min");
}

static void drawTrip() {
  if (tripLive.active) {
    header("TRIP");
    float gk = -1;
    if (!tripGidKwh(gk)) gk = -1;
    tripRows(tripLive.distanceKnown, tripLive.distanceM, (tripLive.whUsed - tripLive.whIn) / 1000.0f, tripLive.whIn / 1000.0f,
             gk, tripLive.socStart, leaf.socPct, (millis() - tripLive.startMs) / 60000);
    return;
  }
  header("LAST TRIP");
  static uint32_t cachedCount = UINT32_MAX;
  static TripRec last;
  static bool have = false;
  uint32_t n = storageTripCount();
  if (n != cachedCount) { cachedCount = n; have = n && storageReadTrip(n - 1, last); }
  if (!have) { text(&FreeSans9pt7b, 2, 60, "No trips yet"); return; }
  uint32_t m;
  const bool d = tripMetres(last, m);
  const int gids = last.gidStart && last.gidEnd ? (int)last.gidStart - (int)last.gidEnd : 0;
  tripRows(d, (float)m, ((float)last.whUsed - (float)last.whIn) / 1000.0f, last.whIn / 1000.0f,
           gids >= GID_MIN_USED ? gids * WH_PER_GID / 1000.0f : -1,
           last.socStart / 100.0f, last.socEnd / 100.0f, last.durationS / 60);
}

// ---------- CELLS: all 96 cell voltages ----------
static void drawCells() {
  if (!fresh(leaf.g2, leaf.g2At)) { if (dataLive()) { header("CELLS"); text(&FreeSans9pt7b, 2, 60, "Waiting for cell data..."); } else drawNoData("CELLS"); return; }
  header("CELLS");
  int mn = 9999, mx = 0, n = 0, weak = 0; long sum = 0;
  for (int i = 0; i < 96; i++) {
    int v = leaf.cells[i];
    if (!v) continue;
    if (v < mn) { mn = v; weak = i; }
    if (v > mx) mx = v;
    sum += v; n++;
  }
  if (!n) { text(&FreeSans9pt7b, 2, 60, "No cell data"); return; }
  // Chart: one bar per cell, 1 to 96 left to right (a gap every 24). The
  // scale runs from the lowest cell (bottom) to the highest (top); the two
  // labels on the right say which voltages those are. An arrow marks the
  // lowest cell.
  const int x0 = 2, y0 = 25, h = 52, base = y0 + h;
  const int span = std::max(1, mx - mn);
  for (int i = 0; i < 96; i++) {
    if (!leaf.cells[i]) continue;
    const int bh = 2 + (leaf.cells[i] - mn) * (h - 2) / span;    // lowest cell still shows a stub
    cv.fillRect(x0 + i * 2 + i / 24 * 2, base - bh, 1, bh, 1);
  }
  logBox(x0, y0, 197, h, "[cell chart box]");
  cv.drawFastHLine(x0, base + 1, 197, 1);
  const int wx = x0 + weak * 2 + weak / 24 * 2;                     // mark the lowest cell
  cv.fillTriangle(wx, base + 3, wx - 3, base + 7, wx + 3, base + 7, 1);
  text(&FreeSans9pt7b, W - 2, y0 + 10, String(mx), true);            // top of the scale
  text(&FreeSans9pt7b, W - 2, base, String(mn), true);               // bottom of the scale
  // Numbers, mV: two columns.
  logBox(124, 88, 1, H - 89, "[divider cells]"); cv.drawFastVLine(124, 88, H - 89, 1);
  row(100, 2, 118, "Low", String(mn) + " #" + String(weak + 1));
  row(100, 130, W - 2, "High", String(mx));
  row(117, 2, 118, "Avg", String((int)(sum / n)));
  row(117, 130, W - 2, "Spread", String(mx - mn) + " mV");
}

// ---------- TIRES: four corners ----------
static void drawTires() {
  float lo0, hi0;
  if (!dataLive() && !tireRange(lo0, hi0)) { drawNoData("TIRES"); return; }
  header("TIRES");
  const int cx = 125, cy = 70;
  cv.drawRoundRect(cx - 22, cy - 42, 44, 84, 10, 1);                // car, front at the top
  cv.drawFastHLine(cx - 16, cy - 22, 32, 1);                         // windshield
  // psi[]: 0 FL, 1 FR, 2 RR, 3 RL
  auto v = [](int i) { return leaf.psi[i] > 0 ? String(leaf.psi[i], 1) : String("--"); };
  text(&FreeSansBold12pt7b, cx - 30, cy - 18, v(0), true);
  text(&FreeSansBold12pt7b, cx + 30, cy - 18, v(1));
  text(&FreeSansBold12pt7b, cx - 30, cy + 34, v(3), true);
  text(&FreeSansBold12pt7b, cx + 30, cy + 34, v(2));
  text(&FreeSans9pt7b, 2, 117, "psi");
  float lo = 0, hi = 0;
  if (!tireRange(lo, hi)) { text(&FreeSans9pt7b, W - 2, 117, "Waiting for sensors", true); return; }
  // Flag a tire 3+ psi below the highest one.
  static const char* names[4] = { "Front left", "Front right", "Rear right", "Rear left" };
  for (int i = 0; i < 4; i++)
    if (leaf.psi[i] > 0 && hi - leaf.psi[i] >= 3.0f) { text(&FreeSans9pt7b, W - 2, 117, String(names[i]) + " low", true); break; }
}

// ---------- RECENT TRIPS ----------
// "Today 8:12", "Yest 17:40", "Mon 7:58", "11/24 7:58", or "Trip 41" if undated.
static String tripWhen(const TripRec& r) {
  if (!r.startEpoch) return "Trip " + String(r.id);
  time_t t = r.startEpoch; struct tm lt; localtime_r(&t, &lt);
  const String hm = fmtClock(lt);
  if (clockValid()) {
    time_t now = clockNow(); struct tm ln; localtime_r(&now, &ln);
    // days between the two local dates (across New Year: just show the date)
    const int dDays = ln.tm_year == lt.tm_year ? ln.tm_yday - lt.tm_yday : 99;
    if (dDays == 0) return String("Today ") + hm;
    if (dDays == 1) return String("Yest ") + hm;
    if (dDays > 1 && dDays < 7) { static const char* wd[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" }; return String(wd[lt.tm_wday]) + " " + hm; }
  }
  return fmtShortDate(lt) + " " + hm;
}

static void drawTrips() {
  header("RECENT TRIPS");
  static uint32_t cachedCount = UINT32_MAX;
  static TripRec rec[4];
  static int nRec = 0;
  uint32_t n = storageTripCount();
  if (n != cachedCount) {
    cachedCount = n; nRec = 0;
    for (uint32_t i = n; i-- > 0 && nRec < 4;) if (storageReadTrip(i, rec[nRec])) nRec++;
  }
  if (!nRec) { text(&FreeSans9pt7b, 2, 60, "No trips yet"); return; }
  // Units in the column headings, so the rows have room for "Today 11:16a".
  text(&FreeSans9pt7b, 168, 34, distName(), true);
  text(&FreeSans9pt7b, W - 2, 34, String(distName()) + "/kWh", true);
  for (int i = 0; i < nRec; i++) {
    const TripRec& r = rec[i];
    const int y = 54 + i * 20;
    text(&FreeSans9pt7b, 2, y, tripWhen(r));
    const float net = ((float)r.whUsed - (float)r.whIn) / 1000.0f;
    if (r.flags & TRIP_CHARGE) {
      text(&FreeSansBold9pt7b, W - 2, y, "+" + String(-net, 1) + " kWh", true);
      continue;
    }
    uint32_t m;
    const bool d = tripMetres(r, m);
    const float dist = metresTo(m);
    text(&FreeSansBold9pt7b, 168, y, d ? fmtDist(dist) : String("--"), true);
    text(&FreeSansBold9pt7b, W - 2, y, (d && net > 0.05f) ? String(dist / net, 1) : String("--"), true);
  }
}

// ---------- HEALTH TREND: capacity, SOH or Hx over recent trips ----------
// What it plots follows the web page's battery-health chart choice
// (settings.chart = "y,x,fit,color"), set there or in MENU -> Health trend:
//   y: ah, soh, hx     x: trip (evenly spaced), date, odo (others: by trip)
static int trendY() {
  const char* c = settings.chart.c_str();
  return !strncmp(c, "soh,", 4) ? 1 : !strncmp(c, "hx,", 3) ? 2 : 0;
}
static int trendX() {                            // default (nothing chosen yet): odometer, like the web page
  const char* c = strchr(settings.chart.c_str(), ',');
  if (!c) return 2;
  c++;
  return !strncmp(c, "date", 4) ? 1 : !strncmp(c, "trip", 4) ? 0 : !strncmp(c, "odo", 3) ? 2 : 0;
}
static const char* TREND_Y_KEY[3] = { "ah", "soh", "hx" };
static const char* TREND_Y_NAME[3] = { "Capacity", "SOH", "Hx" };
static const char* TREND_X_KEY[3] = { "trip", "date", "odo" };
static const char* TREND_X_NAME[3] = { "trips", "date", "odometer" };
static void setTrend(int y, int x) {
  const bool fit = strstr(settings.chart.c_str(), ",fit") != nullptr;
  const char* c = settings.chart.c_str();        // keep the web page's color choice (4th item), this screen doesn't use it
  for (int i = 0; c && i < 3; i++) { c = strchr(c, ','); if (c) c++; }
  const String color = c ? c : "";
  settings.chart = String(TREND_Y_KEY[y]) + "," + TREND_X_KEY[x] + (fit ? ",fit" : ",nofit") + (color.length() ? "," : "") + color;
  settingsSave();
}

static void drawTrend() {
  header("HEALTH TREND");
  static const int MAXP = 60;
  static uint32_t cachedCount = UINT32_MAX;
  static char cachedChart[24] = "?";
  static float ys[MAXP], xs[MAXP];
  static int np = 0, xUsed = 0;
  const int yk = trendY(), xk = trendX();
  uint32_t n = storageTripCount();
  if (n != cachedCount || strncmp(settings.chart.c_str(), cachedChart, sizeof cachedChart)) {   // newest MAXP trips with a reading, oldest first
    cachedCount = n; strncpy(cachedChart, settings.chart.c_str(), sizeof cachedChart - 1); np = 0;
    float ty[MAXP], tx[MAXP];
    for (uint32_t i = n; i-- > 0 && np < MAXP;) {
      TripRec r;
      if (!storageReadTrip(i, r) || (r.flags & TRIP_CHARGE)) continue;
      float y = 0;
      if (yk == 0) y = r.ah100 / 100.0f;
      else if (yk == 1) y = r.sohLbc100 ? r.sohLbc100 / 100.0f : (r.ah100 && settings.newPackAh > 0 ? r.ah100 / 100.0f / settings.newPackAh * 100 : 0);
      else y = r.hx100 / 100.0f;
      if (y <= 0) continue;
      float x = -1;
      if (xk == 1 && r.startEpoch) x = r.startEpoch / 86400.0f;                 // days
      if (xk == 2 && r.odoEndM != ODO_NONE) x = metresTo(r.odoEndM);
      if (xk != 0 && x < 0) continue;            // no date / odometer reading (early trips): left out
      ty[np] = y; tx[np] = x; np++;
    }
    xUsed = xk;
    for (int i = 0; i < np; i++) { ys[i] = ty[np - 1 - i]; xs[i] = xUsed ? tx[np - 1 - i] : (float)i; }
  }
  if (np < 2) { text(&FreeSans9pt7b, 2, 60, "Needs a few trips first"); return; }
  float lo = ys[0], hi = ys[0];
  for (int i = 1; i < np; i++) { lo = std::min(lo, ys[i]); hi = std::max(hi, ys[i]); }
  lo = floorf(lo * 10 - 1) / 10; hi = ceilf(hi * 10 + 1) / 10;
  const float xlo = xs[0], xhi = xs[np - 1] > xs[0] ? xs[np - 1] : xs[0] + 1;
  // Axis labels right-aligned left of the axis; the chart starts after the wider one.
  const String sHi = String(hi, 1), sLo = String(lo, 1);
  const int x0 = std::max(textWidth(&FreeSans9pt7b, sHi), textWidth(&FreeSans9pt7b, sLo)) + 5, y0 = 26, w = W - 2 - x0, h = 70;
  cv.drawFastVLine(x0, y0, h, 1);
  cv.drawFastHLine(x0, y0 + h, w, 1);
  auto px = [&](int i) { return x0 + (int)lroundf((xs[i] - xlo) / (xhi - xlo) * w); };
  auto py = [&](int i) { return y0 + (int)((hi - ys[i]) / (hi - lo) * h); };
  for (int i = 1; i < np; i++) {
    cv.drawLine(px(i - 1), py(i - 1), px(i), py(i), 1);
    cv.drawLine(px(i - 1), py(i - 1) + 1, px(i), py(i) + 1, 1);
  }
  text(&FreeSans9pt7b, x0 - 3, y0 + 10, sHi, true);
  text(&FreeSans9pt7b, x0 - 3, y0 + h, sLo, true);
  const float delta = ys[np - 1] - ys[0];
  const char* unit = yk == 0 ? " Ah" : "%";
  static const char* Y_SHORT[3] = { "Ah", "SOH", "Hx" };
  text(&FreeSans9pt7b, 2, 117, String(Y_SHORT[yk]) + " by " + TREND_X_NAME[xUsed]);
  text(&FreeSansBold9pt7b, W - 2, 117, (delta >= 0 ? "+" : "") + String(delta, 2) + unit, true);
}

// ---------- EFFICIENCY ----------
// While driving: one bar per quarter mile (or km) of this trip, with
// the trip average as a dotted line and a big number. Each bar is the
// distance over the energy used for it, so it's steadier than an instant
// reading. Bars are finest with wheel speed (2011-2017, once calibrated);
// otherwise the distance between odometer steps is estimated. Parked: the same chart for recent trips (1 bar = 1 trip).
static void effChart(const float* v, int n, float avg, const char* barLabel, const String& empty1, const String& empty2) {
  const int x0 = 110, x1 = W - 2, yTop = 24, yBase = 104;
  // As many bars as fit at 2 px each (1 px bar, 1 px gap): about 60, so
  // 15 mi of quarter-mile bars. Fewer bars get wider, up to 16 px.
  const int maxBars = (x1 - (x0 + 14)) / 2;
  if (n > maxBars) { v += n - maxBars; n = maxBars; }
  // Scale: up to the tallest bar, but no higher than twice the average (or
  // 10 per kWh without one). A coasting quarter mile that used a few Wh comes
  // out at hundreds per kWh and would flatten every other bar; bars above the
  // scale are drawn full height with a notch at the top.
  float top = 5;                                             // at least 5 per kWh
  for (int i = 0; i < n; i++) if (v[i] < SEG_REGEN / 2) top = std::max(top, v[i]);
  const float cap = avg > 0 ? std::max(5.0f, 2 * avg) : 10.0f;
  top = std::min(top, cap);
  if (avg > 0) top = std::max(top, avg);
  top = ceilf(top);
  cv.drawFastHLine(x0, yBase, x1 - x0, 1);
  text(&FreeSans9pt7b, x0, yTop + 11, String((int)top));
  if (n == 0) {
    text(&FreeSans9pt7b, (x0 + x1) / 2 - textWidth(&FreeSans9pt7b, empty1) / 2, 62, empty1);
    text(&FreeSans9pt7b, (x0 + x1) / 2 - textWidth(&FreeSans9pt7b, empty2) / 2, 80, empty2);
  }
  const int barsX = x0 + textWidth(&FreeSans9pt7b, String((int)top)) + 4;   // bars start right of the scale label
  if (n > (x1 - barsX) / 2) { v += n - (x1 - barsX) / 2; n = (x1 - barsX) / 2; }
  const int slot = n ? std::max(2, std::min(16, (x1 - barsX) / n)) : 0;
  const int bw = std::max(1, slot - 1);
  for (int i = 0; i < n; i++) {
    const int x = x1 - (n - i) * slot;
    if (v[i] >= SEG_REGEN / 2) {                             // took no energy (downhill): hollow, full height
      if (bw >= 3) cv.drawRect(x, yTop, bw, yBase - yTop, 1);
      else for (int y = yTop; y < yBase; y += 3) cv.drawFastVLine(x, y, 1, 1);   // too thin to be hollow: dotted
      continue;
    }
    const int h = (int)lroundf(std::min(v[i], top) / top * (yBase - yTop));
    if (h > 0) cv.fillRect(x, yBase - h, bw, h, 1);
    if (v[i] > top) cv.drawFastHLine(x, yTop + 2, bw, 0);   // off the scale: notch near the top
  }
  if (avg > 0 && n > 0) {                                    // average: dotted line, inverted over bars
    const int y = yBase - (int)lroundf(avg / top * (yBase - yTop));
    for (int x = barsX; x < x1; x += 3)
      for (int dy = 0; dy < 2; dy++) cv.drawPixel(x, y - dy, !cv.getPixel(x, y - dy));
  }
  text(&FreeSans9pt7b, x1, 117, barLabel, true);
}

// Left side: the big number and its unit, what it is, then two more lines.
// The bold line is efficiency since the last charge ("charge 3.9").
static void effLeft(float avg, const String& what, const String& line3) {
  text(&FreeSansBold18pt7b, 2, 48, avg > 0 ? String(avg, 1) : String("--"));
  text(&FreeSans9pt7b, 2, 65, String(distName()) + "/kWh");
  text(&FreeSans9pt7b, 2, 81, fitText(&FreeSans9pt7b, what, 102));
  float ce, cm;
  const String chg = chargeEfficiency(ce, cm) ? "charge " + String(metresTo(ce), 1) : String("charge --");
  text(&FreeSansBold9pt7b, 2, 99, fitText(&FreeSansBold9pt7b, chg, 100));
  text(&FreeSans9pt7b, 2, 117, fitText(&FreeSans9pt7b, line3, 102));
  logBox(105, 22, 1, H - 22, "[divider eff]"); cv.drawFastVLine(105, 22, H - 22, 1);
}

static void drawEffPage() {
  static float v[SEG_MAX];
  header("EFFICIENCY");
  if (tripLive.active) {
    const int n = tripSegments(v, SEG_MAX);
    for (int i = 0; i < n; i++) if (v[i] < SEG_REGEN / 2) v[i] = metresTo(v[i]);   // m/kWh -> mi/kWh or km/kWh
    const float net = (tripLive.whUsed - tripLive.whIn) / 1000.0f;
    const float avg = tripLive.distanceKnown && net > 0.05f ? metresTo(tripLive.distanceM) / net : -1;
    // Bottom line: efficiency without heat/A/C and accessories (what moving
    // the car took), else the heat/A/C share.
    float dk;
    String heat = tripLive.distanceKnown && tripDrivingKwh(dk) && dk > 0.05f
                ? "driving " + String(metresTo(tripLive.distanceM) / dk, 1)
                : tripLive.whUsed > 50 && tripLive.climateWh > 0
                ? "HVAC " + String((int)lroundf(tripLive.climateWh * 100 / tripLive.whUsed)) + "%" : String("");
    effLeft(avg, tripLive.distanceKnown ? "trip, " + String(metresTo(tripLive.distanceM), 1) + " " + distName() : String("trip"), heat);
    const String bar = "1 bar = " + String(metresTo(tripSegmentMetres()), 2) + " " + distName();
    effChart(v, n, avg, bar.c_str(), "Bars start after",
             String("the first ") + String(metresTo(tripSegmentMetres()), 2) + " " + distName());
    return;
  }
  // Parked: recent trips (cached until a trip is added).
  static uint32_t cachedCount = UINT32_MAX;
  static int nTrips = 0;
  static float tv[32], lastEff = -1, wavg = -1;
  const uint32_t count = storageTripCount();
  if (count != cachedCount) {
    cachedCount = count; nTrips = 0; lastEff = -1;
    double dist = 0, kwh = 0;
    float tmp[32];
    for (uint32_t i = count; i-- > 0 && nTrips < 32;) {
      TripRec r; uint32_t m;
      if (!storageReadTrip(i, r) || (r.flags & TRIP_CHARGE) || !tripMetres(r, m) || m < 1000) continue;
      const float net = ((float)r.whUsed - (float)r.whIn) / 1000.0f;
      if (net < 0.1f) continue;
      tmp[nTrips++] = m / net;                               // metres per kWh, newest first
      dist += m; kwh += net;
    }
    for (int i = 0; i < nTrips; i++) tv[i] = tmp[nTrips - 1 - i];  // oldest first
    wavg = kwh > 0 ? dist / kwh : -1;
    if (nTrips) lastEff = tv[nTrips - 1];
  }
  float shown[32];
  for (int i = 0; i < nTrips; i++) shown[i] = metresTo(tv[i]);
  const float avg = wavg > 0 ? metresTo(wavg) : -1;
  effLeft(lastEff > 0 ? metresTo(lastEff) : -1, "last trip",
          avg > 0 ? "avg " + String(avg, 1) : String("no trips yet"));
  effChart(shown, nTrips, avg, "1 bar = 1 trip", "Drive somewhere", "to see trips here");
}

// ---------- CHARGING (shown by itself while charging) ----------
static void drawCharge() {
  header("CHARGING");
  const float kw = chargeLive.kw;
  String big = String(kw, 1);
  text(&FreeSansBold24pt7b, 2, 66, big);
  text(&FreeSansBold12pt7b, 4 + textWidth(&FreeSansBold24pt7b, big), 66, "kW");
  text(&FreeSans9pt7b, 2, 104, kw < 2.0f ? "Level 1" : kw < 8.0f ? "Level 2" : "DC fast");
  // Time to 80% (or to 100% above 80%), from usable energy and current power.
  const float target = leaf.socPct < 80 ? 80 : 100;
  String eta = "--";
  if (kw > 0.5f && leaf.ah > 0) {
    float kwhNeeded = (target - leaf.socPct) / 100.0f * leaf.ah * PACK_NOMINAL_V / 1000.0f;
    int mins = (int)(kwhNeeded / kw * 60);
    eta = String(mins / 60) + ":" + (mins % 60 < 10 ? "0" : "") + String(mins % 60);
  }
  logBox(146, 22, 1, H - 24, "[divider 146]"); cv.drawFastVLine(146, 22, H - 24, 1);
  row(40,  152, W - 2, "SOC",  String(leaf.socPct, 0) + "%");
  row(63,  152, W - 2, "+kWh", String(chargeLive.whAdded / 1000.0f, 1));
  row(86,  152, W - 2, target == 80 ? "80%" : "100%", eta);
  row(109, 152, W - 2, "Pack", fresh(leaf.g4, leaf.g4At) ? fmtTemp(leaf.tMax) + tempUnit() : String("--"));
}

static void drawLink() {
  header("LINK");
  String dn = dongleName != "-" ? dongleName : settings.dongleName.length() ? settings.dongleName : String("none yet");
  row(38, 2, W - 2, "Dongle", dn.substring(0, 18));
  row(58, 2, W - 2, "Wi-Fi", netShortText());
  // The date and time now (in your date/clock format), or "not set".
  String now = "not set";
  if (clockValid()) { time_t t = clockNow(); struct tm lt; localtime_r(&t, &lt); now = fmtShortDate(lt) + " " + fmtClock(lt); }
  row(78, 2, W - 2, "Clock", now);
  uint32_t tot = storageTotalKB();
  row(98, 2, W - 2, "Log", String(storageTripCount()) + " trips, " + String(tot ? 100 * storageUsedKB() / tot : 0) + "% full");
  if (lastError.length()) {
    text(&FreeSansBold9pt7b, 2, 117, fitText(&FreeSansBold9pt7b, lastError, W - 4));
  } else {
    String age = lastReplyAt ? String((millis() - lastReplyAt) / 1000) + " s ago" : String("never");
    row(117, 2, W - 2, "Last reply", age);
  }
}

static void drawSetup() {
  text(&FreeSansBold12pt7b, 2, 22, "LeafDash setup");
  text(&FreeSans9pt7b, W - 2, 117, "EXIT: cancel", true);
  cv.drawFastHLine(0, 29, W, 1);
  text(&FreeSans9pt7b, 2, 50, "1. On your phone, join Wi-Fi:");
  const GFXfont* nf = textWidth(&FreeSansBold12pt7b, netStatus.apName) <= W - 4 ? &FreeSansBold12pt7b : &FreeSansBold9pt7b;
  text(nf, 2, 75, fitText(nf, netStatus.apName, W - 4));
  text(&FreeSans9pt7b, 2, 98, "2. If no page opens, visit:");
  text(&FreeSansBold9pt7b, 2, 117, "http://192.168.4.1");
}

// "Trip saved" confirmation, shown after the Park save. No trip numbers.
static void drawSaved() {
  // Check mark in a circle
  const int cx = 40, cy = 61;
  for (int r = 30; r >= 27; r--) cv.drawCircle(cx, cy, r, 1);
  for (int t = -2; t <= 2; t++) {
    cv.drawLine(cx - 15, cy + t, cx - 5, cy + 10 + t, 1);
    cv.drawLine(cx - 5, cy + 10 + t, cx + 16, cy - 12 + t, 1);
  }
  text(&FreeSansBold12pt7b, 84, 56, "Trip saved");
  text(&FreeSans9pt7b, 84, 82, "Safe to switch off");
}

// Power-on screen: the name, three step dots and one line telling the user
// what's happening or what to do. Changes only when the step changes.
static void stepDot(int cx, int cy, bool done) {
  if (done) cv.fillCircle(cx, cy, 5, 1);
  else { cv.drawCircle(cx, cy, 5, 1); cv.drawCircle(cx, cy, 4, 1); }
}

static void centered(const GFXfont* f, int y, const String& s) {
  text(f, (W - textWidth(f, s)) / 2, y, s);
}

static void drawStatus() {
  // Device name if one was set (setup page), else "LeafDash".
  const String title = settings.name.length() ? settings.name : String("LeafDash");
  const GFXfont* tf = textWidth(&FreeSansBold18pt7b, title) <= W - 4 ? &FreeSansBold18pt7b
                    : textWidth(&FreeSansBold12pt7b, title) <= W - 4 ? &FreeSansBold12pt7b : &FreeSansBold9pt7b;
  centered(tf, 54, fitText(tf, title, W - 4));

  // Three progress dots: connecting = 1, setting up = 2, loading data = 3.
  const int filled = linkState == LINK_SCAN ? 0 : linkState == LINK_CONNECT ? 1 : linkState == LINK_INIT ? 2 : 3;
  for (int k = 0; k < 3; k++) stepDot(W / 2 - 18 + 18 * k, 80, k < filled);

  // One line: what's happening, or what to do.
  String msg;
  const bool notFound = linkState == LINK_SCAN && lastError.indexOf("found") >= 0;
  switch (linkState) {
    case LINK_SCAN:
      if (notFound) {
        // Cycle through the likely causes, one short line at a time.
        static const char* hints[3] = { "Dongle not found", "Phone app connected to it?", "Press OK to pick a dongle" };
        msg = hints[scanCount % 3];
      }
      else msg = "Searching for dongle...";
      break;
    case LINK_CONNECT: msg = "Connecting to " + fitText(&FreeSans9pt7b, dongleName, 110) + (textWidth(&FreeSans9pt7b, dongleName) <= 110 ? "..." : ""); break;
    case LINK_INIT:    msg = "Setting up dongle..."; break;
    case LINK_RUN:     msg = carAnswering() ? "Connected to " + fitText(&FreeSans9pt7b, dongleName, 120) : String("Loading data..."); break;
  }
  centered(&FreeSans9pt7b, 110, fitText(&FreeSans9pt7b, msg, W - 4));
}

// Pick the dongle with the rotary switch. Shows what the last scan found.
static void drawPicker() {
  text(&FreeSansBold9pt7b, 2, 14, "Choose dongle");
  text(&FreeSans9pt7b, W - 2, 14, "OK: use", true);
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
  const int items = 1 + seenCount, rows = 5;
  if (pickSel >= items) pickSel = items - 1;
  int first = pickSel >= rows ? pickSel - rows + 1 : 0;
  for (int r = 0; r < rows && first + r < items; r++) {
    int i = first + r, y = 36 + r * 20;
    bool sel = i == pickSel;
    if (sel) { cv.fillRect(0, y - 15, W, 20, 1); cv.setTextColor(0); }
    if (i == 0) {
      text(&FreeSans9pt7b, 4, y, String(settings.dongleMac.length() ? "  " : "* ") + "Automatic (any OBD dongle)");
    } else {
      const SeenDevice& d = seenDevices[i - 1];
      bool saved = d.addr.equalsIgnoreCase(settings.dongleMac);
      const String sig = String(d.rssi) + (d.obd ? " OBD" : "");
      const int room = W - 4 - textWidth(&FreeSans9pt7b, sig) - 8 - 4;
      text(&FreeSans9pt7b, 4, y, fitText(&FreeSans9pt7b, String(saved ? "* " : "  ") + d.name, room));
      text(&FreeSans9pt7b, W - 4, y, sig, true);
    }
    cv.setTextColor(1);
  }
  if (seenCount == 0) text(&FreeSans9pt7b, 4, 56, "  scanning...");
}

// ---------- Settings menu ----------
// Main:        display settings, Health trend, Split trip (asks first),
//              Dongle, Tire positions, then the two Wi-Fi lines last (turn
//              up from the top to reach them: Done, Setup network, Wi-Fi
//              connection), Done
// Screens:     one line per card (On/Off), Back
// Main screen: one line per area (left upper, left lower, right 1-4), Back.
//              OK on an area edits it in place: the rotary cycles its value,
//              OK or EXIT keeps it.
static const char* CARD_NAMES[8] = { "Trip", "Battery", "Cells", "Tires", "Recent trips", "Health trend", "Efficiency", "Link" };
enum : int { ITEM_SCREENS, ITEM_MAIN, ITEM_TEMP, ITEM_DIST, ITEM_CLOCK, ITEM_TZ, ITEM_DATE, ITEM_CHARGE, ITEM_TREND,
             ITEM_SPLIT, ITEM_DONGLE, ITEM_TIRES, ITEM_ABOUT, ITEM_WIFI, ITEM_SETUP, ITEM_DONE, MAIN_ITEMS };

// One short line in the menu header for a few seconds after an action
// ("Trying Wi-Fi...", "Park first").
static const char* menuNote = "";
static uint32_t menuNoteAt = 0;
static void note(const char* s) { menuNote = s; menuNoteAt = millis(); }
static bool noteShowing() { return *menuNote && millis() - menuNoteAt < 4000; }

static int menuCount() {
  switch (menu) {
    case MENU_PAGES:  return 8 + 1;
    case MENU_SLOTS:  return SLOT_COUNT + 1;
    case MENU_TIRES:  return 5;                    // four wheels + Reset
    case MENU_TREND:  return 3;                    // shows, against, Back
    default:          return MAIN_ITEMS;
  }
}

static void menuItem(int i, String& label, String& value) {
  value = "";
  if (menu == MENU_PAGES) {
    if (i < 8) { label = CARD_NAMES[i]; value = (settings.cards & (1 << i)) ? "On" : "Off"; }
    else label = "Back";
    return;
  }

  if (menu == MENU_TREND) {
    if (i == 0) { label = "Shows"; value = TREND_Y_NAME[trendY()]; }
    else if (i == 1) { label = "Against"; value = TREND_X_NAME[trendX()]; }
    else label = "Back";
    return;
  }
  if (menu == MENU_SLOTS) {
    if (i < SLOT_COUNT) {
      label = slotName(i);
      value = metricMenu(settings.slots[i]);
      if (slotEdit && i == menuSel) value = "< " + value + " >";
    }
    else label = "Back";
    return;
  }
  switch (i) {
    case ITEM_SCREENS: label = "Screens"; value = ">"; break;
    case ITEM_MAIN: label = "Main screen"; value = ">"; break;
    case ITEM_TEMP: label = "Temperature"; value = settings.tempF ? "F" : "C"; break;
    case ITEM_DIST: label = "Distance";
      value = settings.distUnits == ODO_KM ? "km" : settings.distUnits == ODO_MI ? "mi" : String("car (") + (settings.carUnits == ODO_KM ? "km" : "mi") + ")"; break;
    case ITEM_CLOCK: label = "Clock"; value = settings.clock24 ? "24 hour" : "12 hour"; break;
    case ITEM_TZ: {
      label = "Time zone";
      const int k = tzIndex(settings.tz);
      value = k >= 0 ? TZ_CHOICES[k].name : "custom";
      break;
    }
    case ITEM_DATE: label = "Date"; value = settings.dateFmt == 1 ? "D/M/Y" : settings.dateFmt == 2 ? "Y-M-D" : "M/D/Y"; break;
    case ITEM_CHARGE: label = "Charging screen"; value = settings.chargeScreen ? "On" : "Off"; break;
    case ITEM_TREND: label = "Health trend"; value = String(trendY() == 0 ? "Ah" : TREND_Y_NAME[trendY()]) + "  >"; break;
    case ITEM_WIFI:
      label = "Wi-Fi connection";
      value = netStatus.staOn ? (netStatus.onHotspot ? "hotspot" : "home") : netJoining() ? "joining..." : "connect";
      break;
    case ITEM_SETUP: label = "Setup network"; value = ">"; break;
    case ITEM_DONGLE: label = "Dongle"; value = settings.dongleName.length() ? settings.dongleName.substring(0, 10) : String("auto"); break;
    case ITEM_TIRES: {
      label = "Tire positions";
      bool asCar = true;
      for (uint8_t w = 0; w < 4; w++) if (settings.tireMap[w] != w) asCar = false;
      value = asCar ? ">" : "swapped  >";
      break;
    }
    case ITEM_SPLIT: label = "Split trip"; value = ">"; break;
    case ITEM_ABOUT: label = "About"; value = String("v") + LEAFDASH_FW + "  >"; break;
    default: label = "Done"; break;
  }
}

// ---------- TIRE POSITIONS (MENU -> Tire positions) ----------
// The car picture from the TIRES page with live pressures. Turn the rotary to
// move between the wheels (and Reset), OK on one wheel, then OK on another:
// their pressures swap places. EXIT when done. Saved on every swap.
static uint8_t tireCur = 0;          // 0 FL, 1 FR, 2 RR, 3 RL, 4 Reset
static int8_t tirePick = -1;         // first wheel picked, -1 = none
static const char* tireNote = "";    // one-line feedback ("Swapped")

static void tireSwap(uint8_t a, uint8_t b) {
  settingsSwapTires(a, b);
  std::swap(leaf.psi[a], leaf.psi[b]);         // show the change right away
}

static void tireReset() {
  float raw[4];
  for (int w = 0; w < 4; w++) raw[settings.tireMap[w]] = leaf.psi[w];   // back to sensor order
  for (int w = 0; w < 4; w++) leaf.psi[w] = raw[w];
  settingsResetTires();
}

static void drawTirePositions() {
  text(&FreeSansBold9pt7b, 2, 14, "TIRE POSITIONS");
  text(&FreeSans9pt7b, W - 2, 14, "EXIT: done", true);
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
  const int cx = 125, cy = 62;
  cv.drawRoundRect(cx - 20, cy - 36, 40, 72, 9, 1);                // car, front at the top
  cv.drawFastHLine(cx - 14, cy - 18, 28, 1);                        // windshield
  // Value boxes: FL, FR, RR, RL (x of the box's left edge, baseline)
  static const int bx[4] = { 34, 158, 158, 34 }, by[4] = { 46, 46, 96, 96 };
  for (int w = 0; w < 4; w++) {
    const String v = leaf.psi[w] > 0 ? String(leaf.psi[w], 1) : String("--");
    const int x = bx[w], y = by[w], bw = 58, bh = 24;
    if (w == tirePick) { cv.fillRoundRect(x, y - 19, bw, bh, 4, 1); cv.setTextColor(0); }
    else if (w == tireCur) { cv.drawRoundRect(x, y - 19, bw, bh, 4, 1); cv.drawRoundRect(x + 1, y - 18, bw - 2, bh - 2, 3, 1); }
    text(&FreeSansBold12pt7b, x + (bw - textWidth(&FreeSansBold12pt7b, v)) / 2, y, v);
    cv.setTextColor(1);
  }
  // Bottom row: what to do next, and the Reset "button".
  const char* hint = tirePick >= 0 ? "Now pick its place" : *tireNote ? tireNote : "Pick a wheel to move";
  text(&FreeSans9pt7b, 2, 117, hint);
  const int rw = textWidth(&FreeSans9pt7b, "Reset") + 8;
  if (tireCur == 4) { cv.fillRoundRect(W - 2 - rw, 103, rw, 18, 4, 1); cv.setTextColor(0); }
  else cv.drawRoundRect(W - 2 - rw, 103, rw, 18, 4, 1);
  text(&FreeSans9pt7b, W - 6, 117, "Reset", true);
  cv.setTextColor(1);
}

static void tireKey(int pin) {
  switch (pin) {
    case KEY_DOWN: tireCur = (tireCur + 1) % 5; break;              // clockwise: FL, FR, RR, RL, Reset
    case KEY_UP:   tireCur = (tireCur + 4) % 5; break;
    case KEY_OK:
      tireNote = "";
      if (tireCur == 4) { tireReset(); tirePick = -1; tireNote = "Reset done"; }
      else if (tirePick < 0) tirePick = tireCur;
      else if (tirePick == tireCur) tirePick = -1;                  // same wheel again: cancel
      else { tireSwap(tirePick, tireCur); tirePick = -1; tireNote = "Swapped"; }
      break;
    default:                                                       // EXIT / MENU
      if (tirePick >= 0) tirePick = -1;                             // first EXIT cancels a pick
      else { menu = MENU_MAIN; menuSel = ITEM_TIRES; }
      break;
  }
}

// Setup network restarts the board into setup mode (its own Wi-Fi network for
// the settings page, Bluetooth off until you leave), so say so first and
// save the trip.
static void drawSetupConfirm() {
  text(&FreeSansBold9pt7b, 2, 14, "SETUP NETWORK");
  text(&FreeSans9pt7b, W - 2, 14, "OK: start", true);
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
  text(&FreeSans9pt7b, 2, 40, "Restarts with its own Wi-Fi,");
  text(&FreeSans9pt7b, 2, 58, "for settings from your phone.");
  if (tripLive.active) {
    text(&FreeSansBold9pt7b, 2, 80, "This trip is saved first.");
    text(&FreeSans9pt7b, 2, 98, "A new one starts after.");
  } else {
    text(&FreeSans9pt7b, 2, 80, "Trips and settings are kept.");
  }
  text(&FreeSans9pt7b, W - 2, 117, "EXIT: cancel", true);
}

// About: firmware version and build, display chip, memory, time running.
// "Dec  8 2026 17:40:12" (the compiler's __DATE__ __TIME__) -> "Dec 8 2026 17:40"
static String builtText() {
  const char* in = LEAFDASH_BUILT;
  char out[32]; size_t n = 0;
  for (size_t i = 0; in[i] && n < sizeof out - 1; i++)
    if (!(in[i] == ' ' && n && out[n - 1] == ' ')) out[n++] = in[i];   // "Dec  8" -> "Dec 8"
  if (n > 3) n -= 3;                                                    // drop ":ss"
  out[n] = 0;
  return out;
}
static void drawAbout() {
  text(&FreeSansBold9pt7b, 2, 14, "ABOUT");
  text(&FreeSans9pt7b, W - 2, 14, "EXIT: back", true);
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
  const uint32_t up = millis() / 60000;
  row(38,  2, W - 2, "Firmware", String(LEAFDASH_FW) + ", " + LEAFDASH_GIT);
  row(58,  2, W - 2, "Built", builtText());
  row(78,  2, W - 2, "Display", String("CrowPanel, ") + epd::name());
  row(98,  2, W - 2, "Free memory", String(ESP.getFreeHeap() / 1024) + " KB");
  row(117, 2, W - 2, "Running", String(up / 60) + " h " + String(up % 60) + " min");
}

// Split trip: end and save this trip here, a new one starts right away.
static void drawSplitConfirm() {
  text(&FreeSansBold9pt7b, 2, 14, "SPLIT TRIP");
  text(&FreeSans9pt7b, W - 2, 14, "OK: split", true);
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
  text(&FreeSans9pt7b, 2, 40, "Ends and saves this trip here.");
  text(&FreeSans9pt7b, 2, 58, "A new trip starts right away.");
  const String so = tripLive.distanceKnown ? fmtDist(metresTo(tripLive.distanceM)) + " " + distName() : String("--");
  row(82, 2, W - 2, "This trip so far", so);
  text(&FreeSans9pt7b, W - 2, 117, "EXIT: cancel", true);
}

// Full-screen message, drawn right away (before a restart).
static void showNow(const char* line1, const char* line2) {
  cv.fillScreen(0); cv.setTextColor(1);
  text(&FreeSansBold12pt7b, 2, 52, line1);
  if (*line2) text(&FreeSans9pt7b, 2, 80, line2);
  canvasToPanel();
  for (uint32_t t0 = millis(); !epd::poll() && millis() - t0 < 5000;) delay(10);
  epd::show(true);
  for (uint32_t t0 = millis(); epd::busy() && millis() - t0 < 5000;) delay(10);
}

// Save the trip (if any), then restart into setup.
static void startSetup() {
  const bool hadTrip = tripLive.active;
  if (hadTrip) tripEnd("setup network");
  showNow("Starting setup...", hadTrip ? "Trip saved." : "");
  settingsRequestSetup();
}

static void drawMenu() {
  if (menu == MENU_TIRES) { drawTirePositions(); return; }
  if (menu == MENU_SETUP) { drawSetupConfirm(); return; }
  if (menu == MENU_SPLIT) { drawSplitConfirm(); return; }
  if (menu == MENU_ABOUT) { drawAbout(); return; }
  text(&FreeSansBold9pt7b, 2, 14, menu == MENU_PAGES ? "SCREENS" : menu == MENU_SLOTS ? "MAIN SCREEN" : menu == MENU_TREND ? "HEALTH TREND" : "SETTINGS");
  text(&FreeSans9pt7b, W - 2, 14, noteShowing() ? menuNote : slotEdit ? "turn, then OK" : menu == MENU_SLOTS ? "OK: edit" : "OK: change", true);
  logBox(0, 19, W, 1, "[header line]"); cv.drawFastHLine(0, 19, W, 1);
  const int items = menuCount(), rows = 5;
  if (menuSel >= items) menuSel = items - 1;
  const int first = menuSel >= rows ? menuSel - rows + 1 : 0;
  for (int r = 0; r < rows && first + r < items; r++) {
    const int i = first + r, y = 36 + r * 20;
    String label, value;
    menuItem(i, label, value);
    // Selected row: inverted. Row being edited: outlined, so the arrows stand out.
    if (i == menuSel && slotEdit) { cv.drawRect(0, y - 15, W, 20, 1); cv.drawRect(1, y - 14, W - 2, 18, 1); }
    else if (i == menuSel) { cv.fillRect(0, y - 15, W, 20, 1); cv.setTextColor(0); }
    text(&FreeSans9pt7b, 6, y, label);
    text(&FreeSansBold9pt7b, W - 6, y, value, true);
    cv.setTextColor(1);
  }
  if (first + rows < items) cv.fillTriangle(W / 2 - 4, H - 4, W / 2 + 4, H - 4, W / 2, H - 1, 1);   // more below
}

static void openPicker();

static void menuActivate() {
  if (menu == MENU_PAGES) {
    if (menuSel < 8) { settings.cards ^= (1 << menuSel); settingsSave(); if (!pageOn(page)) page = PAGE_MAIN; }
    else { menu = MENU_MAIN; menuSel = ITEM_SCREENS; }
    return;
  }
  if (menu == MENU_TREND) {
    if (menuSel == 0) setTrend((trendY() + 1) % 3, trendX());
    else if (menuSel == 1) setTrend(trendY(), (trendX() + 1) % 3);
    else { menu = MENU_MAIN; menuSel = ITEM_TREND; }
    return;
  }
  if (menu == MENU_SLOTS) {
    if (menuSel < SLOT_COUNT) slotEdit = true;          // start editing this area in place
    else { menu = MENU_MAIN; menuSel = ITEM_MAIN; }
    return;
  }
  switch (menuSel) {
    case ITEM_SCREENS: menu = MENU_PAGES; menuSel = 0; break;
    case ITEM_MAIN: menu = MENU_SLOTS; menuSel = 0; break;
    case ITEM_TEMP: settings.tempF = !settings.tempF; settingsSave(); break;
    case ITEM_DIST: settings.distUnits = (settings.distUnits + 1) % 3; settingsSave(); break;   // car, km, mi
    case ITEM_CLOCK: settings.clock24 = !settings.clock24; settingsSave(); break;
    case ITEM_TZ: {                                       // next zone in the list
      const int k = tzIndex(settings.tz);
      settings.tz = TZ_CHOICES[(k + 1) % TZ_COUNT].posix;
      settingsSave();
      settingsApplyTimezone();
      break;
    }
    case ITEM_DATE: settings.dateFmt = (settings.dateFmt + 1) % 3; settingsSave(); break;
    case ITEM_CHARGE: settings.chargeScreen = !settings.chargeScreen; settingsSave(); break;
    case ITEM_TREND: menu = MENU_TREND; menuSel = 0; break;
    case ITEM_WIFI:
      if (netStatus.staOn) note("Already connected");
      else { netRetry(); note("Connecting..."); }
      break;
    case ITEM_SETUP:
      if (tripLive.moving) note("Park first");
      else menu = MENU_SETUP;
      break;
    case ITEM_DONGLE: menu = MENU_NONE; openPicker(); break;
    case ITEM_TIRES: menu = MENU_TIRES; tireCur = 0; tirePick = -1; tireNote = ""; break;
    case ITEM_ABOUT: menu = MENU_ABOUT; break;
    case ITEM_SPLIT:
      if (!tripLive.active) note("No trip running");
      else if (tripLive.moving) note("Park first");
      else menu = MENU_SPLIT;
      break;
    default: menu = MENU_NONE; break;
  }
}

static void render(Mode mode) {
  cv.fillScreen(0);
  cv.setTextColor(1);
  cv.setTextWrap(false);
  if (mode == MODE_SETUP) drawSetup();
  else if (mode == MODE_SAVED) drawSaved();
  else if (mode == MODE_STATUS) drawStatus();
  else if (mode == MODE_PICKER) drawPicker();
  else if (mode == MODE_MENU) drawMenu();
  else if (mode == MODE_CHARGE) drawCharge();
  else switch (page) {
    case PAGE_MAIN:   drawMain();      break;
    case PAGE_TRIP:   drawTrip();      break;
    case PAGE_DETAIL: drawDetail();    break;
    case PAGE_CELLS:  drawCells();     break;
    case PAGE_TIRES:  drawTires();     break;
    case PAGE_TRIPS:  drawTrips();     break;
    case PAGE_TREND:  drawTrend();     break;
    case PAGE_EFF:    drawEffPage();   break;
    case PAGE_LINK:   drawLink();      break;
  }
  canvasToPanel();
}

// =====================================================================
// Buttons (active LOW)
// =====================================================================
struct Key { int pin; bool level; uint32_t edgeAt; };
static Key keys[] = { { KEY_MENU, HIGH, 0 }, { KEY_EXIT, HIGH, 0 }, { KEY_UP, HIGH, 0 },
                      { KEY_DOWN, HIGH, 0 }, { KEY_OK, HIGH, 0 } };

static void openPicker() {
  if (tripLive.active) return;               // not while a trip is running
  pickerActive = true;
  pickSel = 0;
  for (int i = 0; i < seenCount; i++)        // start on the current choice
    if (seenDevices[i].addr.equalsIgnoreCase(settings.dongleMac)) pickSel = i + 1;
}

// Buttons:
//   rotary up / down   previous / next screen (in menus: move)
//   rotary press (OK)  full refresh (in menus: change / open)
//   MENU               settings menu (hold 5 s: setup network)
//   EXIT               back (outside menus: full refresh)
static void onPress(int pin) {
  Mode m = currentMode();
  if (m == MODE_SETUP) {
    // Leave setup without saving: restart normally (the setup request was
    // already cleared at boot). Saving on the web page restarts by itself.
    if (pin == KEY_EXIT || pin == KEY_MENU) {
      showNow("Leaving setup...", "");
      ESP.restart();
    }
    return;
  }
  if (m == MODE_PICKER) {
    const int items = 1 + seenCount;
    switch (pin) {
      case KEY_UP:   pickSel = pickSel ? pickSel - 1 : items - 1; break;
      case KEY_DOWN: pickSel = (pickSel + 1) % items; break;
      case KEY_OK:
        if (pickSel == 0) chooseDongle("", "");
        else chooseDongle(seenDevices[pickSel - 1].addr, seenDevices[pickSel - 1].name);
        break;
      case KEY_EXIT: case KEY_MENU: pickerActive = false; break;
    }
    return;
  }
  if (m == MODE_MENU && slotEdit) {
    // Editing a main-screen area: the rotary cycles what it shows.
    uint8_t& v = settings.slots[menuSel];
    switch (pin) {
      case KEY_DOWN: v = metricNext(v, +1); break;
      case KEY_UP:   v = metricNext(v, -1); break;
      default:       slotEdit = false; settingsSave(); break;   // OK / EXIT / MENU: keep it
    }
    return;
  }
  if (m == MODE_MENU && menu == MENU_TIRES) { tireKey(pin); return; }
  if (m == MODE_MENU && menu == MENU_SETUP) {
    if (pin == KEY_OK) startSetup();
    else if (pin == KEY_EXIT || pin == KEY_MENU) { menu = MENU_MAIN; menuSel = ITEM_SETUP; }
    return;
  }
  if (m == MODE_MENU && menu == MENU_ABOUT) { menu = MENU_MAIN; menuSel = ITEM_ABOUT; return; }   // any key: back
  if (m == MODE_MENU && menu == MENU_SPLIT) {
    if (pin == KEY_OK) {
      menu = MENU_NONE;
      if (tripLive.active && !tripLive.moving) tripNew();   // re-checked: may have shifted out of Park meanwhile
    }
    else if (pin == KEY_EXIT || pin == KEY_MENU) { menu = MENU_MAIN; menuSel = ITEM_SPLIT; }
    return;
  }
  if (m == MODE_MENU) {
    const int items = menuCount();
    switch (pin) {
      case KEY_UP:   menuSel = menuSel ? menuSel - 1 : items - 1; break;
      case KEY_DOWN: menuSel = (menuSel + 1) % items; break;
      case KEY_OK:   menuActivate(); break;
      case KEY_EXIT: case KEY_MENU:
        if (menu == MENU_SLOTS) { menu = MENU_MAIN; menuSel = ITEM_MAIN; }
        else if (menu == MENU_PAGES) { menu = MENU_MAIN; menuSel = ITEM_SCREENS; }
        else if (menu == MENU_TREND) { menu = MENU_MAIN; menuSel = ITEM_TREND; }
        else menu = MENU_NONE;
        break;
    }
    return;
  }
  if (pin == KEY_MENU) { menu = MENU_MAIN; menuSel = 0; return; }
  if (m == MODE_STATUS) {
    if (pin == KEY_OK) openPicker();
    else if (pin == KEY_UP || pin == KEY_DOWN) { statusShown = false; wakeUntil = millis() + WAKE_MS; }   // browse the screens
    return;
  }
  // EXIT (back): from any card, back to the main LEAF screen. On the main
  // screen with no live connection: the connection screen (shows what the
  // link is doing; OK there picks a dongle). Connected: stay on main (and
  // do a full refresh, which clears ghosting).
  if (pin == KEY_EXIT) {
    forceFull = true;
    if (page != PAGE_MAIN) { page = PAGE_MAIN; wakeUntil = millis() + WAKE_MS; return; }
    if (!carAnswering() && !tripLive.moving) { statusShown = true; wakeUntil = 0; return; }
    wakeUntil = millis() + WAKE_MS;
    return;
  }
  if (m != MODE_DATA) { wakeUntil = millis() + WAKE_MS; return; }   // first press just wakes the pages
  wakeUntil = millis() + WAKE_MS;
  switch (pin) {
    case KEY_DOWN: stepPage(+1); break;
    case KEY_UP:   stepPage(-1); break;
    case KEY_OK: forceFull = true; break;                   // clear ghosting
  }
}

static void readKeys() {
  for (Key& k : keys) {
    bool l = digitalRead(k.pin);
    if (l != k.level && millis() - k.edgeAt > 40) {
      k.edgeAt = millis();
      k.level = l;
      if (l == LOW) onPress(k.pin);
    }
    // Hold MENU for 5 s: restart as the setup network (trip saved
    // first). Not while driving: setup switches Bluetooth off.
    if (k.pin == KEY_MENU && k.level == LOW && millis() - k.edgeAt > 5000 && !netSetupMode() && !tripLive.moving)
      startSetup();
  }
}

// =====================================================================
// UI entry points
// =====================================================================
void uiBegin() {
  for (Key& k : keys) pinMode(k.pin, INPUT_PULLUP);
  epd::begin();
  // No drawing at power-on: the glass keeps the last picture ("Trip saved")
  // until the car answers and live data replaces it.
}

void uiService() {
  static uint32_t lastRender = 0;
  static Mode lastMode = MODE_SETUP;            // anything but the first real mode
  static bool first = true;
  readKeys();
  if (!epd::poll()) return;                     // a refresh is still running
  Mode mode = currentMode();
  if (mode != lastMode) {                       // full refresh: no ghost of old numbers
    if (!(first && mode == MODE_SETUP)) forceFull = true;
    lastMode = mode;
  }
  first = false;
  if (forceFull || millis() - lastRender >= 300) {
    lastRender = millis();
    advanceBeat();
    render(mode);
    epd::show(forceFull, (mode == MODE_PICKER || mode == MODE_MENU) ? 300 : EPD_MIN_UPDATE_MS);   // menus: keep it snappy
    forceFull = false;
  }
}

#endif  // BOARD_CROWPANEL_213
