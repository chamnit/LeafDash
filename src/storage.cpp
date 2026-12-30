#include "storage.h"
#include <LittleFS.h>
#include "settings.h"
#include <utility>
#include <unistd.h>

static const char* TRIPS = "/trips.bin";
static const char* TRIPS_TMP = "/trips.tmp";
static bool ok = false;
static bool formatted = false;
// Number of trips, kept in memory: the screen asks for it on every redraw,
// and opening the file each time is slow.
static uint32_t count = 0;

static uint32_t countFromFile() {
  File f = LittleFS.open(TRIPS, "r");
  if (!f) return 0;
  const uint32_t n = f.size() / sizeof(TripRec);
  f.close();
  return n;
}

// ---------------------------------------------------------------------
// Older layouts. The whole file is converted once, at boot, field by field
// into the current layout. The new file is written next to the old one and
// swapped in at the end, so a power cut during the conversion loses nothing.
//   LDT1  64 B  peak kW / regen / cell spread where GIDs, tires, counts are now;
//               odometer in the car's units
//   LDT2  64 B  odometer in the car's units
//   LDT3  64 B  odometer in metres
//   LDT4  96 B  added peaks, outside temp, climate/aux energy, 12V low;
//               still had SOH and the car's units byte
//   LDT5  96 B  current layout up to 12V low; no firmware version, coverage,
//               drive time, lowest cell or pack voltages. Tires were read at
//               the END of the trip (now the start).
// ---------------------------------------------------------------------
static const uint32_t MAGIC_V1 = 0x3154444C, MAGIC_V2 = 0x3254444C, MAGIC_V3 = 0x3354444C, MAGIC_V4 = 0x3454444C, MAGIC_V5 = 0x3554444C;

#pragma pack(push, 1)
struct RecV3 {                 // LDT1..LDT3, 64 bytes
  uint32_t magic, id, bootId, startEpoch, startUptime, durationS, odoStart, odoEnd;
  uint16_t socStart, socEnd;
  uint32_t whUsed, whIn;
  uint16_t gidStart, gidEnd;   // LDT1: peakKw10, peakRegenKw10
  int8_t   tMin, tMax;
  uint8_t  psiLo2, psiHi2;     // LDT1: maxCellDiff (2 bytes)
  uint16_t ah100, hx100, soh100;
  uint8_t  odoUnits, flags;
  uint16_t qcCount, l1l2Count;
};
struct RecV4 {                 // LDT4, 96 bytes
  RecV3    base;
  int16_t  peakKw10, peakRegenKw10;
  uint16_t cellSpreadMv;
  int8_t   outsideC;
  uint8_t  reserved0;
  uint16_t climateWh, auxWh, v12Low10mV;
  uint8_t  reserved[18];
};
#pragma pack(pop)
static_assert(sizeof(RecV3) == 64 && sizeof(RecV4) == 96, "old layouts");

static void fromOld(const RecV3& o, TripRec& r) {
  memset(&r, 0, sizeof r);
  r.magic = TRIP_MAGIC;
  r.id = o.id; r.bootId = o.bootId; r.startUptime = o.startUptime; r.startEpoch = o.startEpoch;
  r.durationS = o.durationS;
  r.odoStartM = o.odoStart; r.odoEndM = o.odoEnd;
  if (o.magic == MAGIC_V1 || o.magic == MAGIC_V2) {          // car units -> metres
    const double k = (o.odoUnits == ODO_KM || (o.odoUnits != ODO_MI && settings.carUnits == ODO_KM)) ? 1000.0 : 1609.344;
    if (r.odoStartM != ODO_NONE) r.odoStartM = (uint32_t)llround(o.odoStart * k);
    if (r.odoEndM != ODO_NONE)   r.odoEndM   = (uint32_t)llround(o.odoEnd * k);
  }
  r.socStart = o.socStart; r.socEnd = o.socEnd;
  r.whUsed = o.whUsed; r.whIn = o.whIn;
  r.tMin = o.tMin; r.tMax = o.tMax;
  r.ah100 = o.ah100; r.hx100 = o.hx100;
  r.flags = o.flags;
  r.peakKw10 = r.peakRegenKw10 = PEAK_NONE;
  r.cellSpreadMv = COUNT_NONE;
  r.outsideC = TEMP_NONE;
  r.climateWh = r.auxWh = COUNT_NONE;
  r.coveragePct = COVER_NONE;
  r.driveS = COUNT_NONE;
  if (o.magic == MAGIC_V1) {
    r.peakKw10 = (int16_t)o.gidStart;
    r.peakRegenKw10 = (int16_t)o.gidEnd;
    r.cellSpreadMv = (uint16_t)(o.psiLo2 | (o.psiHi2 << 8));
    r.qcCount = r.l1l2Count = COUNT_NONE;
  } else {
    r.gidStart = o.gidStart; r.gidEnd = o.gidEnd;
    r.psiLo2 = o.psiLo2; r.psiHi2 = o.psiHi2;
    r.qcCount = o.qcCount; r.l1l2Count = o.l1l2Count;
  }
}

