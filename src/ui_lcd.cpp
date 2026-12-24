// LeafDash UI for the Waveshare ESP32-C6-Touch-LCD-1.47: 172x320 color LCD
// (JD9853), touch (AXS5106L), one BOOT button.
//
// Pins, the JD9853 start-up sequence and the touch data layout come from
// Waveshare's docs page and their demo code (01_gfx_helloworld and
// esp_lcd_touch_axs5106l in github.com/waveshareteam/ESP32-C6-Touch-LCD-1.47).
//
// Tap the right side for the next page, the left side for the previous one.
// Hold a finger or the BOOT button for 5 s for the setup network.
#include "config.h"
#if BOARD_WAVESHARE_C6_147
#include "shared.h"
#include <SPI.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include "trip.h"
#include "net.h"
#include "units.h"
#include "storage.h"
#include "clock.h"
#include "metrics.h"
#include "lcd_fonts.h"
#ifdef UI_TEST
#include "ui_testlog.h"
#else
static inline void logBox(int, int, int, int, const char*) {}
#endif

// =====================================================================
// Screen and touch hardware
// =====================================================================
namespace lcd {
static const int PIN_SCK = 1, PIN_MOSI = 2, PIN_CS = 14, PIN_DC = 15, PIN_RST = 22, PIN_BL = 23;
static const int PIN_SD_CS = 4;            // memory card, on the same SPI wires: kept off
static const int PIN_SDA = 18, PIN_SCL = 19, PIN_TP_RST = 20, PIN_TP_INT = 21;
static const int PANEL_W = 172, PANEL_H = 320;
static const int COL_OFFSET = 34;          // the glass is the middle 172 of the chip's 240 columns
static const uint8_t TOUCH_ADDR = 0x63;

static SPISettings spiCfg(40000000, MSBFIRST, SPI_MODE0);

// Start-up sequence: command, number of data bytes, data.
static const uint8_t INIT[] = {
  0xDF, 2, 0x98, 0x53,
  0xB2, 1, 0x23,
  0xB7, 4, 0x00, 0x47, 0x00, 0x6F,
  0xBB, 6, 0x1C, 0x1A, 0x55, 0x73, 0x63, 0xF0,
  0xC0, 2, 0x44, 0xA4,
  0xC1, 1, 0x16,
  0xC3, 8, 0x7D, 0x07, 0x14, 0x06, 0xCF, 0x71, 0x72, 0x77,
  0xC4, 12, 0x00, 0x00, 0xA0, 0x79, 0x0B, 0x0A, 0x16, 0x79, 0x0B, 0x0A, 0x16, 0x82,
  0xC8, 32, 0x3F, 0x32, 0x29, 0x29, 0x27, 0x2B, 0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0D, 0x04, 0x00,
            0x3F, 0x32, 0x29, 0x29, 0x27, 0x2B, 0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0D, 0x04, 0x00,
  0xD0, 5, 0x04, 0x06, 0x6B, 0x0F, 0x00,
  0xD7, 2, 0x00, 0x30,
  0xE6, 1, 0x14,
  0xDE, 1, 0x01,
  0xB7, 5, 0x03, 0x13, 0xEF, 0x35, 0x35,
  0xC1, 3, 0x14, 0x15, 0xC0,
  0xC2, 2, 0x06, 0x3A,
  0xC4, 2, 0x72, 0x12,
  0xBE, 1, 0x00,
  0xDE, 1, 0x02,
  0xE5, 3, 0x00, 0x02, 0x00,
  0xE5, 3, 0x01, 0x02, 0x00,
  0xDE, 1, 0x00,
  0x35, 1, 0x00,
  0x3A, 1, 0x05,                           // 16-bit color
  0xDE, 1, 0x02,
  0xE5, 3, 0x00, 0x02, 0x00,
  0xDE, 1, 0x00,
  0x21, 0,                                 // this panel needs its colors inverted
};

static void command(uint8_t c, const uint8_t* d, size_t n) {   // inside a transaction
  digitalWrite(PIN_DC, LOW);
  SPI.transfer(c);
  digitalWrite(PIN_DC, HIGH);
  while (n--) SPI.transfer(*d++);
}

static void send(uint8_t c, const uint8_t* d = nullptr, size_t n = 0) {
  SPI.beginTransaction(spiCfg);
  digitalWrite(PIN_CS, LOW);
  command(c, d, n);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

// rot: 0 portrait, 1 landscape, 2 portrait and 3 landscape turned around.
static void begin(uint8_t rot) {
  pinMode(PIN_SD_CS, OUTPUT); digitalWrite(PIN_SD_CS, HIGH);
  pinMode(PIN_BL, OUTPUT);    digitalWrite(PIN_BL, LOW);     // dark until the first picture is there
  pinMode(PIN_CS, OUTPUT);    digitalWrite(PIN_CS, HIGH);
  pinMode(PIN_DC, OUTPUT);
  SPI.begin(PIN_SCK, -1, PIN_MOSI, -1);
  pinMode(PIN_RST, OUTPUT);
  digitalWrite(PIN_RST, HIGH); delay(10);
  digitalWrite(PIN_RST, LOW);  delay(20);
  digitalWrite(PIN_RST, HIGH); delay(120);
  send(0x11); delay(120);                                    // wake up
  for (size_t i = 0; i < sizeof INIT; i += 2 + INIT[i + 1]) send(INIT[i], INIT + i + 2, INIT[i + 1]);
  static const uint8_t MADCTL[4] = { 0x00, 0x60, 0xC0, 0xA0 };
  send(0x36, &MADCTL[rot & 3], 1);
  delay(10);
  send(0x29);                                                // picture on
}

// Send the canvas (one palette number per pixel).
static void show(const uint8_t* px, int w, int h, const uint16_t* colors) {
  const int x0 = w < h ? COL_OFFSET : 0, y0 = w < h ? 0 : COL_OFFSET, x1 = x0 + w - 1, y1 = y0 + h - 1;
  const uint8_t cols[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
  const uint8_t rows[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
  static uint8_t line[PANEL_H * 2];
  SPI.beginTransaction(spiCfg);
  digitalWrite(PIN_CS, LOW);
  command(0x2A, cols, 4);
  command(0x2B, rows, 4);
  command(0x2C, nullptr, 0);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const uint16_t c = colors[*px++];
      line[2 * x] = c >> 8; line[2 * x + 1] = c & 0xFF;
    }
    SPI.writeBytes(line, w * 2);
  }
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

static volatile bool touchEvent = false;
static void IRAM_ATTR onTouch() { touchEvent = true; }

static void touchBegin() {
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, LOW);  delay(200);
  digitalWrite(PIN_TP_RST, HIGH); delay(300);
  pinMode(PIN_TP_INT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_TP_INT), onTouch, FALLING);
}

// Finger on the glass? x, y in the panel's own portrait coordinates.
static bool touchRead(int& x, int& y) {
  uint8_t d[6];
  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write((uint8_t)0x01);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(TOUCH_ADDR, (uint8_t)sizeof d) != sizeof d) return false;
  for (uint8_t& b : d) b = Wire.read();
  if (d[1] == 0 || d[1] > 5) return false;                   // number of fingers
  x = ((d[2] & 0x0F) << 8) | d[3];
  y = ((d[4] & 0x0F) << 8) | d[5];
  return true;
}
}  // namespace lcd

