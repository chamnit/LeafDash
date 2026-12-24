#include "clock.h"
#include "evlog.h"
#include "config.h"
#include "storage.h"
#include <Wire.h>
#include <Preferences.h>
#include <sys/time.h>

static bool hasRtc = false;
static bool valid = false;
static uint32_t bootId = 0;
static const char* source = "none";

static const uint8_t DS3231 = 0x68;
static const uint32_t MIN_EPOCH = 1704067200UL;   // 2024-01-01: anything earlier is "not set"

// ---- calendar helpers (UTC, proleptic Gregorian; Howard Hinnant's algorithms) ----
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void civilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = (int)(yoe + era * 400) + (m <= 2);
}

static uint8_t bcd2bin(uint8_t v) { return (v & 0x0F) + 10 * (v >> 4); }
static uint8_t bin2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

// ---- DS3231 ----
static bool rtcRead(uint32_t& epoch) {
  Wire.beginTransmission(DS3231); Wire.write(0x0F);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(DS3231, (uint8_t)1) != 1) return false;
  if (Wire.read() & 0x80) return false;                 // OSF: oscillator stopped, time invalid

  Wire.beginTransmission(DS3231); Wire.write(0x00);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(DS3231, (uint8_t)7) != 7) return false;
  uint8_t r[7];
  for (int i = 0; i < 7; i++) r[i] = Wire.read();
  unsigned sec = bcd2bin(r[0] & 0x7F), min = bcd2bin(r[1] & 0x7F), hour = bcd2bin(r[2] & 0x3F);
  unsigned day = bcd2bin(r[4] & 0x3F), mon = bcd2bin(r[5] & 0x1F);
  int year = 2000 + bcd2bin(r[6]);
  if (mon < 1 || mon > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 59) return false;
  epoch = (uint32_t)(daysFromCivil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec);
  return epoch >= MIN_EPOCH;
}

static void rtcWrite(uint32_t epoch) {
  int64_t days = epoch / 86400; uint32_t rem = epoch % 86400;
  int y; unsigned m, d;
  civilFromDays(days, y, m, d);
  Wire.beginTransmission(DS3231);
  Wire.write(0x00);
  Wire.write(bin2bcd(rem % 60));
  Wire.write(bin2bcd((rem / 60) % 60));
  Wire.write(bin2bcd(rem / 3600));                       // 24-hour mode
  Wire.write(bin2bcd((uint8_t)(((days + 4) % 7) + 1)));  // weekday 1..7 (unused)
  Wire.write(bin2bcd(d));
  Wire.write(bin2bcd(m));
  Wire.write(bin2bcd((uint8_t)(y - 2000)));
  Wire.endTransmission();
  // Clear the oscillator-stop flag so the next read is trusted.
  Wire.beginTransmission(DS3231); Wire.write(0x0F); Wire.write(0x00); Wire.endTransmission();
}

static void setSystem(uint32_t epoch) {
  struct timeval tv = { (time_t)epoch, 0 };
  settimeofday(&tv, nullptr);
}

// ---- public ----
void clockBegin() {
  Preferences p;
  p.begin("leafdash", false);
  bootId = p.getUInt("boot", 0) + 1;
  p.putUInt("boot", bootId);
  p.end();

#if BOARD_CROWPANEL_213
  Wire.begin(RTC_SDA, RTC_SCL);      // the OLED and LCD builds already started Wire on their own pins
#endif
  Wire.beginTransmission(DS3231);
  hasRtc = (Wire.endTransmission() == 0);
  uint32_t e;
  if (hasRtc && rtcRead(e)) {
    setSystem(e);
    valid = true;
    source = "RTC";
  }
  Serial.printf("[clock] boot %u, RTC %s, time %s\n", (unsigned)bootId,
                hasRtc ? "found" : "not fitted", valid ? "set" : "unknown");
}

bool clockValid() {
  if (!valid && (uint32_t)time(nullptr) >= MIN_EPOCH) {
    // Set behind our back (NTP via configTime). Adopt it properly.
    clockSet((uint32_t)time(nullptr), "NTP");
  }
  return valid;
}

uint32_t clockNow() { return clockValid() ? (uint32_t)time(nullptr) : 0; }
uint32_t clockUptime() { return millis() / 1000; }
uint32_t clockBootId() { return bootId; }
bool clockHasRtc() { return hasRtc; }
const char* clockSource() { return source; }

void clockSet(uint32_t epoch, const char* src) {
  if (epoch < MIN_EPOCH) return;
  setSystem(epoch);
  bool first = !valid;
  valid = true;
  source = src;
  if (hasRtc) rtcWrite(epoch);
  evlog("clock set from %s", src);
  if (first) storageBackfillDates(bootId, epoch, clockUptime());
}
