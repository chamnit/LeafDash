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
#include "trip.h"
#include "net.h"
#include "units.h"
#include "storage.h"
#include "clock.h"
#include "metrics.h"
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
                   TILE = 0x0C1028, INDIGO = 0x2A2C9E, ACCENT = 0x24B0DE, DEEP = 0x0F5195,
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
// Rounded box in one flat color. (Dark shading looks blotchy: the screen has
// too few dark steps.)
static void box(int x, int y, int w, int h, int r, Color c) {
  for (int j = std::max(y, stripTop); j < std::min(y + h, stripEnd); j++) {
    const int dy = j < y + r ? y + r - j : j >= y + h - r ? j - (y + h - r - 1) : 0;
    for (int i = x; i < x + w; i++) {
      const int dx = i < x + r ? x + r - i : i >= x + w - r ? i - (x + w - r - 1) : 0;
      dot(i, j, c, dx && dy ? inside(dx * dx + dy * dy, r * 16) : 255);
    }
  }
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
static Font const LABEL = &FONT_LABEL, SMALL = &FONT_SMALL, MID = &FONT_MID, MEDIUM = &FONT_MEDIUM, LARGE = &FONT_LARGE, BIG = &FONT_BIG, GIANT = &FONT_HUGE;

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
static void centeredName(int y, const String& s, Font big, int cx = 0, int room = 0) {
  if (!room) { cx = W / 2; room = W - 24; }
  const int len = s.length();
  if (textWidth(SMALL, s) <= room) { textAt(cx, y, s, big, room); return; }
  int cut = 0;                             // last space that leaves a first line that fits
  for (int i = 1; i < len; i++) if (s[i] == ' ' && textWidth(SMALL, s.substring(0, i)) <= room) cut = i;
  int skip = 1;
  if (!cut) { cut = len / 2; skip = 0; }
  textAt(cx, y - 9, s.substring(0, cut), SMALL, room);
  textAt(cx, y + 9, s.substring(cut + skip, len), SMALL, room);
}

// =====================================================================
// Building blocks
// =====================================================================
// The thin lines between values (setup page: Accent color).
static Color accent() {
  static const Color C[ACCENT_COLORS] = { WHITE, ACCENT, INDIGO, 0x89FE05, AMBER, RED, BLACK };   // the last one = none
  return C[settings.accent < ACCENT_COLORS ? settings.accent : 0];
}
static void panel(int x, int y, int w, int h) {
  noteBox(x, y, w, h, "[tile box]");
  box(x, y, w, h, 6, TILE);
  fillRect(x, y + 5, 2, h - 10, accent());
}
// Line under a page title: red, fading into the dash's indigo.
static void divider(int y) {
  for (int i = 0; i < W; i++) fillRect(i, y, 1, 2, mix(RED, INDIGO, (i - W / 5) * 256 / (W / 2)));
}

static const int HEAD = 24;                // page title height
static const int EDGE = 6;                 // screen edge to content
struct Line { const char* label; String value; Color color = WHITE; };

// Every page is split by the golden ratio (1.618), and the larger part again:
// main number, graphic, small values. Landscape also splits left from right.
static int golden(int n) { return (n * 618 + 500) / 1000; }                // the larger part of n
struct Zones { int graphic, values; };     // rows where these start; the main number is above them
static Zones zones(int top) {
  const int upper = golden(H - top);
  return { top + golden(upper), top + upper };
}
static int splitX() { return golden(W); }  // landscape: where the right-hand part starts (198)

// One value with its label above it, a thin accent line in front.
static const int BLOCK_GAP = 9;
static void item(int x, int base, int room, const Line& l, Font f) {
  const int top = base - capHeight(f) - BLOCK_GAP - capHeight(LABEL);
  fillRect(x, top - 1, 2, base - top + 2, accent());
  text(LABEL, x + 9, top + capHeight(LABEL), fitText(LABEL, l.label, room), GREY);
  Font g = fitFont(f, l.value, room);
  text(g, x + 9, base, fitText(g, l.value, room), l.color);
}

// The small values, from row y to the bottom, in `cols` columns. One column
// puts label and value on one line. All values get the same text size; only one
// that is far too long shrinks alone.
static void columns(const Line* l, int n, int y, int cols) {
  const int rows = (n + cols - 1) / cols, h = (H - 3 - y) / rows;
  auto left = [&](int c) {                 // in landscape the last of 2 or 3 columns starts at the golden split
    if (landscape() && cols < 4 && c < cols) return EDGE + c * (splitX() - EDGE) / (cols - 1);
    return EDGE + c * (W - 2 * EDGE) / cols;
  };
  auto roomFor = [&](int i) { return cols == 1 ? W - 2 * EDGE - 17 - textWidth(LABEL, l[i].label) : left(i % cols + 1) - left(i % cols) - 12; };
  Font f = MEDIUM;
  for (int i = 0; i < n; i++) if (l[i].label) {
    Font g = fitFont(MEDIUM, l[i].value, roomFor(i));
    if (capHeight(g) < capHeight(f)) f = capHeight(g) < capHeight(MID) ? MID : g;
  }
  for (int i = 0; i < n; i++) if (l[i].label) {
    const int top = y + i / cols * h, x = left(i % cols);
    if (cols > 1) { item(x, top + (h + capHeight(LABEL) + BLOCK_GAP + capHeight(f)) / 2, roomFor(i), l[i], f); continue; }
    const int base = top + (h + capHeight(f)) / 2;
    Font g = fitFont(f, l[i].value, roomFor(i));
    const String v = fitText(g, l[i].value, roomFor(i));
    fillRect(x, base - capHeight(f) - 2, 2, capHeight(f) + 4, accent());
    text(LABEL, x + 9, base, l[i].label, GREY);
    text(g, W - EDGE - textWidth(g, v), base, v, l[i].color);
  }
}

// The number that matters most, its partner to the right (landscape) or under it.
static void hero(int top, const String& value, const String& unit, const String& label2, const String& value2) {
  const int h = zones(top).graphic - top, room = (landscape() ? splitX() : W) - 2 * EDGE;
  const int base = top + ((landscape() ? h : golden(h)) + capHeight(GIANT)) / 2;
  Font f = fitFont(GIANT, value, unit.length() ? room - 6 - textWidth(LABEL, unit) : room);
  text(f, EDGE, base, value);
  const int left = room - textWidth(f, value) - 6;
  Font u = fitFont(MEDIUM, unit, left);
  if (unit.length() && textWidth(u, unit) <= left) text(u, EDGE + textWidth(f, value) + 6, base, unit, GREY);
  if (!value2.length()) return;
  if (landscape()) { item(splitX(), base, W - EDGE - splitX() - 9, { label2.c_str(), value2 }, LARGE); return; }
  const int base2 = top + golden(h) + (h - golden(h) + capHeight(MEDIUM)) / 2 - 2, room2 = W - 2 * EDGE - 8 - textWidth(LABEL, label2);
  Font g = fitFont(MEDIUM, value2, room2);
  text(LABEL, EDGE, base2, label2, GREY);
  text(g, W - EDGE - textWidth(g, value2), base2, value2);
}

// 12 segments like the dash's charge gauge: white on top, fading down.
// level = 0..256. redEnd marks the empty end in red.
// Each of the 12 is a golden rectangle: lying in landscape, upright in portrait.
static int barH() { return landscape() ? 15 : 18; }
static void levelBar(int y, int level, Color c, bool redEnd, int segments = 12) {
  const int w = W - 2 * EDGE, lit = level * w / 256;
  const int BAR_H = barH();
  const Color low = c == ACCENT ? DEEP : mix(BLACK, c, 130);
  noteBox(EDGE, y, w, BAR_H, "[bar]");
  for (int i = 0; i < w; i++) {
    const int seg = i * segments / w;
    if ((i + 2) * segments / w != seg && seg < segments - 1) continue;       // 2 pixel gap
    for (int j = 0; j < BAR_H; j++) {
      Color k = i < lit ? mix(c, low, j * 256 / BAR_H) : TRACK;
      if (j < 3 && redEnd && !seg) k = RED; else if (j < 3 && i < lit) k = WHITE;
      dot(EDGE + i, y + j, k, 255);
    }
  }
}

static void levelBarIn(const Zones& z, int level, Color c, bool redEnd) { levelBar((z.graphic + z.values - barH()) / 2, level, c, redEnd); }

// Lights up with each fresh reading; amber when the car or dongle is silent.
static bool live() { return leaf.g1 && millis() - leaf.g1At < 5000 && linkState == LINK_RUN; }
static void heartbeat(int x, int y) {
  static bool beat = false;
  static uint32_t beatAt = 0;
  if (leaf.g1At != beatAt) { beatAt = leaf.g1At; beat = !beat; }
  disc(x, y, 3, !live() ? AMBER : beat ? ACCENT : mix(BLACK, ACCENT, 90));
  noteBox(x - 3, y - 3, 7, 7, "[heartbeat]");
}
static const char* silentText() { return linkState == LINK_RUN ? "no data" : linkText(); }

static void header(const char* title) {
  noteBox(0, 0, W, HEAD, "[header box]");
  text(SMALL, 9, 17, title, GREY);
  heartbeat(W - 12, HEAD / 2);
  divider(HEAD - 2);
  if (!live()) text(LABEL, W - 22 - textWidth(LABEL, silentText()), 17, silentText(), AMBER);
}

// Power as a row of circles like the dash's power meter: 4 for regen (7.5 kW
// each), one for zero, 9 for power (9 kW each). The white dot shows where it is.
static void powerStrip(int y) {            // y = middle of the circles
  const bool ok = fresh(leaf.g2, leaf.g2At) && leaf.packV > 0 && fresh(leaf.g1, leaf.g1At);
  const float kw = ok ? livePowerKw() : 0;
  const String v = ok ? String((int)lroundf(fabsf(kw))) + " kW" : String("--");
  const char* label = kw < 0 ? "Regen" : "Power";
  // Landscape: figures right of the golden split. Portrait: above the circles.
  const int tx = landscape() ? splitX() + 9 : EDGE, r = 5, w = (landscape() ? splitX() : W) - 2 * EDGE;
  Font f = fitFont(MEDIUM, "120 kW", W - EDGE - tx - textWidth(LABEL, "Power") - 6);       // same size at any power
  const int base = landscape() ? y + capHeight(f) / 2 : y - 13;
  text(LABEL, tx, base, label, GREY);
  text(f, W - EDGE - textWidth(f, v), base, v, kw < 0 ? ACCENT : WHITE);
  const int pitch = (w - 2 * r - 1) / 13, x0 = EDGE + r;
  const int at = kw > 0 ? std::min(13, 4 + (int)lroundf(kw / 9)) : std::max(0, 4 - (int)lroundf(-kw / 7.5f));
  noteBox(x0 - r, y - r, pitch * 13 + 2 * r + 1, 2 * r + 1, "[power]");
  for (int i = 0; i < 14; i++) {
    disc(x0 + i * pitch, y, r, i == 4 ? WHITE : i < 4 ? DEEP : ACCENT);      // white circle = zero
    disc(x0 + i * pitch, y, r - 1, BLACK);
    if (ok && i == at) disc(x0 + i * pitch, y, r - 2, WHITE);
  }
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

static int socLevel() { return fresh(leaf.g1, leaf.g1At) ? std::max(0, std::min(256, (int)lroundf(leaf.socPct * 2.56f))) : 0; }

// The bar is always the charge. The six areas are the ones picked in settings.
static void drawMain() {
  String v, unit, suffix, v2, label2;
  uint8_t id = settings.slots[SLOT_SMALL];
  if (id != M_BLANK) {
    metricValue(id, v2, unit, suffix);
    label2 = metricShort(id);
    if (unit.length() && label2 != unit.c_str()) v2 += " " + unit;
  }
  id = settings.slots[SLOT_BIG];
  if (id != M_BLANK) metricValue(id, v, unit, suffix); else { v = ""; unit = ""; }
  if (!unit.length() && id != M_BLANK) unit = metricShort(id);
  const Zones z = zones(0);
  hero(0, v, unit, label2, v2);
  heartbeat(W - 7, 7);
  if (!live()) text(LABEL, W - 15 - textWidth(LABEL, silentText()), 12, silentText(), AMBER);
  levelBar(z.graphic + 2, socLevel(), chargeColor(), true);
  powerStrip(z.values - (landscape() ? 9 : 11));
  Line l[4];
  const int room = (W - 2 * EDGE) / (landscape() ? 4 : 2) - 12;
  for (int i = 0; i < 4; i++) {
    id = settings.slots[SLOT_ROW1 + i];
    if (id == M_BLANK) { l[i] = { nullptr, "" }; continue; }
    const bool ok = metricValue(id, v, unit, suffix);
    if (ok && unit.length() && textWidth(MID, v + unit) <= room) v += unit;
    l[i] = { metricShort(id), v, id == M_TEMP ? tempColor() : WHITE };
  }
  columns(l, 4, z.values, landscape() ? 4 : 2);
}

static void drawHealth() {
  header("BATTERY");
  const bool g1 = fresh(leaf.g1, leaf.g1At), g4 = fresh(leaf.g4, leaf.g4At);
  // The battery's own SOH once read, else Ah / new Ah. The dash shows the same thing as 12 small bars.
  const Zones z = zones(HEAD);
  hero(HEAD, val(g1, String(leaf.sohPct, 1)), "% SOH", "Capacity", val(g1, String(leaf.ah, 2) + " Ah"));
  levelBarIn(z, g1 ? std::max(0, std::min(256, (int)lroundf(leaf.sohPct * 2.56f))) : 0, ACCENT, false);
  const Line l[] = {
    { "Hx", val(g1, String(leaf.hxPct, 1) + "%") },
    { "Temp", val(g4, fmtTemp(leaf.tMin) + "-" + fmtTemp(leaf.tMax) + tempUnit()), tempColor() },
    { "12V", val(g1 && leaf.v12 > 0, String(leaf.v12, 2) + "V") },
  };
  columns(l, 3, z.values, landscape() ? 3 : 1);
}

// The trip running now, or the last one saved.
struct TripFigures { bool distOk; float dist, kwh, soc; uint32_t mins; };
static bool tripFigures(TripFigures& t) {
  if (tripLive.active) {
    t = { tripLive.distanceKnown, (float)metresTo(tripLive.distanceM), (tripLive.whUsed - tripLive.whIn) / 1000.0f,
          tripLive.socStart - leaf.socPct, (uint32_t)((millis() - tripLive.startMs) / 60000) };
    return true;
  }
  TripRec r;
  const uint32_t n = storageTripCount();
  if (!n || !storageReadTrip(n - 1, r)) return false;
  uint32_t m;
  t.distOk = tripMetres(r, m); t.dist = metresTo(m);
  t.kwh = ((float)r.whUsed - (float)r.whIn) / 1000.0f; t.soc = (r.socStart - (int)r.socEnd) / 100.0f; t.mins = r.durationS / 60;
  return true;
}
static String tripEff(const TripFigures& t) { return val(t.distOk && t.kwh > 0.05f, String(t.dist / t.kwh, 1)); }
static String tripTime(const TripFigures& t) { return t.mins < 60 ? String((unsigned)t.mins) + " min" : String((unsigned)(t.mins / 60)) + "h " + String((unsigned)(t.mins % 60)) + "m"; }

// Efficiency along this drive: one bar per quarter mile (or km), newest on the
// right, white line = trip average. Full height = twice the average. A faint
// full bar took no energy (downhill).
static void tripChart(int y, int h, float avg) {
  static float seg[SEG_MAX];
  const int w = W - 2 * EDGE, n = tripSegments(seg, std::min(SEG_MAX, w / 5));
  noteBox(EDGE, y, w, h, "[chart]");
  const int pitch = n ? std::max(5, std::min(12, w / n)) : 0;
  for (int i = 0; i < n; i++) {
    const float e = metresTo(seg[i]);
    const bool free = seg[i] >= SEG_REGEN;
    const int b = free ? h : std::max(2, std::min(h, (int)lroundf(e / (2 * avg) * h)));
    const int x = EDGE + i * pitch;
    for (int j = 0; j < b; j++) fillRect(x, y + h - 1 - j, pitch - 2, 1, free ? TRACK : mix(DEEP, ACCENT, j * 512 / h));
  }
  if (n) fillRect(EDGE, y + h / 2, w, 1, WHITE);
  fillRect(EDGE, y + h, w, 1, INDIGO);
  if (!n) text(LABEL, EDGE, y + h / 2 + 5, "Chart starts soon", GREY);
}

static void drawTrip() {
  header(tripLive.active ? "TRIP" : "LAST TRIP");
  TripFigures t;
  if (!tripFigures(t)) { centered(H / 2 + 14, "No trips yet", LARGE, GREY); return; }
  const String u = distName();
  const Zones z = zones(HEAD);
  hero(HEAD, tripEff(t), u + "/kWh", "Distance", val(t.distOk, fmtDist(t.dist) + " " + u));
  const Line l[] = {
    { "Energy", String(t.kwh, 1) + " kWh" },
    { "Charge", (t.soc >= 0.05f ? String("-") : String("")) + String(fabsf(t.soc), 1) + "%" },
    { "Time", tripTime(t) },
  };
  if (tripLive.active) tripChart(z.graphic + 3, z.values - z.graphic - 6, t.distOk && t.kwh > 0.05f ? t.dist / t.kwh : 4);
  columns(l, 3, tripLive.active ? z.values : z.graphic, landscape() ? 3 : 1);
}

// All 96 cells as bars, stretched between the lowest and highest. Two rows of
// 48 in portrait. The lowest cell is white.
static void drawCells() {
  header("CELLS");
  const bool g2 = fresh(leaf.g2, leaf.g2At) && leaf.cellMax > 0;
  const int rows = landscape() ? 1 : 2, per = 96 / rows, gap = 10, top = HEAD + 8, y = zones(HEAD).values;
  const int bh = (y - 4 - top - (rows - 1) * gap) / rows;
  const int x0 = (W - per * 3) / 2;
  int low = 0;
  for (int i = 1; i < 96; i++) if (leaf.cells[i] && (!leaf.cells[low] || leaf.cells[i] < leaf.cells[low])) low = i;
  for (int i = 0; g2 && i < 96; i++) {
    if (!leaf.cells[i]) continue;
    const int range = std::max(1, leaf.cellMax - leaf.cellMin);
    const int up = std::max(0, std::min(range, (int)leaf.cells[i] - (int)leaf.cellMin));
    const int n = 10 + (bh - 10) * up / range, x = x0 + (i % per) * 3, bottom = top + (i / per) * (bh + gap) + bh;
    fillRect(x, bottom - n, 2, n, i == low ? WHITE : mix(DEEP, ACCENT, up * 256 / range));
  }
  noteBox(x0, top - 6, per * 3, rows * bh + (rows - 1) * gap + 6, "[cells]");
  const String lo = val(g2, String((int)leaf.cellMin)), hi = val(g2, String((int)leaf.cellMax));
  const String spread = val(g2, String((int)leaf.cellMax - (int)leaf.cellMin) + "mV"), lowest = val(g2, String("#") + String(low + 1));
  const Line l[] = { { "Spread", spread }, { "Lowest", lowest }, { "Low mV", lo }, { "High mV", hi } };
  columns(l, 4, y, landscape() ? 4 : 2);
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
  // Landscape: labels in the smaller part, values start at the golden split.
  const int h = (H - HEAD - 2) / 5, x = landscape() ? W - splitX() : EDGE, room = W - EDGE - x;
  Font f = MEDIUM;
  for (const Line& i : l) { Font g = fitFont(MEDIUM, i.value, room); if (capHeight(g) < capHeight(f)) f = capHeight(g) < capHeight(MID) ? MID : g; }
  for (int i = 0; i < 5; i++) {
    const int y = HEAD + 1 + i * h, block = capHeight(LABEL) + BLOCK_GAP + capHeight(f);
    if (i) fillRect(EDGE, y, W - 2 * EDGE, 1, TRACK);
    const int base = y + (h + (landscape() ? capHeight(f) : block)) / 2;
    text(LABEL, EDGE, landscape() ? base : base - capHeight(f) - BLOCK_GAP, l[i].label, GREY);
    Font g = fitFont(f, l[i].value, room);
    text(g, x, base, fitText(g, l[i].value, room));
  }
}

static void drawCharge() {
  header("CHARGING");
  const Zones z = zones(HEAD);
  hero(HEAD, String(chargeLive.kw, 1), "kW", "Charge", String(leaf.socPct, 1) + "%");
  levelBarIn(z, socLevel(), chargeColor(), true);
  // Time to 80% (to 100% above that), from usable energy and the power now.
  const int target = leaf.socPct < 80 ? 80 : 100;
  String left = "--";
  if (chargeLive.kw > 0.5f && leaf.ah > 0) {
    const int mins = (int)((target - leaf.socPct) / 100 * leaf.ah * PACK_NOMINAL_V / 1000 / chargeLive.kw * 60);
    left = mins < 60 ? String(mins) + " min" : String(mins / 60) + "h " + String(mins % 60) + "m";
  }
  const Line l[] = {
    { target == 80 ? "To 80%" : "To 100%", left },
    { "Added", String(chargeLive.whAdded / 1000, 1) + " kWh" },
    { "Temp", val(fresh(leaf.g4, leaf.g4At), fmtTemp(leaf.tMax) + tempUnit()), tempColor() },
  };
  columns(l, 3, z.values, landscape() ? 3 : 1);
}

// What you'd want to know when you park: it's saved, and how the trip went.
static void drawSaved() {
  const int r = 17, cx = EDGE + r + 2, split = H - golden(H), cy = split / 2;
  disc(cx, cy, r, ACCENT);
  disc(cx, cy, r - 2, BLACK);
  line(cx - 7, cy + 1, cx - 2, cy + 6, 1, WHITE);
  line(cx - 2, cy + 6, cx + 7, cy - 5, 1, WHITE);
  noteBox(cx - r, cy - r, 2 * r + 1, 2 * r + 1, "[tick]");
  const int x = cx + r + 12;
  text(fitFont(LARGE, "Trip saved", W - EDGE - x), x, cy + 1, "Trip saved");
  text(LABEL, x, cy + 21, "Safe to switch off", GREY);
  divider(split - 2);
  TripFigures t;
  if (!tripFigures(t)) return;
  const String u = distName();
  const Line l[] = {
    { "Distance", val(t.distOk, fmtDist(t.dist) + " " + u) }, { landscape() ? u.length() == 2 && u[0] == 'k' ? "km per kWh" : "Miles per kWh" : "Efficiency", tripEff(t) },
    { "Energy", String(t.kwh, 1) + " kWh" }, { "Time", tripTime(t) },
  };
  columns(l, 4, split + 2, landscape() ? 2 : 1);
}

static void drawSetup() {
  noteBox(0, 0, W, HEAD, "[header box]");
  text(SMALL, 9, 17, "LEAFDASH SETUP", GREY);
  divider(HEAD - 2);
  // Two golden rectangles, side by side or one above the other.
  const bool wide = landscape();
  const int w = wide ? (W - 12) / 2 : W - 8, h = golden(w), y1 = HEAD + (wide ? 12 : 10), x2 = wide ? 8 + w : 4, y2 = wide ? y1 : y1 + h + 10;
  panel(4, y1, w, h);
  textAt(4 + w / 2, y1 + 24, "1. Join this Wi-Fi", LABEL, w - 16, GREY);
  centeredName(y1 + golden(h) + 9, netStatus.apName, MEDIUM, 4 + w / 2, w - 16);
  panel(x2, y2, w, h);
  textAt(x2 + w / 2, y2 + 24, "2. Open in a browser", LABEL, w - 16, GREY);
  textAt(x2 + w / 2, y2 + golden(h) + 9, "192.168.4.1", MEDIUM, w - 16);
  centered(H - 7, "Hold to cancel", LABEL, GREY);
}

static void drawStatus() {
  const int filled = linkState == LINK_SCAN ? 0 : linkState == LINK_CONNECT ? 1 : linkState == LINK_INIT ? 2 : 3;
  const int cy = landscape() ? golden(H) : H - golden(H);    // the bar sits on a golden line
  centeredName(cy - 26, settings.name.length() ? settings.name : String("LeafDash"), LARGE);
  levelBar(cy, filled * 256 / 3, ACCENT, false, 3);          // connecting, setting up, loading
  const char* msg = "Loading data...";
  if (linkState == LINK_SCAN) msg = lastError.indexOf("found") < 0 ? "Searching dongle..." : (scanCount & 1) ? "Dongle not found" : "Phone app using it?";
  else if (linkState == LINK_CONNECT) msg = "Connecting...";
  else if (linkState == LINK_INIT) msg = "Setting up dongle...";
  centered(cy + barH() + 28, msg, LABEL, linkState == LINK_SCAN && lastError.indexOf("found") >= 0 ? AMBER : GREY);
}

// Same rules as the other screens: data while a trip runs, "Trip saved" after
// Park, a status screen at power-on. A tap shows the pages for 30 s.
enum Mode : uint8_t { MODE_DATA, MODE_SAVED, MODE_STATUS, MODE_SETUP, MODE_CHARGE, MODE_MESSAGE };
static uint32_t wakeUntil = 0;
static const char *messageBig = "", *messageSmall = "";

static Mode currentMode() {
  static bool tripSeen = false;
  if (netSetupMode()) return MODE_SETUP;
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
    case MODE_MESSAGE:
      centered(H / 2 - 4, messageBig, LARGE);
      centered(H / 2 + 26, messageSmall, LABEL, GREY);
      return;
    case MODE_DATA: break;
  }
  switch (page) {
    case PAGE_MAIN:   drawMain();   break;
    case PAGE_TRIP:   drawTrip();   break;
    case PAGE_HEALTH: drawHealth(); break;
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
    if (h == shown[s]) continue;
    shown[s] = h;
    lcd::show(strip, stripTop, W, rows);
  }
}

static void message(const char* a, const char* b) { messageBig = a; messageSmall = b; render(MODE_MESSAGE); }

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
  digitalWrite(lcd::PIN_BL, HIGH);
  lcd::touchBegin();
}
#endif  // BOARD_WAVESHARE_C6_147