// =====================================================================
// Drawing helpers
// =====================================================================
// A pixel is a color (high 4 bits) and how solid it is (low 4 bits, 15 = full),
// so letters get smooth edges. Everything sits on black.
enum Color : uint8_t { BLACK = 0x0F, WHITE = 0x1F, GREY = 0x2F, DARK = 0x3F, BLUE = 0x4F, GREEN = 0x5F, AMBER = 0x6F, RED = 0x7F };
static uint16_t palette[128];
static void makePalette() {
  static const uint8_t RGB[8][3] = { { 0, 0, 0 }, { 255, 255, 255 }, { 150, 165, 172 }, { 48, 58, 64 },
                                     { 90, 150, 255 }, { 50, 205, 140 }, { 255, 180, 40 }, { 255, 85, 75 } };
  for (int i = 0; i < 128; i++) {
    const uint8_t* c = RGB[i >> 4];
    const int k = i & 15;
    palette[i] = ((c[0] * k / 15 & 0xF8) << 8) | ((c[1] * k / 15 & 0xFC) << 3) | (c[2] * k / 15 >> 3);
  }
}

// One byte per pixel (55 KB). 16-bit color would take 110 KB, too much next
// to Wi-Fi and Bluetooth.
static GFXcanvas8* cv = nullptr;
static int W = 320, H = 172;
static bool landscape() { return W > H; }
static uint8_t panelRotation() {           // setting -> lcd::begin()
  static const uint8_t R[4] = { 1, 0, 3, 2 };
  return R[settings.screenRot & 3];
}