static void migrate() {
  static const char* NEWF = "/trips.new";
  // Power was cut after the old file was removed but before the rename.
  if (!LittleFS.exists(TRIPS) && LittleFS.exists(NEWF)) LittleFS.rename(NEWF, TRIPS);
  File in = LittleFS.open(TRIPS, "r");
  if (!in) return;
  uint32_t magic = 0;
  in.read((uint8_t*)&magic, 4);
  const size_t oldSize = (magic == MAGIC_V1 || magic == MAGIC_V2 || magic == MAGIC_V3) ? sizeof(RecV3)
                       : (magic == MAGIC_V4 || magic == MAGIC_V5) ? sizeof(RecV4) : 0;
  if (!oldSize) { in.close(); return; }                     // current layout (or empty)
  const uint32_t n = in.size() / oldSize;
  in.seek(0);
  File out = LittleFS.open(NEWF, "w");
  if (!out) { in.close(); return; }
  uint32_t done = 0;
  for (uint32_t i = 0; i < n; i++) {
    RecV4 o;
    if (in.read((uint8_t*)&o, oldSize) != oldSize) break;
    TripRec r;
    if (magic == MAGIC_V5) {
      // Same as now up to the 12V low; the rest was zeros.
      memcpy(&r, &o, sizeof r);
      r.magic = TRIP_MAGIC;
      r.fw = 0; r.coveragePct = COVER_NONE; r.driveS = COUNT_NONE;
      r.cellLowMv = 0; r.cellLowNo = 0; r.packVStart10 = r.packVEnd10 = r.packVMin10 = 0;
      r.curK10k = 0; memset(r.reserved, 0, sizeof r.reserved);
      if (out.write((const uint8_t*)&r, sizeof r) != sizeof r) break;
      done++;
      continue;
    }
    fromOld(o.base, r);
    if (oldSize == sizeof(RecV4)) {
      r.peakKw10 = o.peakKw10; r.peakRegenKw10 = o.peakRegenKw10;
      r.cellSpreadMv = o.cellSpreadMv; r.outsideC = o.outsideC;
      r.climateWh = o.climateWh; r.auxWh = o.auxWh; r.v12Low10mV = o.v12Low10mV;
    }
    if (out.write((const uint8_t*)&r, sizeof r) != sizeof r) break;
    done++;
  }
  in.close(); out.close();
  if (done != n) { LittleFS.remove(NEWF); Serial.println("[store] layout update FAILED, keeping old file"); return; }
  LittleFS.remove(TRIPS);
  LittleFS.rename(NEWF, TRIPS);
  Serial.printf("[store] updated %u trips to the current layout\n", (unsigned)done);
}

// Firmware before version 2 read the battery current with the wrong sign, so
// energy out and energy in (and peak power / peak regen) were swapped. Swap
// them back once; TRIP_SIGNFIX marks a record as done.
static void fixCurrentSign() {
  File f = LittleFS.open(TRIPS, "r+");
  if (!f) return;
  const uint32_t n = f.size() / sizeof(TripRec);
  uint32_t fixed = 0;
  for (uint32_t i = 0; i < n; i++) {
    TripRec r;
    if (!f.seek(i * sizeof r) || f.read((uint8_t*)&r, sizeof r) != sizeof r) break;
    if (r.magic != TRIP_MAGIC || r.fw >= 2 || (r.flags & TRIP_SIGNFIX)) continue;
    std::swap(r.whUsed, r.whIn);
    if (r.peakKw10 != PEAK_NONE) std::swap(r.peakKw10, r.peakRegenKw10);
    // Charging sessions couldn't be recognised with the wrong sign.
    const bool moved = r.odoStartM != ODO_NONE && r.odoEndM != ODO_NONE && r.odoEndM > r.odoStartM;
    if (!moved && r.socEnd > r.socStart + 100 && r.whIn > r.whUsed) r.flags |= TRIP_CHARGE;
    r.flags |= TRIP_SIGNFIX;
    f.seek(i * sizeof r);
    f.write((const uint8_t*)&r, sizeof r);
    fixed++;
  }
  f.close();
  if (fixed) Serial.printf("[store] corrected energy direction in %u trips\n", (unsigned)fixed);
}

