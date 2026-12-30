// LeafDash UI for the Waveshare ESP32-C6-Touch-LCD-1.47: 172x320 color LCD
// (JD9853), touch (AXS5106L), one BOOT button.
//
// Pins, the JD9853 start-up sequence and the touch data layout come from
// Waveshare's docs page and their demo code (01_gfx_helloworld and
// esp_lcd_touch_axs5106l in github.com/waveshareteam/ESP32-C6-Touch-LCD-1.47).
//
// Tap the right side for the next page, the left side for the previous one.
// Hold a finger on the screen for the settings menu. BOOT button: next page;
// hold it 5 s for the setup network.
#include "config.h"
#if BOARD_WAVESHARE_C6_147
#include "shared.h"
#include <SPI.h>
#include <Wire.h>
#include <math.h>
#include "trip.h"
#include "net.h"
#include "units.h"
#include "storage.h"
#include "clock.h"
#include "metrics.h"
#include "soccurve.h"
#include "lcd_fonts.h"
#ifdef UI_TEST
#include "ui_testlog.h"
void testStrip(const uint16_t* px, int top, int rows, int w);   // the layout test collects the picture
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
static void turn(uint8_t rot) {
  static const uint8_t MADCTL[4] = { 0x00, 0x60, 0xC0, 0xA0 };
  send(0x36, &MADCTL[rot & 3], 1);
}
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
  turn(rot);
  delay(10);
  send(0x29);                                                // picture on
}