typedef const LcdFont* Font;
static Font const LABEL = &FONT_LABEL, SMALL = &FONT_SMALL, MEDIUM = &FONT_MEDIUM, LARGE = &FONT_LARGE, GIANT = &FONT_HUGE;

static const LcdGlyph& glyph(Font f, char c) { return f->glyphs[c >= 32 && c < 127 ? c - 32 : '?' - 32]; }

static int textWidth(Font f, const String& s) {
  int w = 0;
  for (size_t i = 0; i < s.length(); i++) w += glyph(f, s[i]).advance;
  return w;
}

// x = left edge, y = baseline.
static void text(Font f, int x, int y, const String& s, uint8_t color = WHITE) {
  uint8_t* out = cv->getBuffer();
  int top = H, bottom = 0;
  const int x0 = x;
  for (size_t i = 0; i < s.length(); i++) {
    const LcdGlyph& g = glyph(f, s[i]);
    const uint8_t* p = f->pixels + g.at;
    for (int n = 0; n < g.w * g.h; n++) {
      const uint8_t a = n & 1 ? p[n >> 1] & 15 : p[n >> 1] >> 4;
      const int cx = x + g.x + n % g.w, py = y + g.y + n / g.w;
      if (a && cx >= 0 && cx < W && py >= 0 && py < H) out[py * W + cx] = (color & 0xF0) | a;
    }
    if (g.h) { top = std::min(top, y + g.y); bottom = std::max(bottom, y + g.y + g.h); }
    x += g.advance;
  }
  if (bottom > top) logBox(x0, top, x - x0, bottom - top, s.c_str());
}
static void textRight(Font f, int xr, int y, const String& s, uint8_t color = WHITE) { text(f, xr - textWidth(f, s), y, s, color); }

#ifdef UI_TEST
static std::string g_cutText;              // some text didn't fit and lost its end
#endif
static String fitText(Font f, String s, int room) {
#ifdef UI_TEST
  if (textWidth(f, s) > room) g_cutText = s.c_str();
#endif
  while (s.length() && textWidth(f, s) > room) {
    s.remove(s.length() - 1);
  }
  return s;
}
// Centered, in the largest of the given fonts that fits.
static void centered(int y, const String& s, Font big, uint8_t color = WHITE) {
  static Font const SIZES[] = { GIANT, LARGE, MEDIUM, SMALL };
  Font f = big;
  if (big != LABEL) for (Font g : SIZES) { f = g; if ((g == big || textWidth(big, "0") > textWidth(g, "0")) && textWidth(g, s) <= W - 8) break; }
  const String t = fitText(f, s, W - 4);
  text(f, (W - textWidth(f, t)) / 2, y, t, color);
}