// Firmware before 6 used the LBC reply's first current value, which reads a
// steady 1.36x the second (the one used now): 7.14 vs 9.76 Ah and 7.65 vs
// 10.40 Ah on two drives of the test car. Bring those trips' energy and
// peaks onto the same scale once, and mark them (TRIP_RESCALED). Firmware 5
// also applied a correction learned from the SOC drop (curK10k), which was
// wrong: it's undone first.
static const float C2_PER_C1 = 0.734f;
static void rescaleOldEnergy() {
  File f = LittleFS.open(TRIPS, "r+");
  if (!f) return;
  const uint32_t n = f.size() / sizeof(TripRec);
  uint32_t done = 0;
  for (uint32_t i = 0; i < n; i++) {
    TripRec r;
    if (!f.seek(i * sizeof r) || f.read((uint8_t*)&r, sizeof r) != sizeof r) break;
    if (r.magic != TRIP_MAGIC || r.fw >= 6 || (r.flags & TRIP_RESCALED)) continue;
    float k = C2_PER_C1;
    if (r.fw == 5 && r.curK10k) k /= r.curK10k / 10000.0f;     // back to the raw first current, then rescale
    r.whUsed = (uint32_t)lroundf(r.whUsed * k);
    r.whIn = (uint32_t)lroundf(r.whIn * k);
    if (r.peakKw10 != PEAK_NONE) {
      r.peakKw10 = (int16_t)lroundf(r.peakKw10 * k);
      r.peakRegenKw10 = (int16_t)lroundf(r.peakRegenKw10 * k);
    }
    r.curK10k = 0;
    r.flags |= TRIP_RESCALED;
    f.seek(i * sizeof r);
    f.write((const uint8_t*)&r, sizeof r);
    done++;
  }
  f.close();
  if (done) Serial.printf("[store] energy of %u older trips put on the current scale\n", (unsigned)done);
}

bool storageBegin() {
  // Mount; only if that fails, format (first use, or a damaged file system).
  // storageFormatted() lets the event log say so: it erases every trip.
  ok = LittleFS.begin(false);
  if (!ok) { ok = LittleFS.begin(true); formatted = ok; }
  if (ok) {
    // Power cut while dropping the last trip, after the old file was removed
    // but before the copy was renamed: the copy is the log.
    if (!LittleFS.exists(TRIPS) && LittleFS.exists(TRIPS_TMP)) LittleFS.rename(TRIPS_TMP, TRIPS);
    for (const char* left : { "/import.tmp", "/import.rec" }) if (LittleFS.exists(left)) LittleFS.remove(left);   // power cut during an import
    migrate(); fixCurrentSign(); rescaleOldEnergy();
    count = countFromFile();
  }
  Serial.printf("[store] %s, %u trips, %u/%u KB used\n", ok ? "ready" : "FAILED",
                (unsigned)storageTripCount(), (unsigned)storageUsedKB(), (unsigned)storageTotalKB());
  return ok;
}

bool storageFormatted() { return formatted; }

uint32_t storageTripCount() { return ok ? count : 0; }

uint32_t storageReadRange(uint32_t first, TripRec* out, uint32_t n) {
  if (!ok || first >= count) return 0;
  n = std::min(n, count - first);
  File f = LittleFS.open(TRIPS, "r");
  if (!f) return 0;
  uint32_t got = 0;
  if (f.seek(first * sizeof(TripRec)))
    while (got < n && f.read((uint8_t*)&out[got], sizeof(TripRec)) == sizeof(TripRec)) got++;
  f.close();
  return got;
}

bool storageReadTrip(uint32_t index, TripRec& r) {
  if (!ok) return false;
  File f = LittleFS.open(TRIPS, "r");
  if (!f) return false;
  bool good = f.seek(index * sizeof(TripRec)) && f.read((uint8_t*)&r, sizeof r) == sizeof r && r.magic == TRIP_MAGIC;
  f.close();
  return good;
}

