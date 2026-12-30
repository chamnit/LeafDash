#include "backup.h"
#include <LittleFS.h>
#include <time.h>
#include <algorithm>
#include <memory>
#include <new>
#include "storage.h"
#include "settings.h"
#include "soccurve.h"
#include "trip.h"
#include "evlog.h"

static const char* RECS = "/import.rec";            // Leaf Spy rows converted to trip records
static const char* MERGED = "/trips.new";           // see storageReplace()

uint32_t backupTripCount() {
  const uint32_t n = storageTripCount();
  return n && tripLive.active ? n - 1 : n;          // the running trip is always the last record
}

// ---------------------------------------------------------------------
// Leaf Spy's trip/charge log. Column meanings worked out from a real export
// (2017 Leaf, 645 rows):
//   Date, Time   start, local time
//   odo          odometer at the START, one decimal. Sometimes 0; "dist" then
//                holds the odometer at the end (or 0 too).
//   Energy       NET Wh (regen already taken off: it can go negative on a
//                drive, and matches the GIDs used); negative = charging
//   Regen        Wh put back while driving, as a negative number
//   Gids         used; SGids / EGids = start / end. AHr, SOH (%), Hx,
//   SHVolt / EHVolt = pack volts at start / end, 0 = not read
//   L1/L2, QC    lifetime charge counts
// "Drive" and "Charge" repeat or add up other rows and aren't used.
// ---------------------------------------------------------------------
enum { C_DATE, C_TIME, C_ODO, C_DUR, C_DIST, C_ENERGY, C_SGIDS, C_EGIDS, C_AH, C_SOH, C_HX, C_SV, C_EV, C_REGEN, C_L12, C_QC, C_N };
static const int MAX_FIELDS = 40;

// Next line, without the line end. False at the end of the file. A line too
// long for the buffer is cut (its row then fails to convert).
struct LineReader {
  File& f;
  uint8_t buf[256]; size_t have = 0, at = 0;
  explicit LineReader(File& file) : f(file) {}
  bool next(char* out, size_t cap) {
    size_t n = 0; bool any = false;
    for (;;) {
      if (at == have) { have = f.read(buf, sizeof buf); at = 0; if (!have) break; }
      const char c = (char)buf[at++];
      any = true;
      if (c == '\n') break;
      if (c != '\r' && n + 1 < cap) out[n++] = c;
    }
    out[n] = 0;
    return any;
  }
};

static int splitFields(char* line, char** out) {
  int n = 0;
  for (char* p = line; n < MAX_FIELDS;) {
    while (*p == ' ') p++;
    out[n++] = p;
    char* c = strchr(p, ',');
    char* end = c ? c : p + strlen(p);
    while (end > p && end[-1] == ' ') end--;
    *end = 0;
    if (!c) break;
    p = c + 1;
  }
  return n;
}

struct Columns { int at[C_N]; bool miles; };

static bool readHeader(char* line, Columns& c) {
  if (!strncmp(line, "\xEF\xBB\xBF", 3)) line += 3;
  char* f[MAX_FIELDS];
  const int n = splitFields(line, f);
  for (int& a : c.at) a = -1;
  c.miles = true;
  for (int i = 0; i < n; i++) {
    static const struct { const char* name; int col; } NAMES[] = {
      { "Date", C_DATE }, { "Time", C_TIME }, { "Duration", C_DUR }, { "Energy", C_ENERGY }, { "SGids", C_SGIDS },
      { "EGids", C_EGIDS }, { "AHr", C_AH }, { "SOH", C_SOH }, { "Hx", C_HX }, { "SHVolt", C_SV }, { "EHVolt", C_EV },
      { "Regen", C_REGEN }, { "L1/L2", C_L12 }, { "QC", C_QC } };
    for (const auto& k : NAMES) if (!strcmp(f[i], k.name)) c.at[k.col] = i;
    if (!strcmp(f[i], "odo mi") || !strcmp(f[i], "odo km")) { c.at[C_ODO] = i; c.miles = !strcmp(f[i] + 4, "mi"); }
    if (!strcmp(f[i], "dist mi") || !strcmp(f[i], "dist km")) c.at[C_DIST] = i;
  }
  for (int a : c.at) if (a < 0) return false;
  return true;
}