// A device or network name: on two lines if it's too long for one.
static void centeredName(int y, const String& s, Font big) {
  const int len = s.length();
  if (textWidth(SMALL, s) <= W - 8) { centered(y, s, big); return; }
  int cut = 0;                             // last space that leaves a first line that fits
  for (int i = 1; i < len; i++) if (s[i] == ' ' && textWidth(SMALL, s.substring(0, i)) <= W - 8) cut = i;
  int skip = 1;
  if (!cut) { cut = len / 2; skip = 0; }
  centered(y - 9, s.substring(0, cut), SMALL);
  centered(y + 9, s.substring(cut + skip, len), SMALL);
}

// Label on the left, value on the right; the value shrinks if it must.
static void row(int y, int xl, int xr, const String& label, const String& value, uint8_t color = WHITE) {
  text(LABEL, xl, y, label, GREY);
  const int room = xr - xl - textWidth(LABEL, label) - 6;
  Font f = textWidth(MEDIUM, value) <= room ? MEDIUM : textWidth(SMALL, value) <= room ? SMALL : LABEL;
  textRight(f, xr, y, fitText(f, value, room), color);
}

// Same dots as the other screens: one steps along with each fresh reading.
static void header(const char* title) {
  static uint8_t beat = 0;
  static uint32_t beatAt = 0;
  text(SMALL, 4, 16, title, GREY);
  if (leaf.g1 && millis() - leaf.g1At < 5000 && linkState == LINK_RUN) {
    if (leaf.g1At != beatAt) { beatAt = leaf.g1At; beat = (beat + 1) & 3; }
    for (int k = 0; k < 4; k++) cv->fillCircle(W - 8 - 11 * (3 - k), 10, 3, k == beat ? GREEN : DARK);
    logBox(W - 45, 6, 41, 9, "[dots]");
  } else {
    textRight(LABEL, W - 4, 16, linkState == LINK_RUN ? "no data" : linkText(), AMBER);
  }
  cv->drawFastHLine(0, 23, W, DARK);
  logBox(0, 23, W, 4, "[header line]");
}

// Power out of the battery to the right (amber), into it to the left (green).
static void powerBar(int x, int y, int w) {
  const bool ok = fresh(leaf.g2, leaf.g2At) && leaf.packV > 0 && fresh(leaf.g1, leaf.g1At);
  const float kw = ok ? livePowerKw() : 0;
  const int zero = x + w / 3, right = x + w - zero, left = w / 3;
  cv->fillRect(x, y, w, 8, DARK);
  if (kw > 0) cv->fillRect(zero, y, std::min(right, (int)lroundf(kw / 80 * right)), 8, AMBER);
  if (kw < 0) { const int n = std::min(left, (int)lroundf(-kw / 30 * left)); cv->fillRect(zero - n, y, n, 8, GREEN); }
  cv->drawFastVLine(zero, y - 2, 12, WHITE);
  logBox(x, y - 2, w, 12, "[power]");
  text(SMALL, x, y + 26, ok ? String((int)lroundf(kw)) + " kW" : String("-- kW"));
}

// =====================================================================
// Pages
// =====================================================================
enum Page : uint8_t { PAGE_MAIN, PAGE_TRIP, PAGE_HEALTH, PAGE_CELLS, PAGE_LINK, PAGE_COUNT };
static uint8_t page = PAGE_MAIN;
static const uint16_t PAGE_CARD[PAGE_COUNT] = { 0, CARD_TRIP, CARD_BATTERY, CARD_CELLS, CARD_LINK };

static void stepPage(int dir) {            // skips pages turned off in settings
  for (int k = 0; k < PAGE_COUNT; k++) {
    page = (page + PAGE_COUNT + dir) % PAGE_COUNT;
    if (page == PAGE_MAIN || (settings.cards & PAGE_CARD[page])) return;
  }
}