uint32_t storageNewTrip(TripRec& r) {
  uint32_t index = storageTripCount();
  r.magic = TRIP_MAGIC;
  r.id = index + 1;
  if (!ok) return index;
  File f = LittleFS.open(TRIPS, "a");
  if (f) { if (f.write((const uint8_t*)&r, sizeof r) == sizeof r) count++; f.close(); }
  return index;
}

bool storageWriteTrip(uint32_t index, const TripRec& r) {
  if (!ok) return false;
  File f = LittleFS.open(TRIPS, "r+");
  if (!f) return false;
  bool good = f.seek(index * sizeof(TripRec)) && f.write((const uint8_t*)&r, sizeof r) == sizeof r;
  f.close();
  return good;
}

void storageDropLastTrip(uint32_t id) {
  uint32_t n = storageTripCount();
  TripRec r;
  if (!n || !storageReadTrip(n - 1, r) || r.id != id) return;
  const size_t keep = (n - 1) * sizeof(TripRec);
  // Shorten the file in place (one step, safe against a power cut).
  if (truncate("/littlefs/trips.bin", keep) == 0) { count = countFromFile(); return; }
  // Fallback: copy all but the last record, and only replace the log once the
  // copy is complete (a full flash would otherwise leave a short copy).
  File in = LittleFS.open(TRIPS, "r");
  File out = LittleFS.open(TRIPS_TMP, "w");
  if (!in || !out) { if (in) in.close(); if (out) out.close(); LittleFS.remove(TRIPS_TMP); return; }
  uint8_t b[512];
  size_t left = keep, copied = 0;
  while (left) {
    const size_t k = in.read(b, std::min(left, sizeof b));
    if (!k || out.write(b, k) != k) break;
    left -= k; copied += k;
  }
  in.close(); out.close();
  if (copied != keep) { LittleFS.remove(TRIPS_TMP); Serial.println("[store] couldn't drop the last trip (copy failed), kept it"); return; }
  LittleFS.remove(TRIPS);
  LittleFS.rename(TRIPS_TMP, TRIPS);
  count = countFromFile();
}

bool storageReplace(const char* newFile, uint32_t n) {
  if (!ok) return false;
  File f = LittleFS.open(newFile, "r");
  const bool whole = f && f.size() == n * sizeof(TripRec);
  if (f) f.close();
  if (!whole) return false;
  // LittleFS replaces the old file in one step, safe against a power cut.
  // Should that be refused, do it in two: migrate() finishes the rename at
  // boot if the power goes in between (a leftover /trips.tmp would be picked
  // first there, so it goes now).
  bool good = LittleFS.rename(newFile, TRIPS);
  if (!good) {
    if (LittleFS.exists(TRIPS_TMP)) LittleFS.remove(TRIPS_TMP);
    if (LittleFS.exists(TRIPS)) LittleFS.remove(TRIPS);
    good = LittleFS.rename(newFile, TRIPS);
  }
  count = countFromFile();
  return good;
}

bool storageErase() {
  if (!ok) return false;
  // The spare copies first: with the log gone, a leftover one would be taken
  // for it at the next power-on.
  for (const char* p : { TRIPS_TMP, "/trips.new", TRIPS }) if (LittleFS.exists(p)) LittleFS.remove(p);
  count = countFromFile();
  return !LittleFS.exists(TRIPS);
}

uint32_t storageUsedKB()  { return ok ? LittleFS.usedBytes() / 1024 : 0; }
uint32_t storageTotalKB() { return ok ? LittleFS.totalBytes() / 1024 : 0; }

void storageBackfillDates(uint32_t bootId, uint32_t nowEpoch, uint32_t nowUptime) {
  uint32_t n = storageTripCount();
  // Trips of this session are at the end of the file; walk back until we leave it.
  for (uint32_t i = n; i-- > 0;) {
    TripRec r;
    if (!storageReadTrip(i, r)) continue;
    if (r.bootId != bootId) break;
    if (r.startEpoch == 0 && r.startUptime <= nowUptime) {
      r.startEpoch = nowEpoch - (nowUptime - r.startUptime);
      storageWriteTrip(i, r);
      Serial.printf("[store] dated trip %u\n", (unsigned)r.id);
    }
  }
}