// A whole field as a number (a % at the end is fine).
static bool number(const char* s, double& v) {
  char* e;
  v = strtod(s, &e);
  if (e == s || !std::isfinite(v)) return false;
  if (*e == '%') e++;
  return *e == 0;
}

static bool dateParts(const char* s, int& a, int& b, int& y) {
  char extra;
  if (sscanf(s, "%d/%d/%d%c", &a, &b, &y, &extra) != 3) return false;
  return a >= 1 && b >= 1 && a <= 31 && b <= 31 && y >= 2010 && y < 2100;
}

static uint16_t u16(double v) { return (uint16_t)std::max(0.0, std::min(65534.0, (double)llround(v))); }

// One row to a trip record. prevEnd: odometer at the end of the row before
// (metres), for charging rows without one.
static bool rowToTrip(char** f, int n, const Columns& c, bool dayFirst, uint32_t prevEnd, TripRec& r) {
  for (int a : c.at) if (a >= n) return false;
  int a, b, y, h, m, s, dh, dm, ds; char extra;
  if (!dateParts(f[c.at[C_DATE]], a, b, y)) return false;
  if (sscanf(f[c.at[C_TIME]], "%d:%d:%d%c", &h, &m, &s, &extra) != 3 || h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return false;
  if (sscanf(f[c.at[C_DUR]], "%d:%d:%d%c", &dh, &dm, &ds, &extra) != 3 || dh < 0 || dm < 0 || ds < 0 || dh > 200) return false;
  double v[C_N] = {};
  for (int i = C_ODO; i < C_N; i++) if (i != C_DUR && !number(f[c.at[i]], v[i])) return false;
  const int mon = dayFirst ? b : a, day = dayFirst ? a : b;
  if (mon > 12) return false;

  struct tm t = {};
  t.tm_year = y - 1900; t.tm_mon = mon - 1; t.tm_mday = day;
  t.tm_hour = h; t.tm_min = m; t.tm_sec = s; t.tm_isdst = -1;
  const time_t e = mktime(&t);                      // the time zone from the settings, summer time included
  if (e <= 0 || t.tm_mday != day) return false;     // 2/30 and the like

  memset(&r, 0, sizeof r);
  r.magic = TRIP_MAGIC;
  // Its energy is right as it is: keep the fixes for old firmware's records
  // (storage.cpp) away from it. fw stays 0, which also keeps it out of the
  // battery curve (it has no SOC).
  r.flags = TRIP_COMPLETE | TRIP_SIGNFIX | TRIP_RESCALED | TRIP_LEAFSPY;
  r.startEpoch = (uint32_t)e;
  r.durationS = dh * 3600 + dm * 60 + ds;

  const double back = fabs(v[C_REGEN]), out = v[C_ENERGY] + back;
  r.whUsed = out > 0 ? (uint32_t)llround(out) : 0;
  r.whIn = (uint32_t)llround(back + (out < 0 ? -out : 0));

  const double unit = c.miles ? 1609.344 : 1000.0;
  double odo = v[C_ODO], dist = v[C_DIST];
  r.odoStartM = r.odoEndM = ODO_NONE;
  bool moved = false;
  if (odo > 0 && dist >= 0) {
    r.odoStartM = (uint32_t)llround(odo * unit);
    r.odoEndM = (uint32_t)llround((odo + dist) * unit);
    moved = dist > 0;
  } else if (odo == 0 && dist > 1000) {             // end odometer only: where the trip started isn't known
    r.odoEndM = (uint32_t)llround(dist * unit);
    if (v[C_ENERGY] < 0) r.odoStartM = r.odoEndM;   // charging: it stood still
  } else if (v[C_ENERGY] < 0) {
    r.odoStartM = r.odoEndM = prevEnd;
  }
  if (v[C_ENERGY] < 0 && !moved) r.flags |= TRIP_CHARGE;

  r.gidStart = u16(v[C_SGIDS]); r.gidEnd = u16(v[C_EGIDS]);
  r.ah100 = u16(v[C_AH] * 100); r.sohLbc100 = u16(v[C_SOH] * 100); r.hx100 = u16(v[C_HX] * 100);
  r.packVStart10 = u16(v[C_SV] * 10); r.packVEnd10 = u16(v[C_EV] * 10);
  r.l1l2Count = u16(v[C_L12]); r.qcCount = u16(v[C_QC]);
  // Not in Leaf Spy's file: the "not read" values.
  r.tMin = 127; r.tMax = -128;
  r.peakKw10 = r.peakRegenKw10 = PEAK_NONE;
  r.cellSpreadMv = COUNT_NONE;
  r.outsideC = TEMP_NONE;
  r.climateWh = r.auxWh = COUNT_NONE;
  r.coveragePct = COVER_NONE;
  r.driveS = COUNT_NONE;
  return true;
}

// IMPORT_FILE (Leaf Spy) -> RECS. False with res.error set.
static bool convertLeafSpy(ImportResult& res) {
  char line[400]; char* f[MAX_FIELDS];
  Columns c;
  // First pass: is it 11/15 or 15/11? Any number over 12 tells.
  bool aBig = false, bBig = false;
  {
    File in = LittleFS.open(IMPORT_FILE, "r");
    if (!in) { res.error = "The file couldn't be read back."; return false; }
    LineReader lr(in);
    if (!lr.next(line, sizeof line) || !readHeader(line, c)) {
      in.close();
      res.error = "This isn't a LeafDash backup or a Leaf Spy trip log (the file named TripChrgLog...csv).";
      return false;
    }
    while (lr.next(line, sizeof line)) {
      const int n = splitFields(line, f);
      int a, b, y;
      if (c.at[C_DATE] < n && dateParts(f[c.at[C_DATE]], a, b, y)) { aBig |= a > 12; bBig |= b > 12; }
    }
    in.close();
  }
  if (aBig && bBig) { res.error = "The dates in this file are mixed up (day and month swap places)."; return false; }
  const bool dayFirst = aBig || (!bBig && !c.miles);

  File in = LittleFS.open(IMPORT_FILE, "r"), out = LittleFS.open(RECS, "w");
  bool ok = in && out;
  if (ok) {
    LineReader lr(in);
    lr.next(line, sizeof line);                     // header
    uint32_t prevEnd = ODO_NONE;
    while (ok && lr.next(line, sizeof line)) {
      if (!line[0]) continue;
      res.found++;
      TripRec r;
      if (!rowToTrip(f, splitFields(line, f), c, dayFirst, prevEnd, r)) { res.unreadable++; continue; }
      if (r.odoEndM != ODO_NONE) prevEnd = r.odoEndM;
      ok = out.write((const uint8_t*)&r, sizeof r) == sizeof r;
    }
  }
  if (in) in.close();
  if (out) out.close();
  if (!ok) res.error = "LeafDash's storage is full or not working. Nothing was changed.";
  return ok;
}

// ---------------------------------------------------------------------
// Merge
// ---------------------------------------------------------------------
struct Entry {                 // one trip, kept in memory while merging
  uint32_t epoch;              // start, 0 = no date
  uint32_t order;              // date to sort by (undated: the trip before it in its own file)
  uint32_t durationS;
  uint32_t content;            // energy, distance and time boiled down to one number, 0 = too little to tell
  uint32_t src;                // record number; top bit = from the imported file
};
static const uint32_t NEWBIT = 0x80000000UL;

static uint32_t contentKey(const TripRec& r) {
  if (!r.durationS || !(r.whUsed || r.whIn)) return 0;
  const uint32_t v[] = { r.durationS, r.odoStartM, r.odoEndM, r.whUsed, r.whIn };
  uint32_t h = 2166136261UL;
  for (size_t i = 0; i < sizeof v; i++) h = (h ^ ((const uint8_t*)v)[i]) * 16777619UL;
  return h ? h : 1;
}

static Entry entryOf(const TripRec& r, uint32_t src) { return { r.startEpoch, 0, r.durationS, contentKey(r), src }; }

// The same trip: identical numbers (it may have got its date later), or the
// two cover the same time. Ends may touch by up to a minute.
static bool sameTrip(const Entry& a, const Entry& b) {
  if (a.content && a.content == b.content && a.durationS == b.durationS) return true;
  if (!a.epoch || !b.epoch) return false;
  if (a.epoch == b.epoch) return true;
  const int64_t over = std::min((int64_t)a.epoch + a.durationS, (int64_t)b.epoch + b.durationS) - std::max(a.epoch, b.epoch);
  return over > std::min<int64_t>(60, std::min(a.durationS, b.durationS) / 2);
}

static void setOrder(Entry* e, uint32_t n) {
  uint32_t last = 0;
  for (uint32_t i = 0; i < n && !last; i++) last = e[i].epoch;      // undated ones at the start: with the first dated one
  for (uint32_t i = 0; i < n; i++) { if (e[i].epoch) last = e[i].epoch; e[i].order = last; }
}

static bool readAt(File& f, size_t base, uint32_t i, TripRec& r) {
  return f.seek(base + i * sizeof r) && f.read((uint8_t*)&r, sizeof r) == sizeof r;
}

static bool merge(const char* path, size_t base, uint32_t nIn, ImportResult& res) {
  const char* const FULL = "Not enough free storage for the merged log. Nothing was changed.";
  const uint32_t nOld = storageTripCount();
  std::unique_ptr<Entry[]> e(new (std::nothrow) Entry[nOld + nIn + 1]);
  if (!e) { res.error = "Too many trips to merge in one go. Nothing was changed."; return false; }

  uint32_t n = 0;
  TripRec r;
  File old, in = LittleFS.open(path, "r");
  if (nOld) old = LittleFS.open("/trips.bin", "r");
  if (!in || (nOld && !old)) { res.error = "The file couldn't be read back. Nothing was changed."; return false; }
  // Every record of the log is kept, a damaged one too (it's skipped when shown).
  bool ok = true;
  for (uint32_t i = 0; ok && i < nOld; i++) { ok = readAt(old, 0, i, r); e[n++] = entryOf(r, i); }
  for (uint32_t i = 0; ok && i < nIn; i++) {
    ok = readAt(in, base, i, r);
    if (!ok) break;
    if (r.magic != TRIP_MAGIC || !(r.flags & TRIP_COMPLETE)) { res.unreadable++; continue; }
    const Entry x = entryOf(r, i | NEWBIT);
    bool have = false;
    for (uint32_t k = 0; k < nOld && !have; k++) have = sameTrip(e[k], x);
    if (have) { res.already++; continue; }
    e[n++] = x;
    if (i % 64 == 63) delay(1);
  }
  res.added = n - nOld;
  if (ok && res.added) {
    setOrder(e.get(), nOld);
    setOrder(e.get() + nOld, n - nOld);
    // Ties keep each file's own order, this board's trips first.
    std::sort(e.get(), e.get() + n, [](const Entry& a, const Entry& b) { return a.order != b.order ? a.order < b.order : a.src < b.src; });
    const size_t need = (size_t)n * sizeof r + 16384;
    LittleFS.remove(MERGED);
    if (LittleFS.totalBytes() < LittleFS.usedBytes() + need) { res.error = FULL; ok = false; }
    File out;
    if (ok) { out = LittleFS.open(MERGED, "w"); ok = (bool)out; }
    for (uint32_t i = 0; ok && i < n; i++) {
      const bool fresh = e[i].src & NEWBIT;
      ok = fresh ? readAt(in, base, e[i].src & ~NEWBIT, r) : readAt(old, 0, e[i].src, r);
      if (!ok) break;
      r.id = i + 1;
      if (fresh) r.bootId = 0;                      // the other board's power-on count means nothing here
      ok = out.write((const uint8_t*)&r, sizeof r) == sizeof r;
      if (i % 64 == 63) delay(1);
    }
    if (out) out.close();
  }
  in.close();
  if (old) old.close();
  if (ok && res.added) ok = storageReplace(MERGED, n);
  if (!ok) {
    if (LittleFS.exists("/trips.bin")) LittleFS.remove(MERGED);
    if (!res.error.length()) res.error = "LeafDash's storage is full or not working. Nothing was changed.";
    res.added = 0;
  }
  return ok;
}

// Leaf Spy trips already in the log without Ah, SOH and Hx get them from the
// file (an earlier version left them blank where many rows had the same
// values). The log is in date order after merge(), and so is Leaf Spy's file:
// one walk through both.
static void fillHealth(uint32_t nIn, ImportResult& res) {
  File in = LittleFS.open(RECS, "r");
  if (!in) return;
  TripRec x, log[16];
  bool have = false;
  uint32_t next = 0;
  const uint32_t n = storageTripCount();
  for (uint32_t first = 0; first < n; first += 16) {
    const uint32_t got = storageReadRange(first, log, 16);
    for (uint32_t j = 0; j < got; j++) {
      TripRec& r = log[j];
      if (r.magic != TRIP_MAGIC || !(r.flags & TRIP_LEAFSPY) || r.ah100 || r.sohLbc100 || r.hx100) continue;
      while ((!have || x.startEpoch < r.startEpoch) && next < nIn) { have = readAt(in, 0, next++, x); if (!have) break; }
      if (!have || x.startEpoch != r.startEpoch || x.durationS != r.durationS || x.whUsed != r.whUsed || x.whIn != r.whIn) continue;
      if (!x.ah100 && !x.sohLbc100 && !x.hx100) continue;
      r.ah100 = x.ah100; r.sohLbc100 = x.sohLbc100; r.hx100 = x.hx100;
      if (storageWriteTrip(first + j, r)) res.filled++;
    }
    delay(1);
  }
  in.close();
}

static bool importBackup(ImportResult& res) {
  File f = LittleFS.open(IMPORT_FILE, "r");
  BackupHead h;
  const size_t size = f ? f.size() : 0;
  const bool got = f && f.read((uint8_t*)&h, sizeof h) == sizeof h;
  if (got && (h.version != 1 || h.recSize != sizeof(TripRec))) {
    f.close(); res.error = "This backup comes from a different LeafDash version. Update both boards to the same firmware and download it again."; return false;
  }
  if (!got || (uint64_t)sizeof h + (uint64_t)h.trips * sizeof(TripRec) + h.curveBytes != size) {
    f.close(); res.error = "This backup is incomplete. Download it again."; return false;
  }
  f.close();
  res.found = h.trips;
  const size_t curveAt = sizeof h + h.trips * sizeof(TripRec);
  if (!merge(IMPORT_FILE, sizeof h, h.trips, res)) return false;
  if (h.curveBytes == SOC_CURVE_BYTES) {
    std::unique_ptr<uint8_t[]> b(new (std::nothrow) uint8_t[SOC_CURVE_BYTES]);
    f = LittleFS.open(IMPORT_FILE, "r");
    if (b && f && f.seek(curveAt) && f.read(b.get(), SOC_CURVE_BYTES) == SOC_CURVE_BYTES) socCurveMerge(b.get());
    if (f) f.close();
  }
  return true;
}

ImportResult importRun() {
  ImportResult res;
  if (tripLive.active) {
    res.error = "LeafDash is recording a trip. Import with the car off: power LeafDash from a USB charger.";
  } else {
    uint32_t magic = 0;
    File f = LittleFS.open(IMPORT_FILE, "r");
    if (f) { f.read((uint8_t*)&magic, 4); f.close(); }
    res.leafSpy = magic != BACKUP_MAGIC;
    if (!res.leafSpy) res.ok = importBackup(res);
    else if (settings.tz.length() == 0 || settings.tz == "UTC0")
      res.error = "Set your time zone in Settings first: Leaf Spy's times are local.";
    else if (convertLeafSpy(res)) {
      File g = LittleFS.open(RECS, "r");
      const uint32_t n = g ? g.size() / sizeof(TripRec) : 0;
      if (g) g.close();
      res.ok = merge(RECS, 0, n, res);
      if (res.ok) fillHealth(n, res);
    }
  }
  if (LittleFS.exists(IMPORT_FILE)) LittleFS.remove(IMPORT_FILE);
  if (LittleFS.exists(RECS)) LittleFS.remove(RECS);
  if (res.ok) {
    socCurveFitFromTrips();
    evlog("import (%s): %u trips added, %u already here, %u filled in, %u not usable", res.leafSpy ? "Leaf Spy" : "backup",
          (unsigned)res.added, (unsigned)res.already, (unsigned)res.filled, (unsigned)res.unreadable);
  } else evlog("import failed: %s", res.error.c_str());
  return res;
}

String eraseTripData() {
  if (tripLive.active) return "LeafDash is recording a trip. Do this with the car off: power LeafDash from a USB charger.";
  const uint32_t n = storageTripCount();
  if (!storageErase()) { evlog("erasing the trip log failed"); return "LeafDash's storage isn't working. The trips couldn't be erased."; }
  socCurveReset();
  socCurveFitFromTrips();                           // forgets the fit made from the old trips
  evlog("all trip data erased from the web page (%u trips)", (unsigned)n);
  return "";
}