// The six areas picked in settings: two on the left (or on top), four rows.
static void drawMain() {
  header("LEAF");
  const int colW = landscape() ? 172 : W;
  String v, unit, suffix;
  uint8_t id = settings.slots[SLOT_BIG];
  if (id != M_BLANK) {
    metricValue(id, v, unit, suffix);
    String u = unit.length() ? unit : String(metricShort(id));
    Font f = GIANT;
    if (textWidth(f, v) + 6 + textWidth(MEDIUM, u) > colW - 8) f = LARGE;
    if (textWidth(f, v) + 6 + textWidth(MEDIUM, u) > colW - 8) u = "";
    text(f, 6, 80, v);
    text(MEDIUM, 12 + textWidth(f, v), 80, u, GREY);
  }
  id = settings.slots[SLOT_SMALL];
  if (id != M_BLANK) {
    metricValue(id, v, unit, suffix);
    const int x = 12 + textWidth(MEDIUM, v);
    if (x + textWidth(LABEL, suffix) > colW - 4) suffix = unit;
    text(MEDIUM, 6, 111, v);
    text(LABEL, x, 111, fitText(LABEL, suffix, colW - 4 - x), GREY);
  }
  const int x0 = landscape() ? 184 : 6, y0 = landscape() ? 50 : 150, pitch = landscape() ? 36 : 32;
  if (landscape()) cv->drawFastVLine(177, 30, H - 36, DARK);
  else cv->drawFastHLine(6, 122, W - 12, DARK);
  for (int r = 0; r < 4; r++) {
    id = settings.slots[SLOT_ROW1 + r];
    if (id == M_BLANK) continue;
    const bool ok = metricValue(id, v, unit, suffix);
    const int room = W - 6 - x0 - textWidth(LABEL, metricShort(id)) - 6;
    if (ok && unit.length() && textWidth(SMALL, v + unit) <= room) v += unit;
    row(y0 + pitch * r, x0, W - 6, metricShort(id), v);
  }
  if (landscape()) powerBar(6, 132, 160); else powerBar(6, 272, W - 12);
}

struct Line { const char* label; String value; };
static void drawLines(const Line* l, int n) {
  const int pitch = (H - 30) / n;
  for (int i = 0; i < n; i++) {
    const int y = 24 + pitch * i + pitch / 2 + 8;
    if (!landscape() && textWidth(LABEL, l[i].label) + 6 + textWidth(SMALL, l[i].value) > W - 12) {
      text(LABEL, 6, y - 11, l[i].label, GREY);                 // long value (Wi-Fi address): on its own line
      row(y + 11, 0, W - 6, "", l[i].value);
    } else row(y, 6, W - 6, l[i].label, l[i].value);
  }
}

static void drawHealth() {
  header("BATTERY");
  const bool g1 = fresh(leaf.g1, leaf.g1At), g4 = fresh(leaf.g4, leaf.g4At);
  const Line l[] = {
    { "SOH", val(g1, String(leaf.sohPct, 2) + "%") },        // the battery's own SOH once read, else Ah / new Ah
    { "Hx", val(g1, String(leaf.hxPct, 2) + "%") },
    { "Capacity", val(g1, String(leaf.ah, 2) + "Ah") },
    { "Temp", val(g4, fmtTemp(leaf.tMin) + "-" + fmtTemp(leaf.tMax) + tempUnit()) },
    { "12V", val(g1 && leaf.v12 > 0, String(leaf.v12, 2) + "V") },
  };
  drawLines(l, 5);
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
    const uint32_t n = storageTripCount();
    if (!n || !storageReadTrip(n - 1, r)) { centered(H / 2 + 8, "No trips yet", MEDIUM); return; }
    uint32_t m;
    distOk = tripMetres(r, m); dist = metresTo(m);
    kwh = ((float)r.whUsed - (float)r.whIn) / 1000.0f; soc = (r.socStart - (int)r.socEnd) / 100.0f;
    mins = r.durationS / 60;
  }
  const String u = distName();
  const Line l[] = {
    { "Distance", val(distOk, fmtDist(dist) + " " + u) },
    { "Energy", String(kwh, 1) + " kWh" },
    { "Eff", val(distOk && kwh > 0.05f, String(dist / kwh, 1) + " " + u + "/kWh") },
    { "Charge used", String(soc, 1) + "%" },
    { "Time", String((unsigned)(mins / 60)) + "h " + String((unsigned)(mins % 60)) + "m" },
  };
  drawLines(l, 5);
}

