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
#include <math.h>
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

// Colors are 0xRRGGBB.
typedef uint32_t Color;
static const Color BLACK = 0x000000, WHITE = 0xFFFFFF, GREY = 0x9FB0BC, TRACK = 0x26303A,
                   GREEN = 0x2EE59D, CYAN = 0x22D3EE, BLUE = 0x5B9DFF, VIOLET = 0xA78BFA,
                   PINK = 0xFF6FB5, AMBER = 0xFFC233, ORANGE = 0xFF8A3D, RED = 0xFF5252;

// a to b, t = 0..256.
static Color mix(Color a, Color b, int t) {
  t = std::max(0, std::min(256, t));
  const int r = (a >> 16) + ((int)(b >> 16) - (int)(a >> 16)) * t / 256;
  const int g = (a >> 8 & 255) + ((int)(b >> 8 & 255) - (int)(a >> 8 & 255)) * t / 256;
  const int l = (a & 255) + ((int)(b & 255) - (int)(a & 255)) * t / 256;
  return (Color)r << 16 | (Color)g << 8 | (Color)l;
}
// Low to high: red, amber, green, cyan. t = 0..256.
static Color levelColor(int t) {
  return t < 64 ? mix(RED, AMBER, t * 4) : t < 128 ? mix(AMBER, GREEN, (t - 64) * 4) : mix(GREEN, CYAN, (t - 128) * 2);
}
// Pack temperature: blue at 0 C, green at 20, amber at 35, red from 50.
static Color tempColor(int c) {
  return c < 20 ? mix(BLUE, GREEN, c * 256 / 20) : c < 35 ? mix(GREEN, AMBER, (c - 20) * 256 / 15) : mix(AMBER, RED, (c - 35) * 256 / 15);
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
// The screen has only 32 to 64 steps per color, so slow shading shows bands. A
// fine fixed pattern of slightly brighter pixels hides them.
static Color dither(Color c, int x, int y) {
  static const uint8_t P[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
  const int d = P[(y & 3) * 4 + (x & 3)] / 2;                // 0..7, one step of red and blue
  return (Color)std::min(255, (int)(c >> 16) + d) << 16 | (Color)std::min(255, (int)(c >> 8 & 255) + d / 2) << 8 | (Color)std::min(255, (int)(c & 255) + d);
}
// Rounded box, shading from color a on the left to b on the right.
static void box(int x, int y, int w, int h, int r, Color a, Color b) {
  for (int j = std::max(y, stripTop); j < std::min(y + h, stripEnd); j++) {
    const int dy = j < y + r ? y + r - j : j >= y + h - r ? j - (y + h - r - 1) : 0;
    for (int i = x; i < x + w; i++) {
      const int dx = i < x + r ? x + r - i : i >= x + w - r ? i - (x + w - r - 1) : 0;
      dot(i, j, a == b ? a : dither(mix(a, b, (i - x) * 256 / w), i, j), dx && dy ? inside(dx * dx + dy * dy, r * 16) : 255);
    }
  }
}

// Direction of a point: 0..4095 for a full turn, clockwise from the right.
static int angleOf(int dx, int dy) {
  const int ax = abs(dx), ay = abs(dy);
  if (!ax && !ay) return 0;
  const int z = std::min(ax, ay) * 1024 / std::max(ax, ay);
  int a = z * (634 - (125 * z / 1024) * z / 1024) / 1024;    // good to about 0.3 degrees
  if (ay > ax) a = 1024 - a;
  if (dx < 0) a = 2048 - a;
  return (dy < 0 ? 4096 - a : a) & 4095;
}
// Gauge ring, open at the bottom (three quarters of a turn). level = 0..256
// lights it up to there, in levelColor() or one color.
static void ring(int cx, int cy, int r, int thick, int level, Color one = 0) {
  noteBox(cx - r, cy - r, 2 * r + 1, 2 * r + 1, "[ring box]");
  const int lit = level * 3072 / 256, r16 = r * 16, in16 = (r - thick) * 16;
  for (int j = std::max(cy - r, stripTop); j <= std::min(cy + r, stripEnd - 1); j++)
    for (int i = cx - r; i <= cx + r; i++) {
      const int dx = i - cx, dy = j - cy, d2 = dx * dx + dy * dy;
      if (d2 > (r + 1) * (r + 1) || d2 < (r - thick - 1) * (r - thick - 1)) continue;
      const int along = (angleOf(dx, dy) - 1536) & 4095;     // from the lower left, clockwise
      if (along > 3072) continue;
      const Color c = along >= lit ? TRACK : one ? one : levelColor(along * 256 / 3072);
      dot(i, j, c, std::min(inside(d2, r16), 255 - inside(d2, in16)));
    }
  // Round ends
  auto end = [&](int along, Color c) {
    const float a = (1536 + along) * 2 * (float)M_PI / 4096, m = r - thick / 2.0f;
    disc(cx + lroundf(m * cosf(a)), cy + lroundf(m * sinf(a)), thick / 2, c);
  };
  end(3072, level >= 256 ? (one ? one : levelColor(256)) : TRACK);
  end(0, level > 0 ? (one ? one : levelColor(0)) : TRACK);
  if (level > 0) end(lit, one ? one : levelColor(level));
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
// A value on a tinted tile. Label beside the value, or above it on tall tiles.
static void tile(int x, int y, int w, int h, const String& label, const String& value, Color c) {
  noteBox(x, y, w, h, "[tile box]");
  box(x, y, w, h, 7, mix(BLACK, c, 92), mix(BLACK, c, 40));
  box(x, y + 6, 4, h - 12, 2, c, c);
  const Color lc = mix(c, WHITE, 90);
  if (h >= 42) {
    text(LABEL, x + 11, y + 17, fitText(LABEL, label, w - 16), lc);
    Font f = fitFont(h >= 60 ? LARGE : MEDIUM, value, w - 16);
    const String v = fitText(f, value, w - 16);
    text(f, x + w - 7 - textWidth(f, v), y + h - 9, v);
    return;
  }
  text(LABEL, x + 11, y + h / 2 + 6, label, lc);
  const int room = w - 24 - textWidth(LABEL, label);
  Font f = fitFont(MEDIUM, value, room);
  const String v = fitText(f, value, room);
  text(f, x + w - 7 - textWidth(f, v), y + h / 2 + 8, v);
}

// Lights up with each fresh reading; amber when the car or dongle is silent.
static bool live() { return leaf.g1 && millis() - leaf.g1At < 5000 && linkState == LINK_RUN; }
static void heartbeat(int x, int y, Color on) {
  static bool beat = false;
  static uint32_t beatAt = 0;
  if (leaf.g1At != beatAt) { beatAt = leaf.g1At; beat = !beat; }
  disc(x, y, 5, !live() ? AMBER : beat ? on : mix(BLACK, on, 100));
  noteBox(x - 5, y - 5, 11, 11, "[heartbeat]");
}
static const char* silentText() { return linkState == LINK_RUN ? "no data" : linkText(); }

static const int HEAD = 24;
static void header(const char* title, Color c) {
  noteBox(0, 0, W, HEAD, "[header box]");
  box(0, 0, W, HEAD, 0, mix(BLACK, c, 215), mix(BLACK, c, 60));
  text(SMALL, 9, 17, title);
  heartbeat(W - 12, HEAD / 2, WHITE);
  if (!live()) text(LABEL, W - 24 - textWidth(LABEL, silentText()), 17, silentText());
}

// Power: out of the battery to the right (amber to red), into it to the left (green).
static void powerTile(int x, int y, int w, int h) {
  const bool ok = fresh(leaf.g2, leaf.g2At) && leaf.packV > 0 && fresh(leaf.g1, leaf.g1At);
  const float kw = ok ? livePowerKw() : 0;
  noteBox(x, y, w, h, "[tile box]");
  box(x, y, w, h, 7, 0x1B2430, 0x1B2430);
  text(LABEL, x + 11, y + 16, kw < 0 ? "Regen" : "Power", GREY);
  const String v = ok ? String((int)lroundf(fabsf(kw))) + " kW" : String("--");
  text(MEDIUM, x + w - 7 - textWidth(MEDIUM, v), y + 20, v, kw < 0 ? GREEN : WHITE);
  const int bx = x + 8, bw = w - 16, by = y + h - 9, zero = bw / 3;
  box(bx, by, bw, 5, 2, TRACK, TRACK);
  const int n = kw >= 0 ? std::min(bw - zero, (int)lroundf(kw / 80 * (bw - zero))) : std::min(zero, (int)lroundf(-kw / 30 * zero));
  if (kw > 0) for (int i = 0; i < n; i++) fillRect(bx + zero + i, by, 1, 5, mix(AMBER, RED, i * 256 / (bw - zero)));
  if (kw < 0) fillRect(bx + zero - n, by, n, 5, GREEN);
  fillRect(bx + zero, by - 2, 2, 8, WHITE);
}

// Every kind of value has its own color, wherever it shows up.
static Color metricColor(uint8_t id) {
  switch (id) {
    case M_KWH: case M_KWHMEAS: case M_SOC: case M_GIDS: case M_RANGE: return GREEN;
    case M_SOH: return CYAN;
    case M_HX: return BLUE;
    case M_AH: case M_TIRES: return VIOLET;
    case M_TEMP: return fresh(leaf.g4, leaf.g4At) ? tempColor(leaf.tMax) : GREY;
    case M_SPREAD: case M_LOWCELL: case M_PACKV: case M_V12: return AMBER;
    case M_POWER: case M_SPEED: return ORANGE;
    case M_TIME: case M_DATE: return GREY;
    default: return PINK;                  // everything about the trip
  }
}

// Number in the middle of a ring, what it is underneath, one more line in the gap.
static void ringText(int cx, int cy, int r, const String& big, const String& unit, const String& below, Color c) {
  Font f = fitFont(GIANT, big, r * 2 - 40);
  if (f == GIANT && r < 72) f = fitFont(BIG, big, r * 2 - 44);
  text(f, cx - textWidth(f, big) / 2, cy + capHeight(f) / 2 - 4, big);
  textAt(cx, cy + 40, unit, SMALL, r + 24, c);
  if (below.length()) textAt(cx, cy + r - 4, below, MEDIUM, r + 14);
}

struct Line { const char* label; String value; Color color; };
// Up to five tiles: a column beside the ring in landscape, two by two under it in portrait.
static void tiles(const Line* l, int n, int x, int y) {
  const int gap = 4;
  if (landscape()) {
    const int h = (H - 2 - y - gap * (n - 1)) / n;
    for (int i = 0; i < n; i++) if (l[i].label) tile(x, y + i * (h + gap), W - 3 - x, h, l[i].label, l[i].value, l[i].color);
  } else {
    const int rows = (n + 1) / 2, h = (H - 3 - y - gap * (rows - 1)) / rows, w = (W - 6 - gap) / 2;
    for (int i = 0; i < n; i++) if (l[i].label) tile(3 + (i & 1) * (w + gap), y + i / 2 * (h + gap), i == n - 1 && n & 1 ? W - 6 : w, h, l[i].label, l[i].value, l[i].color);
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

// The ring is always the charge. The six areas are the ones picked in
// settings: two inside the ring, four tiles.
static void drawMain() {
  const int cx = landscape() ? 84 : W / 2, cy = landscape() ? 88 : 86, r = 80;
  ring(cx, cy, r, 12, socLevel());
  heartbeat(10, 10, GREEN);
  if (!live()) text(LABEL, 20, 15, String(silentText()).substring(0, 4), AMBER);
  String v, unit, suffix, small;
  uint8_t id = settings.slots[SLOT_SMALL];
  if (id != M_BLANK) {
    metricValue(id, v, unit, suffix);
    small = v + (unit.length() ? " " + unit : String(""));
  }
  id = settings.slots[SLOT_BIG];
  if (id != M_BLANK) metricValue(id, v, unit, suffix); else { v = ""; unit = ""; }
  ringText(cx, cy, r, v, id == M_SOC ? String("% charge") : unit.length() ? unit : String(metricShort(id)), small, mix(metricColor(id), WHITE, 60));

  Line l[4];
  const int room = landscape() ? 100 : 62;
  for (int i = 0; i < 4; i++) {
    id = settings.slots[SLOT_ROW1 + i];
    if (id == M_BLANK) { l[i] = { nullptr, "", 0 }; continue; }
    const bool ok = metricValue(id, v, unit, suffix);
    if (ok && unit.length() && textWidth(MEDIUM, v + unit) + (landscape() ? textWidth(LABEL, metricShort(id)) - 20 : 0) <= room) v += unit;
    l[i] = { metricShort(id), v, metricColor(id) };
  }
  if (landscape()) { powerTile(171, 2, W - 174, 36); tiles(l, 4, 171, 42); }
  else             { powerTile(3, 172, W - 6, 36);   tiles(l, 4, 3, 212); }
}

static void drawHealth() {
  header("BATTERY", CYAN);
  const bool g1 = fresh(leaf.g1, leaf.g1At), g4 = fresh(leaf.g4, leaf.g4At);
  const int cx = landscape() ? 78 : W / 2, cy = landscape() ? 101 : 104, r = 69;
  ring(cx, cy, r, 11, g1 ? std::max(0, std::min(256, (int)lroundf(leaf.sohPct * 2.56f))) : 0, CYAN);
  ringText(cx, cy, r, val(g1, String(leaf.sohPct, 1)), "% health", "", mix(CYAN, WHITE, 60));   // the battery's own SOH once read, else Ah / new Ah
  const Line l[] = {
    { "Hx", val(g1, String(leaf.hxPct, 1) + "%"), BLUE },
    { "Capacity", val(g1, String(leaf.ah, 2) + "Ah"), VIOLET },
    { "Temp", val(g4, fmtTemp(leaf.tMin) + "-" + fmtTemp(leaf.tMax) + tempUnit()), metricColor(M_TEMP) },
    { "12V", val(g1 && leaf.v12 > 0, String(leaf.v12, 2) + "V"), AMBER },
  };
  tiles(l, 4, 160, landscape() ? HEAD + 4 : 186);
}

static void drawTrip() {
  const bool now = tripLive.active;
  header(now ? "TRIP" : "LAST TRIP", PINK);
  bool distOk; float dist, kwh, soc; uint32_t mins;
  if (now) {
    distOk = tripLive.distanceKnown; dist = metresTo(tripLive.distanceM);
    kwh = (tripLive.whUsed - tripLive.whIn) / 1000.0f; soc = tripLive.socStart - leaf.socPct;
    mins = (millis() - tripLive.startMs) / 60000;
  } else {
    TripRec r;
    const uint32_t n = storageTripCount();
    if (!n || !storageReadTrip(n - 1, r)) { centered(H / 2 + 14, "No trips yet", LARGE, GREY); return; }
    uint32_t m;
    distOk = tripMetres(r, m); dist = metresTo(m);
    kwh = ((float)r.whUsed - (float)r.whIn) / 1000.0f; soc = (r.socStart - (int)r.socEnd) / 100.0f;
    mins = r.durationS / 60;
  }
  // The ring is the efficiency, full at 6 mi/kWh (about 10 km/kWh).
  const bool effOk = distOk && kwh > 0.05f;
  const float eff = effOk ? dist / kwh : 0, full = distUnit() == ODO_KM ? 10 : 6;
  const int cx = landscape() ? 78 : W / 2, cy = landscape() ? 101 : 104, r = 69;
  ring(cx, cy, r, 11, std::max(0, std::min(256, (int)lroundf(eff / full * 256))));
  ringText(cx, cy, r, val(effOk, String(eff, 1)), String(distName()) + "/kWh", "", mix(PINK, WHITE, 60));
  const Line l[] = {
    { "Distance", val(distOk, fmtDist(dist) + " " + distName()), PINK },
    { "Energy", String(kwh, 1) + " kWh", ORANGE },
    { "Charge", (soc >= 0.05f ? String("-") : String("")) + String(fabsf(soc), 1) + "%", GREEN },
    { "Time", String((unsigned)(mins / 60)) + "h " + String((unsigned)(mins % 60)) + "m", BLUE },
  };
  tiles(l, 4, 160, landscape() ? HEAD + 4 : 186);
}

// All 96 cells as bars, stretched between the lowest and highest and colored
// the same way. Two rows of 48 in portrait. A white tip marks the lowest cell.
static void drawCells() {
  header("CELLS", AMBER);
  const bool g2 = fresh(leaf.g2, leaf.g2At) && leaf.cellMax > 0;
  const int rows = landscape() ? 1 : 2, per = 96 / rows, bh = landscape() ? 92 : 76, gap = 10, top = HEAD + 10;
  const int x0 = (W - per * 3) / 2;
  int low = 0;
  for (int i = 1; i < 96; i++) if (leaf.cells[i] && (!leaf.cells[low] || leaf.cells[i] < leaf.cells[low])) low = i;
  for (int i = 0; g2 && i < 96; i++) {
    if (!leaf.cells[i]) continue;
    const int range = std::max(1, leaf.cellMax - leaf.cellMin);
    const int up = std::max(0, std::min(range, (int)leaf.cells[i] - (int)leaf.cellMin));
    const int n = 10 + (bh - 10) * up / range, x = x0 + (i % per) * 3, bottom = top + (i / per) * (bh + gap) + bh;
    fillRect(x, bottom - n, 2, n, levelColor(up * 256 / range));
    if (i == low) fillRect(x - 1, bottom - n - 6, 4, 4, WHITE);
  }
  noteBox(x0, top - 6, per * 3, rows * bh + (rows - 1) * gap + 6, "[cells]");
  const String lo = val(g2, String((int)leaf.cellMin)), hi = val(g2, String((int)leaf.cellMax));
  const String spread = val(g2, String((int)leaf.cellMax - (int)leaf.cellMin) + "mV"), lowest = val(g2, String("#") + String(low + 1));
  const int y = top + rows * bh + (rows - 1) * gap + 4;
  if (landscape()) {
    const int h = H - 2 - y;
    tile(3, y, 124, h, "Spread", spread, AMBER);
    tile(131, y, 84, h, "Low", lowest, RED);
    tile(219, y, 98, h, "High", hi, CYAN);
  } else {
    const Line l[] = { { "Spread", spread, AMBER }, { "Lowest", lowest, RED }, { "Low mV", lo, ORANGE }, { "High mV", hi, CYAN } };
    tiles(l, 4, 3, y);
  }
}

static void drawLink() {
  header("LINK", BLUE);
  String now = "not set";
  if (clockValid()) { time_t t = clockNow(); struct tm lt; localtime_r(&t, &lt); now = fmtShortDate(lt) + " " + fmtClock(lt); }
  // "hotspot 172.20.10.3": in portrait the first word moves up to the label.
  String wifi = netShortText(), wifiLabel = "Wi-Fi";
  const int sp = wifi.indexOf(' ');
  if (!landscape() && sp > 0) { wifiLabel = "Wi-Fi " + wifi.substring(0, sp); wifi = wifi.substring(sp + 1, wifi.length()); }
  const Line l[] = {
    { "Dongle", dongleName.substring(0, 18), BLUE }, { wifiLabel.c_str(), wifi, CYAN }, { "Clock", now, VIOLET },
    { "Trips", String((unsigned)storageTripCount()), PINK },
    { "Reply", lastReplyAt ? String((unsigned)((millis() - lastReplyAt) / 1000)) + " s ago" : String("never"), GREEN },
  };
  const int y = HEAD + 4, gap = landscape() ? 3 : 4, h = (H - 2 - y - 4 * gap) / 5;
  for (int i = 0; i < 5; i++) tile(3, y + i * (h + gap), W - 6, h, l[i].label, l[i].value, l[i].color);
}

static void drawCharge() {
  header("CHARGING", GREEN);
  const int cx = landscape() ? 78 : W / 2, cy = landscape() ? 101 : 104, r = 69;
  ring(cx, cy, r, 11, socLevel());
  ringText(cx, cy, r, String(chargeLive.kw, 1), "kW", "", mix(GREEN, WHITE, 60));
  const Line l[] = {
    { "Charge", String(leaf.socPct, 1) + "%", GREEN },
    { "Added", String(chargeLive.whAdded / 1000, 1) + " kWh", CYAN },
    { "Battery", val(fresh(leaf.g4, leaf.g4At), fmtTemp(leaf.tMax) + tempUnit()), metricColor(M_TEMP) },
  };
  tiles(l, 3, 160, landscape() ? HEAD + 4 : 186);
}

static void drawSaved() {
  const int cx = W / 2, cy = landscape() ? 52 : 110, r = landscape() ? 40 : 50;
  disc(cx, cy, r, mix(BLACK, GREEN, 70));
  disc(cx, cy, r - 7, GREEN);
  line(cx - r * 2 / 5, cy + 2, cx - r / 10, cy + r / 3, 4, 0x06281B);
  line(cx - r / 10, cy + r / 3, cx + r * 2 / 5, cy - r / 4, 4, 0x06281B);
  noteBox(cx - r, cy - r, 2 * r + 1, 2 * r + 1, "[tick]");
  centered(cy + r + 38, "Trip saved", landscape() ? BIG : LARGE);
  centered(cy + r + 66, "Safe to switch off", SMALL, GREEN);
}

static void drawSetup() {
  noteBox(0, 0, W, HEAD, "[header box]");
  box(0, 0, W, HEAD, 0, mix(BLACK, VIOLET, 215), mix(BLACK, VIOLET, 60));
  text(SMALL, 9, 17, "LEAFDASH SETUP");
  const int h = landscape() ? 54 : 84, y1 = HEAD + (landscape() ? 5 : 16), y2 = y1 + h + (landscape() ? 5 : 14);
  noteBox(4, y1, W - 8, h, "[tile box]");
  box(4, y1, W - 8, h, 8, mix(BLACK, CYAN, 92), mix(BLACK, CYAN, 40));
  textAt(W / 2, y1 + 17, "1. Join this Wi-Fi", SMALL, W - 24, mix(CYAN, WHITE, 90));
  centeredName(y1 + (landscape() ? 41 : 54), netStatus.apName, MEDIUM);
  noteBox(4, y2, W - 8, h, "[tile box]");
  box(4, y2, W - 8, h, 8, mix(BLACK, PINK, 92), mix(BLACK, PINK, 40));
  textAt(W / 2, y2 + 17, "2. Open in a browser", SMALL, W - 24, mix(PINK, WHITE, 90));
  textAt(W / 2, y2 + (landscape() ? 41 : 54), "192.168.4.1", MEDIUM, W - 24);
  centered(H - 7, "Hold to cancel", LABEL, GREY);
}

static void drawStatus() {
  const int filled = linkState == LINK_SCAN ? 0 : linkState == LINK_CONNECT ? 1 : linkState == LINK_INIT ? 2 : 3;
  const int cx = W / 2, cy = landscape() ? 52 : 100, r = landscape() ? 42 : 56;
  ring(cx, cy, r, 9, 24 + filled * 77);
  textAt(cx, cy + 9, String(filled) + "/3", MEDIUM, r);
  centeredName(cy + r + 24, settings.name.length() ? settings.name : String("LeafDash"), LARGE);
  const char* msg = "Loading data...";
  if (linkState == LINK_SCAN) msg = lastError.indexOf("found") < 0 ? "Searching dongle..." : (scanCount & 1) ? "Dongle not found" : "Phone app using it?";
  else if (linkState == LINK_CONNECT) msg = "Connecting...";
  else if (linkState == LINK_INIT) msg = "Setting up dongle...";
  centered(cy + r + 58, msg, SMALL, linkState == LINK_SCAN && lastError.indexOf("found") >= 0 ? AMBER : CYAN);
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
      centered(H / 2 + 26, messageSmall, SMALL, VIOLET);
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