// Send h full rows, starting at row top.
static void show(const uint16_t* px, int top, int w, int h) {
  const bool tall = w == PANEL_W;
  const int x0 = tall ? COL_OFFSET : 0, y0 = top + (tall ? 0 : COL_OFFSET), x1 = x0 + w - 1, y1 = y0 + h - 1;
  const uint8_t cols[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
  const uint8_t rows[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
  static uint8_t line[PANEL_H * 2];
  SPI.beginTransaction(spiCfg);
  digitalWrite(PIN_CS, LOW);
  command(0x2A, cols, 4);
  command(0x2B, rows, 4);
  command(0x2C, nullptr, 0);
  while (h--) {
    for (int x = 0; x < w; x++, px++) { line[2 * x] = *px >> 8; line[2 * x + 1] = *px & 0xFF; }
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
// Drawing. The picture is made in four strips, one after the other, in full
// color: 27 KB instead of 110 KB for the whole screen (Wi-Fi and Bluetooth
// need the rest). So every page is drawn four times per picture; whatever
// falls outside the current strip is skipped.
// =====================================================================
static const int STRIPS = 4;
static int W = 320, H = 172;
static uint16_t strip[320 * 172 / STRIPS];
static int stripTop = 0, stripEnd = 0;     // screen rows in the strip now
static bool landscape() { return W > H; }
static uint8_t panelRotation() {           // setting -> lcd::begin()
  static const uint8_t R[4] = { 1, 0, 3, 2 };
  return R[settings.screenRot & 3];
}
static void noteBox(int x, int y, int w, int h, const char* s) { if (!stripTop) logBox(x, y, w, h, s); }   // layout test only

// Colors are 0xRRGGBB, matched to the 2013-2017 Leaf's own dash (sampled from a
// night photo): sky blue fading to deep blue, cool white, an indigo glow, and
// red at the limits. AMBER is for warnings that aren't urgent.
typedef uint32_t Color;
static const Color BLACK = 0x000000, WHITE = 0xEDFCFF, GREY = 0x8CA3B8, TRACK = 0x141A34,
                   INDIGO = 0x2A2C9E, ACCENT = 0x24B0DE, DEEP = 0x0F5195,
                   AMBER = 0xFFB020, RED = 0xE72F39;

// a to b, t = 0..256.
static Color mix(Color a, Color b, int t) {
  t = std::max(0, std::min(256, t));
  const int r = (a >> 16) + ((int)(b >> 16) - (int)(a >> 16)) * t / 256;
  const int g = (a >> 8 & 255) + ((int)(b >> 8 & 255) - (int)(a >> 8 & 255)) * t / 256;
  const int l = (a & 255) + ((int)(b & 255) - (int)(a & 255)) * t / 256;
  return (Color)r << 16 | (Color)g << 8 | (Color)l;
}
static Color chargeColor() { return leaf.socPct < 10 ? RED : leaf.socPct < 20 ? AMBER : ACCENT; }
// Pack temperature: only stands out when hot (45 C and up) or freezing.
static Color tempColor() {
  if (!fresh(leaf.g4, leaf.g4At)) return WHITE;
  return leaf.tMax >= 50 ? RED : leaf.tMax >= 45 || leaf.tMin <= -10 ? AMBER : WHITE;
}

// One pixel, a = 0 (nothing) to 255 (solid).
static inline void dot(int x, int y, Color c, int a) {
  if (x < 0 || x >= W || y < stripTop || y >= stripEnd || a <= 0) return;
  uint16_t& p = strip[(y - stripTop) * W + x];
  if (a < 255) c = mix((Color)(p >> 11) << 19 | (Color)(p >> 5 & 63) << 10 | (Color)(p & 31) << 3, c, a + 1);
  p = (c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F);
}

static uint32_t root(uint32_t v) {         // whole-number square root (this chip has no float hardware)
  uint32_t r = 0, b = 1u << 30;
  while (b > v) b >>= 2;
  for (; b; b >>= 2) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; }
  return r;
}
// How much of a pixel is inside a circle: d2 = distance squared, r16 = radius x 16.
static int inside(int d2, int r16) { return std::max(0, std::min(255, (r16 - (int)root(d2 * 256) + 8) * 16)); }

static void fillRect(int x, int y, int w, int h, Color c) {
  for (int j = std::max(y, stripTop); j < std::min(y + h, stripEnd); j++) for (int i = x; i < x + w; i++) dot(i, j, c, 255);
}
static void disc(int cx, int cy, int r, Color c) {
  for (int j = std::max(cy - r, stripTop); j <= std::min(cy + r, stripEnd - 1); j++)
    for (int i = cx - r; i <= cx + r; i++) dot(i, j, c, inside((i - cx) * (i - cx) + (j - cy) * (j - cy), r * 16));
}
// Thick line with round ends.
static void line(int x0, int y0, int x1, int y1, int r, Color c) {
  const int dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
  for (int j = std::max(std::min(y0, y1) - r, stripTop); j <= std::min(std::max(y0, y1) + r, stripEnd - 1); j++)
    for (int i = std::min(x0, x1) - r; i <= std::max(x0, x1) + r; i++) {
      const int t = std::max(0, std::min(256, ((i - x0) * dx + (j - y0) * dy) * 256 / len2));
      const int ex = (i - x0) * 16 - dx * t / 16, ey = (j - y0) * 16 - dy * t / 16;      // x 16
      dot(i, j, c, std::max(0, std::min(255, (r * 16 - (int)root(ex * ex + ey * ey) + 8) * 16)));
    }
}

typedef const LcdFont* Font;
static Font const LABEL = &FONT_LABEL, SMALL = &FONT_SMALL, MID = &FONT_MID, ROW = &FONT_ROW, MEDIUM = &FONT_MEDIUM, LARGE = &FONT_LARGE, BIG = &FONT_BIG, GIANT = &FONT_HUGE;

static const LcdGlyph& glyph(Font f, char c) { return f->glyphs[c >= 32 && c < 127 ? c - 32 : '?' - 32]; }
static int textWidth(Font f, const String& s) {
  int w = 0;
  for (size_t i = 0; i < s.length(); i++) w += glyph(f, s[i]).advance;
  return w;
}
static int capHeight(Font f) { return glyph(f, 'H').h; }

// x = left edge, y = baseline.
static void text(Font f, int x, int y, const String& s, Color color = WHITE) {
  int top = H, bottom = 0;
  const int x0 = x;
  for (size_t i = 0; i < s.length(); i++) {
    const LcdGlyph& g = glyph(f, s[i]);
    if (g.h) { top = std::min(top, y + g.y); bottom = std::max(bottom, y + g.y + g.h); }
    if (g.h && y + g.y < stripEnd && y + g.y + g.h > stripTop) {
      const uint8_t* p = f->pixels + g.at;
      for (int n = 0; n < g.w * g.h; n++) dot(x + g.x + n % g.w, y + g.y + n / g.w, color, (n & 1 ? p[n >> 1] & 15 : p[n >> 1] >> 4) * 17);
    }
    x += g.advance;
  }
  if (bottom > top) noteBox(x0, top, x - x0, bottom - top, s.c_str());
}

#ifdef UI_TEST
static std::string g_cutText;              // some text didn't fit and lost its end
#endif
static String fitText(Font f, String s, int room) {
#ifdef UI_TEST
  if (textWidth(f, s) > room) g_cutText = s.c_str();
#endif
  while (s.length() && textWidth(f, s) > room) s.remove(s.length() - 1);
  return s;
}
// The largest font, from `big` down, in which s fits.
static Font fitFont(Font big, const String& s, int room) {
  static Font const SIZES[] = { GIANT, BIG, LARGE, MEDIUM, MID, SMALL };
  if (textWidth(big, s) <= room) return big;
  for (Font f : SIZES) if (capHeight(f) <= capHeight(big) && textWidth(f, s) <= room) return f;
  return LABEL;
}
static void textAt(int cx, int y, const String& s, Font big, int room, Color color = WHITE) {   // centered on cx
  Font f = fitFont(big, s, room);
  const String t = fitText(f, s, room);
  text(f, cx - textWidth(f, t) / 2, y, t, color);
}
static void centered(int y, const String& s, Font big, Color color = WHITE) { textAt(W / 2, y, s, big, W - 8, color); }

// A device or network name: on two lines if it's too long for one.
static void centeredName(int y, const String& s, Font big) {
  const int len = s.length();
  if (textWidth(SMALL, s) <= W - 24) { textAt(W / 2, y, s, big, W - 24); return; }
  int cut = 0;                             // last space that leaves a first line that fits
  for (int i = 1; i < len; i++) if (s[i] == ' ' && textWidth(SMALL, s.substring(0, i)) <= W - 24) cut = i;
  int skip = 1;
  if (!cut) { cut = len / 2; skip = 0; }
  textAt(W / 2, y - 9, s.substring(0, cut), SMALL, W - 24);
  textAt(W / 2, y + 9, s.substring(cut + skip, len), SMALL, W - 24);
}

// =====================================================================
// Building blocks
// =====================================================================
// Same pages and layout as the e-paper screen (ui_epd.cpp): title with the power
// bar, then rows of label and value. Portrait stacks what doesn't fit side by side.
static const int HEAD = 28;                // title and power bar
static const int EDGE = 4;                 // screen edge to content
// The glass has rounded corners (radius about 25 pixels). Text and icons in the
// title line, and the last line, stay this far from the side; everything else
// near the bottom ends FOOT pixels up, where the curve is within EDGE.
// test/lcd_layout.cpp checks it.
static const int CORNER = 12;
static const int FOOT = 12;

// The dividing lines (setup page: Accent color).
static Color accent() {
  static const Color C[ACCENT_COLORS] = { WHITE, ACCENT, INDIGO, 0x89FE05, AMBER, RED, BLACK };   // the last one = none
  return C[settings.accent < ACCENT_COLORS ? settings.accent : 0];
}
// Line under the title: red, fading into the dash's indigo.
static void divider(int y) {
  for (int i = 0; i < W; i++) fillRect(i, y, 1, 2, mix(RED, INDIGO, (i - W / 5) * 256 / (W / 2)));
}

static bool live() { return leaf.g1 && millis() - leaf.g1At < 5000 && linkState == LINK_RUN; }
static int beat = 0;                       // moves with each fresh reading: ticks under the bar, joining Wi-Fi
static void advanceBeat() {
  static uint32_t at = 0;
  if (live() && leaf.g1At != at) { at = leaf.g1At; beat = (beat + 1) & 3; }
}

// The line under a page title is also the charge: blue up to the charge (amber
// or red when low), outlined dark purple after that, and a red empty end like the dash's gauge.
static void chargeLine(int y) {
  if (!fresh(leaf.g1, leaf.g1At)) { divider(y + 3); return; }
  const int lit = std::max(0, std::min(W, (int)lroundf(leaf.socPct * W / 100))), red = W / 12;
  fillRect(0, y, W, 5, mix(BLACK, ACCENT, 170));
  fillRect(0, y + 1, W - 1, 3, 0x1C1580);                    // the glow around the dash, from the photo
  fillRect(0, y, lit, 5, chargeColor());
  fillRect(0, y, red, 5, RED);
}

// Power bar: to the right of the mark out of the battery (80 kW), to the left into it (30 kW).
static void powerBar(int x, int w, float kw) {
  noteBox(x, 3, w, 20, "[power bar]");
  const int zero = x + w / 3, right = x + w - 3 - zero, left = zero - x - 3;
  fillRect(x, 5, w, 14, GREY);
  fillRect(x + 1, 6, w - 2, 12, BLACK);
  if (kw > 0) fillRect(zero, 8, std::min(right, (int)lroundf(kw / 80 * right)), 8, ACCENT);
  if (kw < 0) { const int n = std::min(left, (int)lroundf(-kw / 30 * left)); fillRect(zero - n, 8, n, 8, ACCENT); }
  fillRect(zero, 3, 1, 18, WHITE);
  for (int i = x + 2 + beat * 2; i < x + w - 1; i += 8) fillRect(i, 21, 1, 1, GREY);
}

// Icons, top right: Wi-Fi connected (or joining), clock not set yet, no dongle found.
static void wifiIcon(int x, int arcs) {
  noteBox(x, 5, 15, 14, "[wifi icon]");
  for (int j = 0; j < 14; j++) for (int i = 0; i < 15; i++) {
    const int dx = std::abs(i - 7), dy = 12 - j, d = root((dx * dx + dy * dy) * 256);        // x 16
    int a = 0;
    if (d < 40) a = std::min(255, (32 - d) * 16);
    if (dy >= dx) for (int k = 0; k < arcs; k++) a = std::max(a, std::min(255, (20 - std::abs(d - (72 + 56 * k))) * 16));
    if (a > 0) dot(x + i, 5 + j, WHITE, a);
  }
}
static void clockIcon(int x) {
  noteBox(x, 5, 15, 15, "[clock icon]");
  disc(x + 7, 12, 7, AMBER); disc(x + 7, 12, 5, BLACK);
  line(x + 7, 12, x + 7, 8, 1, AMBER); line(x + 7, 12, x + 10, 13, 1, AMBER);
}
static void noDongleIcon(int x) {
  noteBox(x, 4, 15, 17, "[link icon]");
  static const int8_t P[6][2] = { { 3, 8 }, { 11, 16 }, { 7, 19 }, { 7, 5 }, { 11, 8 }, { 3, 16 } };
  for (int i = 0; i < 5; i++) line(x + P[i][0], P[i][1], x + P[i + 1][0], P[i + 1][1], 1, AMBER);
  line(x + 1, 19, x + 13, 5, 1, RED);
}
static void header(const char* title) {
  noteBox(0, 0, W, HEAD, "[header box]");
  advanceBeat();
  text(landscape() ? MEDIUM : fitFont(MEDIUM, title, 82), CORNER, 20, title, GREY);
  const int slots = landscape() ? 2 : 1;                     // portrait: only the most urgent one
  int x = W - 15 - CORNER, used = 0;
  if (linkState == LINK_SCAN && lastError.indexOf("found") >= 0) { noDongleIcon(x); x -= 18; used++; }
  if (used < slots && !clockValid()) { clockIcon(x); x -= 18; used++; }
  if (used < slots && netStatus.staOn) wifiIcon(x, 3);
  else if (used < slots && netShortText() == "joining...") wifiIcon(x, 1 + beat % 3);
  if (live()) {
    const float kw = fresh(leaf.g2, leaf.g2At) && leaf.packV > 0 ? livePowerKw() : 0;
    if (landscape()) {
      const String v = String((int)lroundf(kw)) + " kW";
      text(ROW, 176 - textWidth(ROW, v), 20, v);
      powerBar(182, 88, kw);
    } else powerBar(97, 44, kw);
  }
  chargeLine(HEAD - 5);
}

// Label on the left, value on the right, on baseline y between xl and xr.
static void row(int y, int xl, int xr, const char* label, const String& value, Color c = WHITE) {
  text(ROW, xl, y, label, GREY);
  const int room = xr - xl - textWidth(ROW, label) - 6;
  Font f = fitFont(MEDIUM, value, room);
  const String v = fitText(f, value, room);
  text(f, xr - textWidth(f, v), y, v, c);
}
struct Line { const char* label; String value; Color color = WHITE; };
// Five rows from `top` down. Portrait: label above value.
static void fiveRows(const Line* l, int top = HEAD) {
  const int h = (H - top - (landscape() ? 10 : 1)) / 5;
  for (int i = 0; i < 5; i++) {
    const int y = top + i * h;
    if (landscape()) { row(y + (h + 16) / 2, EDGE, W - EDGE, l[i].label, l[i].value, l[i].color); continue; }
    text(ROW, EDGE, y + 22, l[i].label, GREY);
    Font f = fitFont(MEDIUM, l[i].value, W - 2 * EDGE);
    const String v = fitText(f, l[i].value, W - 2 * EDGE);
    text(f, W - EDGE - textWidth(f, v), y + 46, v, l[i].color);
  }
}

static void noData(const char* title) {
  header(title);
  centered(H / 2 + 8, "No live data", LARGE);
  const char* why = "Car not sending data";
  if (linkState == LINK_SCAN) why = lastError.indexOf("found") >= 0 ? "Dongle not found" : "Searching for dongle...";
  else if (linkState == LINK_CONNECT) why = "Connecting to dongle...";
  else if (linkState == LINK_INIT) why = "Setting up dongle...";
  centered(H / 2 + 42, why, ROW, GREY);
}

// One big number with its unit, a second value under it; four rows on the right
// (portrait: below).
static const int SPLIT = 188, SPLIT_Y = 148;                // the dividing line in landscape, in portrait
static int leftRoom() { return (landscape() ? SPLIT - 5 : W - EDGE) - EDGE; }
static int bigY() { return landscape() ? 94 : 90; }
static int smallY() { return landscape() ? 146 : 130; }
static void splitLine() {
  if (landscape()) { noteBox(SPLIT, HEAD + 4, 1, H - HEAD - 8, "[divider]"); fillRect(SPLIT, HEAD + 4, 1, H - HEAD - 8, accent()); }
  else { noteBox(EDGE, SPLIT_Y, W - 2 * EDGE, 1, "[divider]"); fillRect(EDGE, SPLIT_Y, W - 2 * EDGE, 1, accent()); }
}
static int sideLeft() { return landscape() ? SPLIT + 8 : EDGE; }
static int sideY(int i, int n = 4) {
  const int top = landscape() ? HEAD : SPLIT_Y + 2, h = (H - 1 - top) / n;
  return top + i * h + (h + 16) / 2;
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

static Color socColor() { return leaf.socPct < 20 ? chargeColor() : WHITE; }
static Color slotColor(uint8_t id) { return id == M_SOC ? socColor() : id == M_TEMP ? tempColor() : WHITE; }

// The six areas are the ones picked in settings.
static void drawMain() {
  if (!fresh(leaf.g1, leaf.g1At)) { noData("LEAF"); return; }
  header("LEAF");
  String v, unit, suffix;
  uint8_t id = settings.slots[SLOT_BIG];
  if (id != M_BLANK) {
    metricValue(id, v, unit, suffix);
    String u = suffix; u.trim();
    Font uf = u.length() <= 3 ? LARGE : MEDIUM, vf = GIANT;
    auto fits = [&]() { return textWidth(vf, v) + 5 + textWidth(uf, u) <= leftRoom(); };
    if (!fits()) vf = BIG;
    if (!fits()) { u = unit; uf = LARGE; }                   // "mV" instead of "mV low cell"
    if (!fits()) u = "";
    if (!fits()) vf = fitFont(LARGE, v, leftRoom());
    text(vf, EDGE, bigY(), v, slotColor(id));
    if (u.length()) text(uf, EDGE + 5 + textWidth(vf, v), bigY(), u);
  }
  id = settings.slots[SLOT_SMALL];
  if (id != M_BLANK) {                                       // value and what it is
    metricValue(id, v, unit, suffix);
    Font vf = fitFont(LARGE, v, leftRoom());
    const int x = EDGE + textWidth(vf, v) + 2, room = leftRoom() - textWidth(vf, v) - 2;
    if (textWidth(ROW, suffix) > room) suffix = " " + unit;
    if (textWidth(ROW, suffix) > room) suffix = "";
    text(vf, EDGE, smallY(), v, slotColor(id));
    text(ROW, x, smallY(), suffix, GREY);
  }
  splitLine();
  for (int i = 0; i < 4; i++) {
    id = settings.slots[SLOT_ROW1 + i];
    if (id == M_BLANK) continue;
    const bool ok = metricValue(id, v, unit, suffix);
    // With the unit if it fits, else without it, else without decimals.
    const int room = W - EDGE - sideLeft() - textWidth(ROW, metricShort(id)) - 6;
    if (ok && unit.length() && textWidth(MEDIUM, v + unit) <= room) v += unit;
    else if (ok && textWidth(MEDIUM, v) > room && v.indexOf('.') >= 0) v = String((int)lroundf(v.toFloat()));
    row(sideY(i), sideLeft(), W - EDGE, metricShort(id), v, slotColor(id));
  }
}

static void drawBattery() {
  const bool g1 = fresh(leaf.g1, leaf.g1At), g2 = fresh(leaf.g2, leaf.g2At), g4 = fresh(leaf.g4, leaf.g4At);
  if (!g1 && !g2) { noData("BATTERY"); return; }
  header("BATTERY");
  const Line l[5] = {
    { "Capacity",    val(g1, String(leaf.ah, 2) + " Ah") },
    { "SOH / Hx",    val(g1, String(leaf.sohPct, 2) + " / " + String(leaf.hxPct, 2) + " %") },
    { "Pack",        val(g2, String(leaf.packV, 1) + " V") },
    { "Pack temp",   val(g4, fmtTemp(leaf.tMin) + " - " + fmtTemp(leaf.tMax) + " " + tempUnit()), g4 ? tempColor() : WHITE },
    { "12V battery", val(g1 && leaf.v12 > 0, String(leaf.v12, 2) + " V") },
  };
  fiveRows(l);
}

// Same figures as the e-paper's TRIP page; see tripRows() in ui_epd.cpp for what
// the numbers in parentheses mean (the car's own energy meter, the measured battery curve).
static void tripRows(bool distOk, float metres, float netKwh, float regenKwh, float gidKwh, float socFrom, float socTo, uint32_t minutes) {
  const float dist = metresTo(metres);
  String eff = "--";
  if (distOk && netKwh > 0.05f) {
    eff = String(dist / netKwh, 1);
    if (gidKwh > 0) eff += " (" + String(dist / gidKwh, 1) + ")";
    eff += String(" ") + distName() + "/kWh";
  }
  String soc = String(socFrom - socTo, 1) + " %";
  float kFrom, kTo;
  if (socFrom > 0 && socCurveKwhLeft(socFrom, kFrom) && socCurveKwhLeft(socTo, kTo)) soc += " (" + String(kFrom - kTo, 1) + " kWh)";
  const Line l[5] = {
    { "Distance",   val(distOk, fmtDist(dist) + " " + distName()) },
    { "kWh",        String(netKwh, 1) + " net" + (regenKwh >= 0.05f ? ", " + String(regenKwh, 1) + " regen" : String("")) },
    { "Efficiency", eff },
    { "SOC used",   soc },
    { "Time",       String((unsigned)minutes) + " min" },
  };
  fiveRows(l);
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
  TripRec r;
  const uint32_t n = storageTripCount();
  if (!n || !storageReadTrip(n - 1, r)) { text(ROW, EDGE, HEAD + 40, "No trips yet"); return; }
  uint32_t m;
  const bool d = tripMetres(r, m);
  const int gids = r.gidStart && r.gidEnd ? (int)r.gidStart - (int)r.gidEnd : 0;
  tripRows(d, (float)m, ((float)r.whUsed - (float)r.whIn) / 1000.0f, r.whIn / 1000.0f,
           gids >= GID_MIN_USED ? gids * WH_PER_GID / 1000.0f : -1, r.socStart / 100.0f, r.socEnd / 100.0f, r.durationS / 60);
}

// One bar per cell, 1 to 96 (portrait: two rows of 48), from the lowest cell at
// the bottom to the highest at the top. A small arrow marks the lowest cell.
static void drawCells() {
  if (!fresh(leaf.g2, leaf.g2At)) {
    if (live()) { header("CELLS"); centered(H / 2 + 8, "Waiting for cell data...", ROW, GREY); } else noData("CELLS");
    return;
  }
  header("CELLS");
  int mn = 9999, mx = 0, n = 0, weak = 0; long sum = 0;
  for (int i = 0; i < 96; i++) {
    const int v = leaf.cells[i];
    if (!v) continue;
    if (v < mn) { mn = v; weak = i; }
    mx = std::max(mx, v); sum += v; n++;
  }
  if (!n) { centered(H / 2 + 8, "No cell data", ROW, GREY); return; }
  const int per = landscape() ? 96 : 48, h = landscape() ? 68 : 70, x0 = landscape() ? 2 : (W - per * 3) / 2, y0 = HEAD + 5, step = h + 13;
  const int span = std::max(1, mx - mn);
  for (int i = 0; i < 96; i++) {
    if (!leaf.cells[i]) continue;
    const int up = leaf.cells[i] - mn, bh = 2 + up * (h - 2) / span;
    fillRect(x0 + i % per * 3, y0 + i / per * step + h - bh, 2, bh, i == weak ? WHITE : mix(DEEP, ACCENT, up * 256 / span));
  }
  for (int k = 0; k < 96 / per; k++) {
    noteBox(x0, y0 + k * step, per * 3, h + 2, "[cell chart]");
    fillRect(x0, y0 + k * step + h + 1, per * 3, 1, GREY);
  }
  const int wx = x0 + weak % per * 3, wy = y0 + weak / per * step + h + 4;
  for (int k = 0; k < 5; k++) fillRect(wx - k, wy + k, 2 + 2 * k, 1, WHITE);
  const String low = String(mn) + " #" + String(weak + 1), avg = String((int)(sum / n)), spread = String(mx - mn) + " mV";
  if (landscape()) {
    text(LABEL, W - 2 - textWidth(LABEL, String(mx)), y0 + 11, String(mx), GREY);      // the scale
    text(LABEL, W - 2 - textWidth(LABEL, String(mn)), y0 + h, String(mn), GREY);
    noteBox(W / 2, 114, 1, 50, "[divider]"); fillRect(W / 2, 114, 1, 50, accent());
    row(133, EDGE, W / 2 - 8, "Low", low);  row(133, W / 2 + 8, W - EDGE, "High", String(mx));
    row(159, EDGE, W / 2 - 8, "Avg", avg);  row(159, W / 2 + 8, W - EDGE, "Spread", spread);
  } else {
    const int y = y0 + 2 * step + 21;
    row(y, EDGE, W - EDGE, "Low", low);       row(y + 27, EDGE, W - EDGE, "High", String(mx));
    row(y + 54, EDGE, W - EDGE, "Avg", avg);  row(y + 81, EDGE, W - EDGE, "Spread", spread);
  }
}

static void drawLink() {
  header("LINK");
  const String dn = dongleName != "-" ? dongleName : settings.dongleName.length() ? settings.dongleName : String("none yet");
  String now = "not set";
  if (clockValid()) { time_t t = clockNow(); struct tm lt; localtime_r(&t, &lt); now = fmtShortDate(lt) + " " + fmtClock(lt); }
  const uint32_t tot = storageTotalKB();
  const bool err = lastError.length() > 0;
  const Line l[5] = {
    { "Dongle", dn.substring(0, 18) },
    { "Wi-Fi",  netShortText() },
    { "Clock",  now },
    { "Log",    String((unsigned)storageTripCount()) + " trips, " + String((unsigned)(tot ? 100 * storageUsedKB() / tot : 0)) + "% full" },
    { err ? "Problem" : "Last reply", err ? lastError : lastReplyAt ? String((unsigned)((millis() - lastReplyAt) / 1000)) + " s ago" : String("never"), err ? AMBER : WHITE },
  };
  fiveRows(l);
}

static void drawCharge() {
  header("CHARGING");
  const float kw = chargeLive.kw;
  const String big = String(kw, 1);
  Font f = fitFont(GIANT, big, leftRoom() - 5 - textWidth(LARGE, "kW"));
  text(f, EDGE, bigY(), big);
  text(LARGE, EDGE + 5 + textWidth(f, big), bigY(), "kW");
  text(ROW, EDGE, smallY(), kw < 2.0f ? "Level 1" : kw < 8.0f ? "Level 2" : "DC fast", GREY);
  // Time to 80% (or to 100% above 80%), from usable energy and current power.
  const float target = leaf.socPct < 80 ? 80 : 100;
  String eta = "--";
  if (kw > 0.5f && leaf.ah > 0) {
    const int mins = (int)((target - leaf.socPct) / 100.0f * leaf.ah * PACK_NOMINAL_V / 1000.0f / kw * 60);
    eta = String(mins / 60) + ":" + (mins % 60 < 10 ? "0" : "") + String(mins % 60);
  }
  splitLine();
  const bool g4 = fresh(leaf.g4, leaf.g4At);
  row(sideY(0), sideLeft(), W - EDGE, "SOC",  String(leaf.socPct, 0) + "%", socColor());
  row(sideY(1), sideLeft(), W - EDGE, "+kWh", String(chargeLive.whAdded / 1000.0f, 1));
  row(sideY(2), sideLeft(), W - EDGE, target == 80 ? "80%" : "100%", eta);
  row(sideY(3), sideLeft(), W - EDGE, "Pack", g4 ? fmtTemp(leaf.tMax) + tempUnit() : String("--"), g4 ? tempColor() : WHITE);
}

static void drawSaved() {
  const int r = 40, cx = landscape() ? 54 : W / 2, cy = landscape() ? H / 2 : 112;
  disc(cx, cy, r, ACCENT);
  disc(cx, cy, r - 4, BLACK);
  line(cx - 19, cy + 1, cx - 6, cy + 14, 3, WHITE);
  line(cx - 6, cy + 14, cx + 20, cy - 15, 3, WHITE);
  noteBox(cx - r, cy - r, 2 * r + 1, 2 * r + 1, "[tick]");
  if (landscape()) { text(LARGE, 112, 80, "Trip saved"); text(ROW, 112, 114, "Safe to switch off", GREY); }
  else             { centered(200, "Trip saved", LARGE); centered(234, "Safe to switch off", ROW, GREY); }
}

static void drawSetup() {
  noteBox(0, 0, W, HEAD, "[header box]");
  text(MEDIUM, CORNER, 20, landscape() ? "LEAFDASH SETUP" : "SETUP", GREY);
  divider(HEAD - 2);
  if (landscape()) {
    text(ROW, EDGE, 54, "1. On your phone, join Wi-Fi:", GREY);
    Font f = fitFont(LARGE, netStatus.apName, W - 2 * EDGE);
    text(f, EDGE, 84, fitText(f, netStatus.apName, W - 2 * EDGE));
    text(ROW, EDGE, 114, "2. If no page opens, visit:", GREY);
    text(MEDIUM, EDGE, 140, "http://192.168.4.1");
  } else {
    centered(70, "1. Join this Wi-Fi:", ROW, GREY);
    centeredName(106, netStatus.apName, MEDIUM);
    centered(166, "2. Then visit:", ROW, GREY);
    centered(200, "192.168.4.1", MEDIUM);
  }
  text(LABEL, W - CORNER - textWidth(LABEL, "Hold to cancel"), H - 6, "Hold to cancel", GREY);
}

// Power-on: the name, three step dots and what's happening or what to do.
static void drawStatus() {
  const int y = landscape() ? 0 : 60, filled = linkState == LINK_SCAN ? 0 : linkState == LINK_CONNECT ? 1 : linkState == LINK_INIT ? 2 : 3;
  const String title = settings.name.length() ? settings.name : String("LeafDash");
  centeredName(y + 76, title, BIG);
  for (int k = 0; k < 3; k++) {
    const int cx = W / 2 - 24 + 24 * k, cy = y + 113;
    disc(cx, cy, 7, ACCENT);
    if (k >= filled) disc(cx, cy, 5, BLACK);
    noteBox(cx - 7, cy - 7, 15, 15, "[step]");
  }
  const bool notFound = linkState == LINK_SCAN && lastError.indexOf("found") >= 0;
  const char* msg = "Loading data...";
  if (notFound) msg = (scanCount & 1) ? "Dongle not found" : landscape() ? "Phone app connected to it?" : "Phone app using it?";
  else if (linkState == LINK_SCAN) msg = "Searching for dongle...";
  else if (linkState == LINK_CONNECT) msg = "Connecting to dongle...";
  else if (linkState == LINK_INIT) msg = "Setting up dongle...";
  centered(y + 144, msg, ROW, notFound ? AMBER : GREY);
  text(LABEL, (W - textWidth(LABEL, "Hold for settings")) / 2, H - 6, "Hold for settings", GREY);
}

static void message(const char* a, const char* b);
static String fitName(const String& s) { const int n = s.length(); return n > 14 ? s.substring(0, 14) : s; }

// =====================================================================
// Settings menu (hold a finger on the screen). Same items as the e-paper's
// menu, with rows tall enough for a finger. Tap a row to change or open it;
// top left = back, top right = more rows.
// =====================================================================
enum MenuLevel : uint8_t { MENU_NONE, MENU_MAIN, MENU_PAGES, MENU_SLOTS, MENU_SHOW, MENU_UNITS, MENU_PICK, MENU_DONGLE, MENU_SPLIT, MENU_SETUP, MENU_ABOUT };
enum PickWhat : uint8_t { PICK_SLOT, PICK_TZ, PICK_ACCENT, PICK_NIGHT, PICK_FROM, PICK_TO };
enum : int { ITEM_PAGES, ITEM_SLOTS, ITEM_SHOW, ITEM_UNITS, ITEM_SPLIT, ITEM_DONGLE, ITEM_WIFI, ITEM_SETUP, ITEM_ABOUT, MAIN_ITEMS };
static MenuLevel menu = MENU_NONE;
static PickWhat pickWhat = PICK_SLOT;
static uint8_t pickSlot = 0;               // PICK_SLOT: which area
static int menuFirst = 0;                  // first row shown
static uint32_t menuUsedAt = 0;            // closes by itself a minute after the last touch
static const uint32_t MENU_MS = 60000;
static const char* menuNote = "";          // short message in place of the title
static uint32_t menuNoteAt = 0;
static bool redrawAll = false;             // the screen was turned: send every strip

static void note(const char* s) { menuNote = s; menuNoteAt = millis(); }
static bool noteShowing() { return *menuNote && millis() - menuNoteAt < 3000; }

static const int MENU_HEAD = 36;
static int menuRows() { return landscape() ? 3 : 6; }
static int menuRowH() { return (H - MENU_HEAD - (landscape() ? 0 : 8)) / menuRows(); }

static const char* const DIRECTIONS[4] = { "Landscape", "Portrait", "Landscape 2", "Portrait 2" };    // 2 = upside down
static const char* const ACCENTS[ACCENT_COLORS] = { "White", "Blue", "Indigo", "Green", "Amber", "Red", "None" };
static const uint8_t NIGHT[] = { 10, 20, 30, 50, 70, 100 };
static String nightText(int pct) { return pct >= 100 ? String("Don't dim") : String(pct) + "%"; }
static String timeText(int m) { struct tm t = {}; t.tm_hour = m / 60; t.tm_min = m % 60; return fmtClock(t); }
static int pickTime(int i) { return ((pickWhat == PICK_FROM ? 16 : 4) + i) * 60; }       // 4 pm to 11 pm, 4 am to 11 am

static int menuCount() {
  switch (menu) {
    case MENU_MAIN:   return MAIN_ITEMS;
    case MENU_PAGES:  return 5;
    case MENU_SLOTS:  return SLOT_COUNT;
    case MENU_SHOW:   return 5;
    case MENU_UNITS:  return 5;
    case MENU_DONGLE: return 1 + seenCount;
    case MENU_PICK:
      switch (pickWhat) {
        case PICK_SLOT:   return M_COUNT;
        case PICK_TZ:     return TZ_COUNT;
        case PICK_ACCENT: return ACCENT_COLORS;
        case PICK_NIGHT:  return sizeof NIGHT;
        default:          return 8;
      }
    default: return 0;
  }
}

static const char* menuTitle() {
  switch (menu) {
    case MENU_PAGES:  return "SCREENS";
    case MENU_SLOTS:  return "MAIN SCREEN";
    case MENU_SHOW:   return "DISPLAY";
    case MENU_UNITS:  return "UNITS";
    case MENU_DONGLE: return "DONGLE";
    case MENU_SPLIT:  return "SPLIT TRIP";
    case MENU_SETUP:  return "SETUP";
    case MENU_ABOUT:  return "ABOUT";
    case MENU_PICK: {
      static const char* const T[] = { "", "TIME ZONE", "ACCENT", "AT NIGHT", "STARTS", "ENDS" };
      return pickWhat == PICK_SLOT ? slotName(pickSlot) : T[pickWhat];
    }
    default: return "SETTINGS";
  }
}

static const uint16_t PAGE_BITS[4] = { CARD_TRIP, CARD_BATTERY, CARD_CELLS, CARD_LINK };

// chosen = the current choice in a list (gets a dot).
static void menuItem(int i, String& label, String& value, bool& chosen) {
  value = ""; chosen = false;
  switch (menu) {
    case MENU_MAIN:
      switch (i) {
        case ITEM_PAGES:  label = "Screens"; value = ">"; break;
        case ITEM_SLOTS:  label = "Main screen"; value = ">"; break;
        case ITEM_SHOW:   label = "Display"; value = ">"; break;
        case ITEM_UNITS:  label = "Units, time"; value = ">"; break;
        case ITEM_SPLIT:  label = "Split trip"; value = ">"; break;
        case ITEM_DONGLE: label = "Dongle"; value = settings.dongleName.length() ? fitName(settings.dongleName) : String("auto"); break;
        case ITEM_WIFI:   label = "Wi-Fi"; value = netStatus.staOn ? (netStatus.onHotspot ? "hotspot" : "home") : netJoining() ? "joining..." : "connect"; break;
        case ITEM_SETUP:  label = "Setup network"; value = ">"; break;
        default:          label = "About"; value = String("v") + LEAFDASH_FW; break;
      }
      break;
    case MENU_PAGES: {
      static const char* const N[5] = { "Trip", "Battery", "Cells", "Link", "Charging" };
      label = N[i];
      value = (i < 4 ? (settings.cards & PAGE_BITS[i]) != 0 : settings.chargeScreen) ? "On" : "Off";
      break;
    }
    case MENU_SLOTS: label = slotName(i); value = metricMenu(settings.slots[i]); break;
    case MENU_SHOW:
      switch (i) {
        case 0:  label = "Direction"; value = DIRECTIONS[settings.screenRot & 3]; break;
        case 1:  label = "Accent color"; value = ACCENTS[settings.accent < ACCENT_COLORS ? settings.accent : 0]; break;
        case 2:  label = "At night"; value = nightText(settings.nightPct); break;
        case 3:  label = "Night starts"; value = timeText(settings.nightFrom); break;
        default: label = "Night ends"; value = timeText(settings.nightTo); break;
      }
      break;
    case MENU_UNITS:
      switch (i) {
        case 0:  label = "Temperature"; value = settings.tempF ? "F" : "C"; break;
        case 1:  label = "Distance"; value = settings.distUnits == ODO_KM ? "km" : settings.distUnits == ODO_MI ? "mi" : settings.carUnits == ODO_KM ? "car (km)" : "car (mi)"; break;
        case 2:  label = "Clock"; value = settings.clock24 ? "24 hour" : "12 hour"; break;
        case 3:  label = "Date"; value = settings.dateFmt == 1 ? "D/M/Y" : settings.dateFmt == 2 ? "Y-M-D" : "M/D/Y"; break;
        default: { const int k = tzIndex(settings.tz); label = "Time zone"; value = k >= 0 ? TZ_CHOICES[k].name : "custom"; break; }
      }
      break;
    case MENU_DONGLE:
      if (i == 0) { label = "Automatic"; chosen = !settings.dongleMac.length(); }
      else if (i <= seenCount) {
        const SeenDevice& d = seenDevices[i - 1];
        label = fitName(d.name); chosen = d.addr.equalsIgnoreCase(settings.dongleMac);
        if (d.obd && !chosen) value = "OBD";
      }
      break;
    case MENU_PICK:
      switch (pickWhat) {
        case PICK_SLOT:   label = metricMenu(METRIC_ORDER[i]); chosen = settings.slots[pickSlot] == METRIC_ORDER[i]; break;
        case PICK_TZ:     label = TZ_CHOICES[i].name; chosen = tzIndex(settings.tz) == i; break;
        case PICK_ACCENT: label = ACCENTS[i]; chosen = settings.accent == i; break;
        case PICK_NIGHT:  label = nightText(NIGHT[i]); chosen = settings.nightPct == NIGHT[i]; break;
        case PICK_FROM:   label = timeText(pickTime(i)); chosen = settings.nightFrom == pickTime(i); break;
        case PICK_TO:     label = timeText(pickTime(i)); chosen = settings.nightTo == pickTime(i); break;
      }
      break;
    default: break;
  }
}

static void menuOpen(MenuLevel m) { menu = m; menuFirst = 0; menuNote = ""; }
// Opens a list of choices on the page with the current one.
static void openPick(PickWhat w) {
  pickWhat = w;
  menuOpen(MENU_PICK);
  for (int i = 0; i < menuCount(); i++) {
    String l, v; bool chosen;
    menuItem(i, l, v, chosen);
    if (chosen) menuFirst = i / menuRows() * menuRows();
  }
}
static void menuClose() {
  if (menu == MENU_DONGLE) pickerActive = false;
  menu = MENU_NONE;
}
static void menuBack() {
  if (menu == MENU_MAIN) { menuClose(); return; }
  if (menu == MENU_DONGLE) pickerActive = false;
  int from = -1;                           // the row we came from, so its page of rows shows again
  MenuLevel to = MENU_MAIN;
  switch (menu) {
    case MENU_PAGES: from = ITEM_PAGES; break;   case MENU_SLOTS: from = ITEM_SLOTS; break;
    case MENU_SHOW:  from = ITEM_SHOW; break;    case MENU_UNITS: from = ITEM_UNITS; break;
    case MENU_SPLIT: from = ITEM_SPLIT; break;   case MENU_DONGLE: from = ITEM_DONGLE; break;
    case MENU_SETUP: from = ITEM_SETUP; break;   case MENU_ABOUT: from = ITEM_ABOUT; break;
    default:
      to = pickWhat == PICK_SLOT ? MENU_SLOTS : pickWhat == PICK_TZ ? MENU_UNITS : MENU_SHOW;
      from = pickWhat == PICK_SLOT ? pickSlot : pickWhat == PICK_TZ ? 4 : pickWhat - PICK_ACCENT + 1;
  }
  menuOpen(to);
  menuFirst = from / menuRows() * menuRows();
}

static void turnScreen() {                 // after settings.screenRot changed
  const bool wide = (settings.screenRot & 1) == 0;
  W = wide ? lcd::PANEL_H : lcd::PANEL_W;
  H = wide ? lcd::PANEL_W : lcd::PANEL_H;
  lcd::turn(panelRotation());
  redrawAll = true;
}

static void startSetup() {                 // restarts
  const bool hadTrip = tripLive.active;
  if (hadTrip) tripEnd("setup network");
  message("Starting setup...", hadTrip ? "Trip saved" : "One moment");
  settingsRequestSetup();
}

static void menuTapItem(int i) {
  switch (menu) {
    case MENU_MAIN:
      switch (i) {
        case ITEM_PAGES: menuOpen(MENU_PAGES); break;
        case ITEM_SLOTS: menuOpen(MENU_SLOTS); break;
        case ITEM_SHOW:  menuOpen(MENU_SHOW); break;
        case ITEM_UNITS: menuOpen(MENU_UNITS); break;
        case ITEM_SPLIT:
          if (!tripLive.active) note("No trip running");
          else if (tripLive.moving) note("Park first");
          else menuOpen(MENU_SPLIT);
          break;
        case ITEM_DONGLE:
          if (tripLive.active) note("Not during a trip");
          else { menuOpen(MENU_DONGLE); pickerActive = true; }
          break;
        case ITEM_WIFI:
          if (netStatus.staOn) note("Connected");
          else { netRetry(); note("Connecting..."); }
          break;
        case ITEM_SETUP:
          if (tripLive.moving) note("Park first"); else menuOpen(MENU_SETUP);
          break;
        case ITEM_ABOUT: menuOpen(MENU_ABOUT); break;
      }
      return;
    case MENU_PAGES:
      if (i < 4) settings.cards ^= PAGE_BITS[i]; else settings.chargeScreen = !settings.chargeScreen;
      if (page != PAGE_MAIN && !(settings.cards & PAGE_CARD[page])) page = PAGE_MAIN;
      break;
    case MENU_SLOTS: pickSlot = i; openPick(PICK_SLOT); return;
    case MENU_SHOW:
      if (i) { openPick((PickWhat)(PICK_ACCENT + i - 1)); return; }
      settings.screenRot = (settings.screenRot + 1) & 3;
      turnScreen();                        // Direction is the first row, so it stays in view
      menuFirst = 0;
      break;
    case MENU_UNITS:
      switch (i) {
        case 0: settings.tempF = !settings.tempF; break;
        case 1: settings.distUnits = (settings.distUnits + 1) % 3; break;
        case 2: settings.clock24 = !settings.clock24; break;
        case 3: settings.dateFmt = (settings.dateFmt + 1) % 3; break;
        default: openPick(PICK_TZ); return;
      }
      break;
    case MENU_DONGLE:
      if (i == 0) chooseDongle("", "");
      else if (i <= seenCount) chooseDongle(seenDevices[i - 1].addr, seenDevices[i - 1].name);
      menuBack();
      return;
    case MENU_PICK:
      switch (pickWhat) {
        case PICK_SLOT:   settings.slots[pickSlot] = METRIC_ORDER[i]; break;
        case PICK_TZ:     settings.tz = TZ_CHOICES[i].posix; settingsApplyTimezone(); break;
        case PICK_ACCENT: settings.accent = i; break;
        case PICK_NIGHT:  settings.nightPct = NIGHT[i]; break;
        case PICK_FROM:   settings.nightFrom = pickTime(i); break;
        case PICK_TO:     settings.nightTo = pickTime(i); break;
      }
      menuBack();
      break;
    default: return;
  }
  settingsSave();
}

static bool menuAsks() { return menu == MENU_SPLIT || menu == MENU_SETUP; }   // text with two buttons
static const int BUTTON_H = 40;

static void menuTap(int x, int y) {
  if (y < MENU_HEAD + 4) {
    if (x < W * 6 / 10 || menuCount() <= menuRows()) { menuBack(); return; }
    menuFirst += menuRows();
    if (menuFirst >= menuCount()) menuFirst = 0;
    return;
  }
  if (menu == MENU_ABOUT) { menuBack(); return; }
  if (menuAsks()) {
    if (y < H - BUTTON_H - FOOT - 4) return;
    if (x < W / 2) { menuBack(); return; }
    if (menu == MENU_SETUP) { if (tripLive.moving) { menuBack(); note("Park first"); } else startSetup(); return; }
    menuClose();
    if (tripLive.active && !tripLive.moving) tripNew();      // re-checked: may have shifted out of Park meanwhile
    return;
  }
  const int i = menuFirst + (y - MENU_HEAD) / menuRowH();
  if ((y - MENU_HEAD) / menuRowH() < menuRows() && i < menuCount()) menuTapItem(i);
}

static void button(int x, int w, const char* s, Color c) {
  const int y = H - BUTTON_H - FOOT;
  noteBox(x, y, w, BUTTON_H, "[button box]");
  fillRect(x, y, w, BUTTON_H, c);
  fillRect(x + 1, y + 1, w - 2, BUTTON_H - 2, BLACK);
  textAt(x + w / 2, y + (BUTTON_H + 16) / 2, s, MEDIUM, w - 8);
}

static void drawMenu() {
  const int count = menuCount(), rows = menuRows(), h = menuRowH();
  if (menuFirst >= std::max(1, count)) menuFirst = 0;        // the dongle list got shorter
  noteBox(0, 0, W, MENU_HEAD, "[header box]");
  text(MEDIUM, EDGE + 1, 24, "<", ACCENT);
  int right = W - EDGE - 1;
  if (count > rows && !noteShowing()) {
    const String more = String(menuFirst / rows + 1) + "/" + String((count + rows - 1) / rows) + " >";
    right -= textWidth(MEDIUM, more);
    text(MEDIUM, right, 24, more, ACCENT);
    right -= 6;
  }
  const String title = noteShowing() ? menuNote : menuTitle();
  Font f = fitFont(MEDIUM, title, right - 22);
  text(f, 22, 24, fitText(f, title, right - 22), noteShowing() ? AMBER : GREY);
  divider(MENU_HEAD - 2);

  if (menu == MENU_ABOUT) {
    const uint32_t up = millis() / 60000;
    const Line l[5] = {
      { "Firmware", String(LEAFDASH_FW) + ", " + LEAFDASH_GIT }, { "Built", __DATE__ }, { "Display", "Waveshare C6" },
      { "Free memory", String((unsigned)(ESP.getFreeHeap() / 1024)) + " KB" },
      { "Running", String((unsigned)(up / 60)) + " h " + String((unsigned)(up % 60)) + " min" },
    };
    fiveRows(l, MENU_HEAD);
    return;
  }
  if (menuAsks()) {
    const bool split = menu == MENU_SPLIT;
    static const char* const WIDE[2][2] = { { "Restarts with its own Wi-Fi,", "for settings from your phone." }, { "Ends and saves this trip here.", "A new trip starts right away." } };
    static const char* const TALL[2][4] = { { "Restarts with its", "own Wi-Fi, for", "settings from", "your phone." }, { "Ends and saves", "this trip here.", "A new trip starts", "right away." } };
    const int n = landscape() ? 2 : 4;
    for (int i = 0; i < n; i++) text(ROW, EDGE, MENU_HEAD + 24 + 26 * i, landscape() ? WIDE[split][i] : TALL[split][i], GREY);
    if (!split && tripLive.active) textAt(W / 2, MENU_HEAD + 24 + 26 * n + (landscape() ? 0 : 10), "This trip is saved first.", MEDIUM, W - 2 * EDGE);
    button(EDGE, W / 2 - EDGE - 3, "Cancel", GREY);
    button(W / 2 + 3, W / 2 - EDGE - 3, split ? "Split" : "Start", ACCENT);
    return;
  }
  for (int r = 0; r < rows && menuFirst + r < count; r++) {
    const int y = MENU_HEAD + r * h, room = W - 2 * EDGE;
    if (r) fillRect(EDGE, y, room, 1, TRACK);
    String label, value; bool chosen;
    menuItem(menuFirst + r, label, value, chosen);
    const bool list = menu == MENU_PICK || menu == MENU_DONGLE;
    const int lw = textWidth(ROW, label), vw = textWidth(MEDIUM, value);
    if (lw + vw + 10 <= room) {
      text(ROW, EDGE, y + (h + 16) / 2, label, list ? WHITE : GREY);
      if (value.length()) text(MEDIUM, W - EDGE - vw, y + (h + 16) / 2, value);
    } else {                               // too long for one line: value underneath
      text(ROW, EDGE, y + 17, label, list ? WHITE : GREY);
      Font g = fitFont(MEDIUM, value, room);
      text(g, W - EDGE - textWidth(g, value), y + 41, fitText(g, value, room));
    }
    if (chosen) disc(W - EDGE - 8, y + h / 2, 5, ACCENT);
  }
  if (menu == MENU_DONGLE && !seenCount) text(ROW, EDGE, MENU_HEAD + h + (h + 16) / 2, "Searching...", GREY);
}

// Same rules as the other screens: data while a trip runs, "Trip saved" after
// Park, a status screen at power-on. A tap shows the pages for 30 s.
enum Mode : uint8_t { MODE_DATA, MODE_SAVED, MODE_STATUS, MODE_SETUP, MODE_CHARGE, MODE_MENU, MODE_MESSAGE };
static uint32_t wakeUntil = 0;
static const char *messageBig = "", *messageSmall = "";

static Mode currentMode() {
  static bool tripSeen = false;
  if (netSetupMode()) return MODE_SETUP;
  if (menu != MENU_NONE) return MODE_MENU;
  if (wakeUntil && (int32_t)(wakeUntil - millis()) > 0) return MODE_DATA;
  if (settings.chargeScreen && chargeLive.active) return MODE_CHARGE;
  if (tripLive.active) { tripSeen = true; return tripLive.savedInPark ? MODE_SAVED : MODE_DATA; }
  if (tripSeen) return MODE_SAVED;
  return linkState == LINK_RUN && failsInRow < 3 && fresh(leaf.g1, leaf.g1At) ? MODE_DATA : MODE_STATUS;
}

static void drawStrip(Mode mode) {
  switch (mode) {
    case MODE_SETUP:  drawSetup();  return;
    case MODE_STATUS: drawStatus(); return;
    case MODE_SAVED:  drawSaved();  return;
    case MODE_CHARGE: drawCharge(); return;
    case MODE_MENU:   drawMenu();   return;
    case MODE_MESSAGE:
      centered(H / 2 - 4, messageBig, LARGE);
      centered(H / 2 + 26, messageSmall, LABEL, GREY);
      return;
    case MODE_DATA: break;
  }
  switch (page) {
    case PAGE_MAIN:   drawMain();   break;
    case PAGE_TRIP:   drawTrip();   break;
    case PAGE_HEALTH: drawBattery(); break;
    case PAGE_CELLS:  drawCells();  break;
    case PAGE_LINK:   drawLink();   break;
  }
}

// Draw strip by strip; send only the strips that changed.
static void render(Mode mode) {
  static uint32_t shown[STRIPS] = {};
  const int rows = H / STRIPS;
  for (int s = 0; s < STRIPS; s++) {
    stripTop = s * rows; stripEnd = stripTop + rows;
    memset(strip, 0, sizeof strip);
    drawStrip(mode);
#ifdef UI_TEST
    testStrip(strip, stripTop, rows, W);
#endif
    uint32_t h = 2166136261u;                                // FNV-1a
    for (int i = 0; i < W * rows; i++) h = (h ^ strip[i]) * 16777619u;
    if (h == shown[s] && !redrawAll) continue;
    shown[s] = h;
    lcd::show(strip, stripTop, W, rows);
  }
  redrawAll = false;
}

static void message(const char* a, const char* b) { messageBig = a; messageSmall = b; render(MODE_MESSAGE); }

// =====================================================================
// Touch and button
// =====================================================================
static const uint32_t MENU_HOLD_MS = 800;  // finger: settings menu
static const uint32_t HOLD_MS = 5000;      // BOOT button: setup network (in setup, finger or button: leave)

// Where the finger is on the screen as it is turned now.
static void toScreen(int x, int y, int& sx, int& sy) {
  switch (panelRotation()) {               // same turns as Waveshare's touch code
    case 0:  sx = lcd::PANEL_W - 1 - x; sy = y; break;
    case 1:  sx = y; sy = x; break;
    case 2:  sx = x; sy = lcd::PANEL_H - 1 - y; break;
    default: sx = lcd::PANEL_H - 1 - y; sy = lcd::PANEL_W - 1 - x; break;
  }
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
  static bool down = false, byButton = false, handled = false;
  static int sx = 0, sy = 0;
  static uint8_t misses = 0;
  auto holding = [&]() { return down && (byButton || netSetupMode()) && millis() - downAt > 1500; };
  if (menu != MENU_NONE && !down && millis() - menuUsedAt > MENU_MS) { menuClose(); redraw = true; }
  if (millis() - lastRead < 30) return holding();
  lastRead = millis();
  int x = 0, y = 0;
  const bool button = digitalRead(BUTTON_PIN) == LOW;
  bool finger = false;
  if (lcd::touchEvent || down) { lcd::touchEvent = false; finger = lcd::touchRead(x, y); }
  if (button || finger) {
    misses = 0;
    if (!down) {
      down = true; handled = false; downAt = millis(); byButton = button;
      if (finger) toScreen(x, y, sx, sy);
    }
    const uint32_t held = millis() - downAt;
    if ((byButton || netSetupMode()) && held > HOLD_MS) {
      if (netSetupMode()) { message("Leaving setup...", ""); ESP.restart(); }
      if (menu != MENU_NONE) menuClose();
      startSetup();
    } else if (!byButton && !netSetupMode() && !handled && menu == MENU_NONE && held > MENU_HOLD_MS) {
      menuOpen(MENU_MAIN);
      menuUsedAt = millis();
      handled = true;                      // letting go isn't a tap
      redraw = true;
    }
  } else if (down && ++misses >= 3) {      // three empty reads: really let go
    down = false;
    redraw = true;
    if (handled) return false;
    if (menu != MENU_NONE) {
      menuUsedAt = millis();
      if (byButton) { if (millis() - downAt < 1500) menuBack(); }
      else menuTap(sx, sy);
      if (menu == MENU_NONE) wakeUntil = millis() + 30000;   // back to the pages
    } else if (millis() - downAt < 1500) tap(byButton || sx >= W / 3);
  }
  return holding();
}

// Called from the main loop and from inside blocking waits.
// Backlight, 0..255: dimmer at night by the clock, full while the time isn't known.
static int wantedLight() {
  if (settings.nightPct >= 100 || !clockValid()) return 255;
  const time_t t = clockNow();
  struct tm lt;
  localtime_r(&t, &lt);
  const int m = lt.tm_hour * 60 + lt.tm_min, from = settings.nightFrom, to = settings.nightTo;
  const bool night = from <= to ? m >= from && m < to : m >= from || m < to;     // usually runs past midnight
  return night ? settings.nightPct * 255 / 100 : 255;
}
static void light(bool now) {              // fades over about 2 seconds
  static int level = 0;
  static uint32_t at = 0;
  if (!now && millis() - at < 40) return;
  at = millis();
  const int want = wantedLight(), next = now ? want : level + std::max(-5, std::min(5, want - level));
  if (next != level || now) analogWrite(lcd::PIN_BL, level = next);
}

void uiService() {
  light(false);
  static uint32_t lastDraw = 0;
  bool redraw = false;
  const bool holding = readInput(redraw);
  if (!redraw && millis() - lastDraw < 250) return;
  lastDraw = millis();
  if (holding) { message("Keep holding", netSetupMode() ? "to leave setup" : "for Wi-Fi setup"); return; }
  render(currentMode());
}

void uiBegin() {
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);                // log goes over USB: never wait when no computer is listening
#endif
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  Wire.begin(lcd::PIN_SDA, lcd::PIN_SCL);  // also used by the optional clock (clock.cpp)
  const bool wide = (settings.screenRot & 1) == 0;
  W = wide ? lcd::PANEL_H : lcd::PANEL_W;
  H = wide ? lcd::PANEL_W : lcd::PANEL_H;
  lcd::begin(panelRotation());
  const uint32_t t0 = millis();
  render(currentMode());
  Serial.printf("[lcd] first picture took %u ms\n", (unsigned)(millis() - t0));
  light(true);
  lcd::touchBegin();
}
#endif  // BOARD_WAVESHARE_C6_147