// All 96 cells as bars, stretched between the lowest and highest. Two rows of
// 48 in portrait. The lowest cell is red.
static void drawCells() {
  header("CELLS");
  const bool g2 = fresh(leaf.g2, leaf.g2At) && leaf.cellMax > 0;
  const int rows = landscape() ? 1 : 2, per = 96 / rows, bh = landscape() ? 76 : 88, gap = 10;
  const int x0 = (W - per * 3) / 2;
  int low = 0;
  for (int i = 1; i < 96; i++) if (leaf.cells[i] && (!leaf.cells[low] || leaf.cells[i] < leaf.cells[low])) low = i;
  for (int i = 0; g2 && i < 96; i++) {
    if (!leaf.cells[i]) continue;
    const int range = std::max(1, leaf.cellMax - leaf.cellMin);
    const int up = std::max(0, std::min(range, (int)leaf.cells[i] - (int)leaf.cellMin));
    const int n = 8 + (bh - 8) * up / range;
    cv->fillRect(x0 + (i % per) * 3, 32 + (i / per) * (bh + gap) + bh - n, 2, n, i == low ? RED : BLUE);
  }
  logBox(x0, 32, per * 3, rows * bh + (rows - 1) * gap, "[cells]");
  const int y = 32 + rows * bh + (rows - 1) * gap + 24;
  const String range = val(g2, String((int)leaf.cellMin) + "-" + String((int)leaf.cellMax));
  const String spread = val(g2, String((int)leaf.cellMax - (int)leaf.cellMin) + "mV"), lowest = val(g2, String("#") + String(low + 1));
  if (landscape()) {
    row(y, 6, W - 6, "Range, mV", range);
    row(y + 26, 6, 150, "Spread", spread);
    row(y + 26, 170, W - 6, "Lowest", lowest, RED);
  } else {
    row(y, 6, W - 6, "mV", range);
    row(y + 28, 6, W - 6, "Spread", spread);
    row(y + 56, 6, W - 6, "Lowest", lowest, RED);
  }
}

static void drawLink() {
  header("LINK");
  String now = "not set";
  if (clockValid()) { time_t t = clockNow(); struct tm lt; localtime_r(&t, &lt); now = fmtShortDate(lt) + " " + fmtClock(lt); }
  // "hotspot 172.20.10.3": in portrait the first word moves up to the label.
  String wifi = netShortText(), wifiLabel = "Wi-Fi";
  const int sp = wifi.indexOf(' ');
  if (!landscape() && sp > 0) { wifiLabel = "Wi-Fi " + wifi.substring(0, sp); wifi = wifi.substring(sp + 1, wifi.length()); }
  const Line l[] = {
    { "Dongle", dongleName.substring(0, 18) }, { wifiLabel.c_str(), wifi }, { "Clock", now },
    { "Trips", String((unsigned)storageTripCount()) },
    { "Reply", lastReplyAt ? String((unsigned)((millis() - lastReplyAt) / 1000)) + " s ago" : String("never") },
  };
  drawLines(l, 5);
}

static void drawCharge() {
  header("CHARGING");
  centered(landscape() ? 80 : 90, String(chargeLive.kw, 1) + " kW", GIANT, GREEN);
  const int y = landscape() ? 109 : 146, pitch = landscape() ? 27 : 40;
  row(y, 6, W - 6, "Charge", String(leaf.socPct, 1) + "%");
  row(y + pitch, 6, W - 6, "Added", String(chargeLive.whAdded / 1000, 1) + " kWh");
  row(y + 2 * pitch, 6, W - 6, "Battery", val(fresh(leaf.g4, leaf.g4At), fmtTemp(leaf.tMax) + tempUnit()));
}

static void drawSaved() {
  centered(H / 2 - 6, "Trip saved", GIANT, GREEN);
  centered(H / 2 + 26, "Safe to switch off", LABEL, GREY);
}

static void drawSetup() {
  int y = landscape() ? 24 : 40;
  const int step = landscape() ? 26 : 34;
  centered(y, "LeafDash setup", MEDIUM, GREEN);
  centered(y += step, "Join this Wi-Fi:", LABEL, GREY);
  centeredName(y += step, netStatus.apName, MEDIUM);
  centered(y += step, "then open", LABEL, GREY);
  centered(y += step, "192.168.4.1", MEDIUM);
  centered(H - 10, "Hold to cancel", LABEL, GREY);
}

static void drawStatus() {
  centeredName(H / 2 - 24, settings.name.length() ? settings.name : String("LeafDash"), LARGE);
  const int filled = linkState == LINK_SCAN ? 0 : linkState == LINK_CONNECT ? 1 : linkState == LINK_INIT ? 2 : 3;
  for (int k = 0; k < 3; k++) cv->fillCircle(W / 2 - 20 + 20 * k, H / 2 + 4, 5, k < filled ? GREEN : DARK);
  const char* msg = "Loading data...";
  if (linkState == LINK_SCAN) msg = lastError.indexOf("found") < 0 ? "Searching dongle..." : (scanCount & 1) ? "Dongle not found" : "Phone app using it?";
  else if (linkState == LINK_CONNECT) msg = "Connecting...";
  else if (linkState == LINK_INIT) msg = "Setting up dongle...";
  centered(H / 2 + 40, msg, LABEL, GREY);
}

// Same rules as the other screens: data while a trip runs, "Trip saved" after
// Park, a status screen at power-on. A tap shows the pages for 30 s.
enum Mode : uint8_t { MODE_DATA, MODE_SAVED, MODE_STATUS, MODE_SETUP, MODE_CHARGE };
static uint32_t wakeUntil = 0;

static Mode currentMode() {
  static bool tripSeen = false;
  if (netSetupMode()) return MODE_SETUP;
  if (wakeUntil && (int32_t)(wakeUntil - millis()) > 0) return MODE_DATA;
  if (settings.chargeScreen && chargeLive.active) return MODE_CHARGE;
  if (tripLive.active) { tripSeen = true; return tripLive.savedInPark ? MODE_SAVED : MODE_DATA; }
  if (tripSeen) return MODE_SAVED;
  return linkState == LINK_RUN && failsInRow < 3 && fresh(leaf.g1, leaf.g1At) ? MODE_DATA : MODE_STATUS;
}

static void render(Mode mode) {
  cv->fillScreen(BLACK);
  switch (mode) {
    case MODE_SETUP:  drawSetup();  return;
    case MODE_STATUS: drawStatus(); return;
    case MODE_SAVED:  drawSaved();  return;
    case MODE_CHARGE: drawCharge(); return;
    case MODE_DATA:   break;
  }
  switch (page) {
    case PAGE_MAIN:   drawMain();   break;
    case PAGE_TRIP:   drawTrip();   break;
    case PAGE_HEALTH: drawHealth(); break;
    case PAGE_CELLS:  drawCells();  break;
    case PAGE_LINK:   drawLink();   break;
  }
}

// Send the picture only if it changed: a full one takes about 25 ms.
static void showCanvas() {
  static uint32_t shown = 0;
  uint32_t h = 2166136261u;                                  // FNV-1a
  const uint8_t* p = cv->getBuffer();
  for (int i = 0; i < W * H; i++) h = (h ^ p[i]) * 16777619u;
  if (h == shown) return;
  shown = h;
  lcd::show(p, W, H, palette);
}

static void message(const char* a, const char* b) {
  cv->fillScreen(BLACK);
  centered(H / 2 - 6, a, MEDIUM);
  centered(H / 2 + 22, b, LABEL, GREY);
  showCanvas();
}

// =====================================================================
// Touch and button
// =====================================================================
static const uint32_t HOLD_MS = 5000;

// On the right two thirds of the screen, as it is turned now?
static bool onNextSide(int x, int y) {
  int sx = 0;
  switch (panelRotation()) {               // same turns as Waveshare's touch code
    case 0: sx = lcd::PANEL_W - 1 - x; break;
    case 1: sx = y; break;
    case 2: sx = x; break;
    case 3: sx = lcd::PANEL_H - 1 - y; break;
  }
  return sx >= W / 3;
}

static void tap(bool next) {
  if (netSetupMode()) return;
  const bool showing = currentMode() == MODE_DATA;           // the first tap only brings the pages up
  wakeUntil = millis() + 30000;
  if (showing) stepPage(next ? 1 : -1);
}

// Returns true while something is pressed long enough to show the hold message.
static bool readInput(bool& redraw) {
  static uint32_t lastRead = 0, downAt = 0;
  static bool down = false, next = true;
  static uint8_t misses = 0;
  if (millis() - lastRead < 30) return down && millis() - downAt > 1500;
  lastRead = millis();
  int x = 0, y = 0;
  const bool button = digitalRead(BUTTON_PIN) == LOW;
  bool finger = false;
  if (lcd::touchEvent || down) { lcd::touchEvent = false; finger = lcd::touchRead(x, y); }
  if (button || finger) {
    misses = 0;
    if (!down) { down = true; downAt = millis(); next = button || onNextSide(x, y); }
    if (millis() - downAt > HOLD_MS) {
      if (netSetupMode()) { message("Leaving setup...", ""); ESP.restart(); }
      message("Starting setup...", "One moment");
      settingsRequestSetup();              // restarts
    }
  } else if (down && ++misses >= 3) {      // three empty reads: really let go
    down = false;
    if (millis() - downAt < 1500) { tap(next); redraw = true; }
  }
  return down && millis() - downAt > 1500;
}

// Called from the main loop and from inside blocking waits.
void uiService() {
  static uint32_t lastDraw = 0;
  bool redraw = false;
  const bool holding = readInput(redraw);
  if (!redraw && millis() - lastDraw < 250) return;
  lastDraw = millis();
  if (holding) { message("Keep holding", netSetupMode() ? "to leave setup" : "for Wi-Fi setup"); return; }
  render(currentMode());
  showCanvas();
}

static void makeCanvas() {
  const bool wide = (settings.screenRot & 1) == 0;
  W = wide ? lcd::PANEL_H : lcd::PANEL_W;
  H = wide ? lcd::PANEL_W : lcd::PANEL_H;
  delete cv;
  cv = new GFXcanvas8(W, H);
  cv->setTextWrap(false);
}

void uiBegin() {
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);                // log goes over USB: never wait when no computer is listening
#endif
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  Wire.begin(lcd::PIN_SDA, lcd::PIN_SCL);  // also used by the optional clock (clock.cpp)
  makePalette();
  makeCanvas();
  if (!cv->getBuffer()) { Serial.printf("[lcd] not enough memory for the screen\n"); ESP.restart(); }
  lcd::begin(panelRotation());
  render(currentMode());
  showCanvas();
  digitalWrite(lcd::PIN_BL, HIGH);
  lcd::touchBegin();
}
#endif  // BOARD_WAVESHARE_C6_147
