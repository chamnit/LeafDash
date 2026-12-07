#include "trip.h"
#include "shared.h"
#include "settings.h"
#include "storage.h"
#include "clock.h"
#include "units.h"
#include "evlog.h"

TripLive tripLive;
ChargeLive chargeLive;

static TripRec rec;
static uint32_t recIndex = 0;
static uint32_t lastG1Seen = 0;        // leaf.g1At of the last reading we used
static uint32_t lastSaveMs = 0, lastOdoMs = 0, lastGearMs = 0;
static uint32_t carOffSince = 0, lastOnMs = 0;
static bool wantOdo = false;
static uint32_t odoNow = ODO_NONE;
static uint8_t gearFails = 0;
static bool wasMoving = false;         // seen in Drive/Reverse since the last Park
static bool parkSavePending = false;   // save again once the odometer is read
static uint32_t lastAccSeen = 0, lastOutsideSeen = 0;
static float climateWh = 0, auxWh = 0;
static float outsideSum = 0; static uint32_t outsideN = 0;
static bool accSeen = false;
static uint32_t coveredMs = 0, driveMs = 0, lastG2Seen = 0;

static const uint32_t GAP_BRIDGE_MS = 30000;
// Check on the current reading: charge (Ah) through the pack by each of the
// reply's two current values, and energy by the second, to compare with the
// battery's own SOC drop. Logged at Park and at the end of a trip.
static double ah1 = 0, ah2 = 0, wh2 = 0;
// Current correction, learned from the battery's own count. The pack's SOC
// drop x its capacity (Ah) is the charge the battery says left it; the
// current reading added up over the same time should say the same. The
// ratio of the two, gathered over drives until the SOC has dropped 10% of
// the pack, becomes the correction (blended 70/30 with the previous one
// after the first). Only the SOC drop and the current over the same stretch
// count: stretches with the car off (where the SOC can drift) never do.
static float calSocAt = -1;     // SOC where this trip's last contribution ended
static double calAhAt = 0;      // ah1 there
static const float CAL_MIN_SOC_SHARE = 0.10f;
static uint32_t stopSince = 0;         // in Drive but not moving (a light, a drive-thru), since
static bool stopSaved = true;          // saved during this stop already

// Finer distance. The odometer only steps once per mile (or km), so on its
// own a trip's distance is off by up to a whole unit at each end. We know
// exactly where each step happens, so we fill in the two partial units:
//   start piece: from the start to the first step
//   end piece:   from the last step to now
// each as (rolling time in that piece) x (speed). The speed comes from the
// whole units in between (distance / rolling time), so it's this trip's own
// speed; a trip with no whole unit uses the average of recent trips.
// "Rolling" = in Drive with the motor pushing or braking (not sitting at a
// light), so stops don't count as distance. Each piece is capped at one unit.
static uint32_t odoFirstM = ODO_NONE;   // first odometer reading of the trip (metres)
static uint32_t odoSeenM = ODO_NONE;    // latest reading
static uint32_t tickFirstM = ODO_NONE, tickLastM = ODO_NONE;   // first and last step seen (metres)
static float tickFirstRoll = 0, tickLastRoll = 0;   // rolling ms at those steps
static uint32_t tickSecondM = ODO_NONE, tickPrevM = ODO_NONE;  // the step after the first, and before the last
static float tickSecondRoll = 0, tickPrevRoll = 0;
static float rollMs = 0, rollAtRead = 0;            // rolling ms so far, and at the previous reading
static uint32_t unitM = 1609;                       // one odometer step in metres (1 mi or 1 km)
static float histSpeed = 0;                         // metres per rolling ms, recent trips (0 = none)
static float edgeSpeed = 0;                         // this trip: speed in the whole units at each end (m/ms)

// Wheel speed (2011-2017 cars). Integrated over time it gives distance in
// "raw units x ms"; the odometer's whole miles give the scale (metres per
// raw unit x ms), learned on every trip and kept in settings. With it, the
// two partial miles come straight from the wheels instead of the rolling-time
// estimate above, which stays as the fallback (2018+ cars, missed readings).
static double rawInt = 0;               // integral of the speed signal so far
static double rawAtRead = 0;            // ...at the previous odometer reading
static double tickFirstRaw = 0, tickLastRaw = 0, tickPrevRawK = 0;
static uint16_t spdGaps = 0, gapsAtFirstTick = 0, gapsAtLastTick = 0, gapsAtPrevK = 0;
static float lastRaw = 0;
static uint32_t lastSpdMs = 0, lastSpdTry = 0;
static bool spdSeen = false;
static uint8_t spdFails = 0;
static uint32_t prevKM = ODO_NONE;      // last step used for a per-unit scale
static float kSum = 0, kSqSum = 0; static uint16_t kN = 0;   // per-unit scales this trip
static const uint32_t SPEED_EVERY_MS = 2000;
static const uint32_t SPEED_GAP_MS = 20000;  // longer without a reading = can't integrate across it (shorter: straight line between readings)

// This trip's own scale: whole units from the first step to the last over
// the speed integral between them (step timing errors only at the two ends).
// Used only if the readings look like a real speed signal: each unit's scale
// within 15% of the others (they wobble a little: steps are timed to 3 s).
static float tripScale() {
  if (kN < 2 || tickLastM <= tickFirstM || gapsAtLastTick != gapsAtFirstTick || tickLastRaw <= tickFirstRaw) return 0;
  const float mean = kSum / kN, var = kSqSum / kN - mean * mean;
  if (mean <= 0 || sqrtf(std::max(0.0f, var)) >= 0.15f * mean) return 0;
  return (float)((tickLastM - tickFirstM) / (tickLastRaw - tickFirstRaw));
}
static bool gearReadable();

// Speed readings are up to date (no gap running right now).
static bool speedCurrent() { return (!tripLive.moving && gearReadable()) || millis() - lastSpdMs <= SPEED_GAP_MS; }

// Best scale now: this trip's, else the learned one. 0 = none.
static float speedScale() {
  const float k = tripScale();
  return k > 0 ? k : settings.speedK;
}

// Wheels turning? Pack power minus heater/A/C and accessories is the motor's
// share: near zero when sitting still in Drive. Without accessory readings,
// "in Drive" has to do.
static bool rolling(float kw, uint32_t now) {
  if (!tripLive.moving) return false;
  if (leaf.accAt && now - leaf.accAt < 15000) return fabsf(kw - (leaf.climateW + leaf.auxW) / 1000.0f) > 0.7f;
  return true;
}

// Typical speed for trips too short to measure their own (metres per ms):
// the median "speed near the ends" of recent trips. Short trips use the same
// streets as the ends of longer ones (your neighborhood, the store's), which
// are slower than the highway in the middle. Falls back to whole-trip
// averages for trips logged before this was recorded.
static float recentSpeed() {
  double m = 0, ms = 0;
  const uint32_t n = storageTripCount();
  TripRec r;
  uint8_t edges[10]; int ne = 0;
  for (uint32_t i = n, k = 0; i-- > 0 && k < 10;) {
    if (!storageReadTrip(i, r) || (r.flags & TRIP_CHARGE)) continue;
    if (r.edgeKmh && ne < 10) edges[ne++] = r.edgeKmh;
    uint32_t d;
    if (!tripMetres(r, d) || d < 1000) continue;
    const uint32_t t = r.rollS ? r.rollS : (r.driveS != COUNT_NONE ? r.driveS : 0);
    if (t < 60) continue;
    m += d; ms += t * 1000.0; k++;
  }
  if (ne >= 2) {
    // Tiny insertion sort (std::sort on a 10-byte array trips a false GCC 14 bounds warning).
    for (int i = 1; i < ne; i++) { const uint8_t v = edges[i]; int j = i - 1; while (j >= 0 && edges[j] > v) { edges[j + 1] = edges[j]; j--; } edges[j + 1] = v; }
    return edges[(ne - 1) / 2] / 3600.0f; }   // lower median, km/h -> m/ms
  return ms > 0 ? (float)(m / ms) : 0;
}

// Best estimate of where the trip started and where the car is now (metres).
// Speed over one stretch between steps (metres per rolling ms), or fallback.
static float stretchSpeed(uint32_t m0, float r0, uint32_t m1, float r1, float fallback) {
  if (m0 == ODO_NONE || m1 == ODO_NONE || m1 <= m0 || r1 - r0 < 15000) return fallback;
  return (m1 - m0) / (r1 - r0);
}

static bool distanceEstimate(uint32_t& startM, uint32_t& endM) {
  if (odoFirstM == ODO_NONE) return false;
  float v = histSpeed > 0 ? histSpeed : 0.011f;     // 0.011 m/ms = 40 km/h if nothing better
  if (tickFirstM == ODO_NONE) {                      // no step yet: under one unit so far
    const float k = speedScale();
    const float d = (k > 0 && spdSeen && spdGaps == 0 && speedCurrent()) ? (float)(k * rawInt) : v * rollMs;
    startM = odoFirstM;
    endM = odoFirstM + (uint32_t)std::min((float)unitM * 0.95f, d);
    return true;
  }
  // Each end piece uses the speed of the whole unit next to it (city streets
  // at the ends, highway in the middle), else the trip's average, else recent trips.
  v = stretchSpeed(tickFirstM, tickFirstRoll, tickLastM, tickLastRoll, v);
  const float vStart = stretchSpeed(tickFirstM, tickFirstRoll, tickSecondM, tickSecondRoll, v);
  const float vEnd = stretchSpeed(tickPrevM, tickPrevRoll, tickLastM, tickLastRoll, v);
  edgeSpeed = tickSecondM != ODO_NONE ? (vStart + vEnd) / 2 : 0;
  float a = std::min((float)unitM, vStart * tickFirstRoll);
  float c = std::min((float)unitM * 0.95f, vEnd * std::max(0.0f, rollMs - tickLastRoll));
  // Wheel speed, where the readings cover the piece without gaps: better.
  const float k = speedScale();
  if (k > 0 && spdSeen) {
    if (gapsAtFirstTick == 0) a = std::min((float)unitM, (float)(k * tickFirstRaw));
    if (spdGaps == gapsAtLastTick && speedCurrent()) c = std::min((float)unitM * 0.95f, (float)(k * (rawInt - tickLastRaw)));
  }
  startM = std::max(odoFirstM, tickFirstM - (uint32_t)a);
  endM = tickLastM + (uint32_t)c;
  return true;
}

static void tripDistanceUpdate();

// Connection-log line comparing the two current values with the battery's
// own count: SOC drop x capacity (Ah). Whichever current matches the SOC is
// the right one (or tells us the scale): once a few drives agree, the energy
// can be corrected for good. Only after 2% SOC, so the SOC's own 0.01% steps
// and its drift don't swamp it.
static void calContribute() {
  if (calSocAt < 0 || leaf.ah <= 0) return;
  const float dSoc = calSocAt - leaf.socPct;            // % of the pack
  const double dAh = ah1 - calAhAt;                     // by the raw current reading
  const uint32_t tripMs = lastOnMs - tripLive.startMs;
  const bool covered = tripMs && coveredMs >= tripMs * 0.9;   // readings didn't miss much
  calSocAt = leaf.socPct; calAhAt = ah1;
  if (!(dSoc > 0.2f && dAh > 0.2 && covered)) return;   // too small to tell, or charging
  settings.calAhRead += (float)dAh;
  settings.calAhSoc += dSoc / 100.0f * leaf.ah;
  if (settings.calAhSoc >= CAL_MIN_SOC_SHARE * leaf.ah) {
    const float k = std::max(0.5f, std::min(1.5f, settings.calAhSoc / settings.calAhRead));
    const float old = settings.curK;
    settings.curK = old > 0 ? 0.7f * old + 0.3f * k : k;
    evlog("current correction x%.3f (this stretch x%.3f: %.1f Ah by SOC, %.1f Ah read; was x%.3f)",
          settings.curK, k, settings.calAhSoc, settings.calAhRead, old > 0 ? old : 1.0f);
    settings.calAhRead = settings.calAhSoc = 0;
  }
  settingsSave();
}

static void logCurrentCheck() {
  const float socAh = (tripLive.socStart - leaf.socPct) / 100.0f * leaf.ah;
  if (socAh < 0.02f * leaf.ah || leaf.ah <= 0) return;
  const float k = settings.curK > 0 ? settings.curK : 1.0f;
  evlog("trip %u check: %.2f Ah by current 1, %.2f by current 2, %.2f by SOC; %.2f kWh net (x%.3f), %.2f uncorrected, %.2f by SOC",
        (unsigned)rec.id, ah1, ah2, socAh, (tripLive.whUsed - tripLive.whIn) / 1000.0f, k,
        (tripLive.whUsed - tripLive.whIn) / 1000.0f / k, socAh * (rec.packVEnd10 ? rec.packVEnd10 / 10.0f : 370.0f) / 1000.0f);
}

// Per-step efficiency ring buffer (see tripSegments()).
// One bar per quarter of the display unit (0.25 mi or 0.25 km), from the
// live trip distance: wheel speed between odometer steps where the car gives
// it (2011-2017, once calibrated), else rolling time, re-anchored at every
// odometer step. Energy is shared out by distance when one update covers
// more than a bar (the estimate catching up at a step).
static float segs[SEG_MAX];
static uint32_t segCount = 0;
static float segLenM = 402.336f;        // bar length in metres
static float segStartM = -1;            // trip distance where the current bar began (-1 = not yet)
static float segNetWh = 0;              // net energy at that point

static void segUpdate(float d) {
  const float net = tripLive.whUsed - tripLive.whIn;
  if (segStartM < 0) { segStartM = d; segNetWh = net; return; }
  if (d <= segStartM) return;           // estimate stepped back at an odometer step: wait
  while (d - segStartM >= segLenM) {
    const float wh = (net - segNetWh) * segLenM / (d - segStartM);
    segs[segCount % SEG_MAX] = wh > 0.5f ? segLenM / (wh / 1000.0f) : SEG_REGEN;
    segCount++;
    segNetWh += wh; segStartM += segLenM;
  }
}
float tripSegmentMetres() { return segLenM; }

int tripSegments(float* out, int max) {
  const int n = (int)std::min<uint32_t>(segCount, std::min(max, SEG_MAX));
  for (int i = 0; i < n; i++) out[i] = segs[(segCount - n + i) % SEG_MAX];
  return n;
}
uint32_t tripSegmentCount() { return segCount; }

// Backup saves. The board has no battery: switching the car off cuts its
// power at once, so whatever isn't saved is lost. Every minute while driving
// (was 5 min: a short drive never got one), every 2 minutes while parked
// with the car on. Stops, Park and the car going quiet save on their own, so
// these only cover the stretch since the last of those.
static const uint32_t BACKUP_SAVE_MS = 60000;
static const uint32_t BACKUP_PARKED_MS = 120000;
static const uint32_t STOP_SAVE_MS = 2000;                // standing still in Drive this long: save
static const uint32_t ODO_EVERY_MS = 60000;
static const uint32_t ODO_MOVING_MS = 3000;   // while driving: catches each odometer step within 3 s
static const uint32_t GEAR_EVERY_MS = 2000;
static const uint32_t GEAR_STOPPED_MS = 800;              // standing still: Park may come any second
static const uint32_t GEAR_SLOW_MS = 30000;               // after 3 failed gear reads
static const uint32_t END_AFTER_MS = 45000;               // car silent this long = trip over

static bool gearReadable() { return gearFails < 3; }

// Pack voltage comes from group 2, a long reply that's the first to go
// missing when the radio is busy (Wi-Fi joining). Current comes every second
// from group 1. Pack voltage moves slowly, so a reading up to 2 minutes old is
// fine for energy; treating a missing one as "0 kW" undercounted the energy
// and made efficiency look too good.
static const uint32_t PACKV_MAX_AGE_MS = 120000;
static bool packVoltsOk() { return leaf.g2 && leaf.packV > 100 && millis() - leaf.g2At < PACKV_MAX_AGE_MS; }

// Pack voltage between readings. The voltage is read every ~5 s but the
// current every second, and the voltage sags under load and rises with regen
// (V = open-circuit voltage - R x current). Using a voltage read while idling
// for a hard-acceleration second overstates the energy (and understates
// regen). So learn the pack's resistance R from pairs of voltage readings
// taken at different currents, and estimate the voltage for each current
// reading from the last voltage reading: V = Vref - R x (I - Iref).
static float packR = 0;                       // learned resistance, ohms (0 = not yet: no correction)
static float vRef = 0, iRef = 0;              // last voltage reading and the current at that moment
static uint32_t vRefAt = 0, lastVoltsG2 = 0;
static bool refPaired = false;               // the reference voltage had a current read with it

static void voltsUpdate() {
  if (leaf.g2At == lastVoltsG2 || !leaf.g2 || leaf.packV <= 100 || leaf.packV >= 500) return;
  lastVoltsG2 = leaf.g2At;
  const float v = leaf.packV, i = leaf.currentA;
  // The current comes from a separate request: only use it if read within
  // 1.5 s of the voltage, or the pair says nothing about the resistance.
  const uint32_t apart = leaf.g2At > leaf.g1At ? leaf.g2At - leaf.g1At : leaf.g1At - leaf.g2At;
  const bool paired = leaf.g1 && apart < 1500;
  if (paired && refPaired && vRefAt && leaf.g2At - vRefAt < 30000 && fabsf(i - iRef) > 30) {
    const float r = -(v - vRef) / (i - iRef);     // ohms
    if (r > 0.01f && r < 0.5f) packR = packR > 0 ? 0.9f * packR + 0.1f * r : r;
  }
  vRef = v; iRef = i; vRefAt = leaf.g2At; refPaired = paired;   // newest reading is always the reference
}

static float packVolts() {
  if (packR <= 0 || !vRefAt || millis() - vRefAt > PACKV_MAX_AGE_MS) return leaf.packV;
  const float v = vRef - packR * (leaf.currentA - iRef);
  return std::max(0.85f * vRef, std::min(1.15f * vRef, v));   // never more than 15% from the reading
}
float tripPackResistance() { return packR; }

static float powerKw() {
  if (!packVoltsOk()) return 0;
  return packVolts() * currentCal() / 1000.0f;   // + = out of pack, with the learned current correction
}

static bool isBlip(const TripRec& r) {
  bool moved = r.odoStartM != ODO_NONE && r.odoEndM != ODO_NONE && r.odoEndM > r.odoStartM;
  return r.durationS < 60 && !moved && !(r.flags & TRIP_CHARGE);
}

static void fillEnd() {
  rec.durationS = (lastOnMs - tripLive.startMs) / 1000;
  rec.socEnd = (uint16_t)lroundf(leaf.socPct * 100);
  rec.whUsed = (uint32_t)lroundf(tripLive.whUsed);
  rec.whIn = (uint32_t)lroundf(tripLive.whIn);
  rec.ah100 = (uint16_t)lroundf(leaf.ah * 100);
  rec.hx100 = (uint16_t)lroundf(leaf.hxPct * 100);
  if (leaf.sohLbc > 0) rec.sohLbc100 = (uint16_t)lroundf(leaf.sohLbc * 100);
  { uint32_t a, b; if (distanceEstimate(a, b)) { rec.odoStartM = a; rec.odoEndM = b; } }
  rec.rollS = (uint16_t)std::min(65534.0f, rollMs / 1000.0f);
  rec.curK10k = settings.curK > 0 ? (uint16_t)lroundf(settings.curK * 10000) : 0;
  rec.edgeKmh = (uint8_t)std::min(200L, lroundf(edgeSpeed * 3600));
  if (leaf.gids && millis() - leaf.gidsAt < 60000) {
    if (!rec.gidStart) rec.gidStart = leaf.gids;
    rec.gidEnd = leaf.gids;
  }
  const uint32_t tripMs = lastOnMs - tripLive.startMs;
  rec.coveragePct = tripMs ? (uint8_t)std::min(100UL, (unsigned long)((coveredMs * 100ULL + tripMs / 2) / tripMs)) : 100;
  rec.driveS = (uint16_t)std::min(65534UL, (unsigned long)(driveMs / 1000));
  // Never got all four tires: keep whatever this trip did read.
  float lo, hi;
  if (!rec.psiHi2 && leaf.tpms && leaf.tpmsAt >= tripLive.startMs && tireRange(lo, hi)) {
    rec.psiLo2 = (uint8_t)std::min(255L, lroundf(lo * 2));
    rec.psiHi2 = (uint8_t)std::min(255L, lroundf(hi * 2));
  }
  if (accSeen) {
    rec.climateWh = (uint16_t)std::min(65534L, lroundf(climateWh));
    rec.auxWh = (uint16_t)std::min(65534L, lroundf(auxWh));
  }
  if (outsideN) rec.outsideC = (int8_t)lroundf(outsideSum / outsideN);
  if (leaf.qcCount != COUNT_NONE)   rec.qcCount = leaf.qcCount;
  if (leaf.l1l2Count != COUNT_NONE) rec.l1l2Count = leaf.l1l2Count;
  bool moved = rec.odoStartM != ODO_NONE && rec.odoEndM != ODO_NONE && rec.odoEndM > rec.odoStartM;
  bool charged = rec.socEnd > rec.socStart + 100 && tripLive.whIn > tripLive.whUsed;   // +1% SOC
  if (charged && !moved) rec.flags |= TRIP_CHARGE; else rec.flags &= ~TRIP_CHARGE;
  // Date it now if the clock got set since the trip started.
  if (rec.startEpoch == 0 && clockValid() && rec.bootId == clockBootId())
    rec.startEpoch = clockNow() - (clockUptime() - rec.startUptime);
}

// One 96-byte record rewrite. Takes a few ms.
static bool saveFailedLogged = false;
static void save(const char* why) {
  if (!tripLive.active) return;
  fillEnd();
  const bool ok = storageWriteTrip(recIndex, rec);
  lastSaveMs = millis();
  Serial.printf("[trip] %u saved (%s)%s\n", (unsigned)rec.id, why, ok ? "" : " FAILED");
  // A failed write is rare but loses the drive: always say so (once per trip
  // in a row, the log collapses repeats anyway).
  if (!ok && !saveFailedLogged) { evlog("trip %u: couldn't save (%s, record %u)", (unsigned)rec.id, why, (unsigned)recIndex); saveFailedLogged = true; }
  if (ok) saveFailedLogged = false;
}

static void start() {
  memset(&rec, 0, sizeof rec);
  rec.bootId = clockBootId();
  rec.startEpoch = clockNow();
  rec.startUptime = clockUptime();
  rec.odoStartM = rec.odoEndM = ODO_NONE;
  rec.socStart = (uint16_t)lroundf(leaf.socPct * 100);
  rec.tMin = 127; rec.tMax = -128;
  rec.qcCount = rec.l1l2Count = COUNT_NONE;
  rec.peakKw10 = rec.peakRegenKw10 = PEAK_NONE;
  rec.cellSpreadMv = COUNT_NONE;
  rec.outsideC = TEMP_NONE;
  rec.climateWh = rec.auxWh = COUNT_NONE;
  rec.v12Low10mV = 0;
  rec.fw = LEAFDASH_FW;
  rec.coveragePct = COVER_NONE;
  rec.driveS = COUNT_NONE;
  rec.rollS = 0; rec.edgeKmh = 0;
  if (leaf.gids && millis() - leaf.gidsAt < 60000) rec.gidStart = leaf.gids;
  recIndex = storageNewTrip(rec);

  tripLive = TripLive();
  tripLive.active = true;
  tripLive.id = rec.id;
  tripLive.startMs = millis();
  tripLive.socStart = leaf.socPct;
  lastSaveMs = lastOnMs = millis();
  lastOdoMs = lastGearMs = 0;
  lastG1Seen = 0;
  wantOdo = true;
  odoNow = ODO_NONE;
  odoFirstM = odoSeenM = tickFirstM = tickLastM = tickSecondM = tickPrevM = ODO_NONE;
  rollMs = rollAtRead = tickFirstRoll = tickLastRoll = tickSecondRoll = tickPrevRoll = 0;
  histSpeed = recentSpeed();
  edgeSpeed = 0;
  rawInt = rawAtRead = tickFirstRaw = tickLastRaw = tickPrevRawK = 0;
  spdGaps = gapsAtFirstTick = gapsAtLastTick = gapsAtPrevK = 0;
  lastRaw = 0; lastSpdMs = millis(); lastSpdTry = 0; spdSeen = false; spdFails = 0;
  prevKM = ODO_NONE; kSum = kSqSum = 0; kN = 0;
  wasMoving = parkSavePending = false;
  stopSince = 0; stopSaved = true;
  ah1 = ah2 = wh2 = 0;
  calSocAt = leaf.socPct; calAhAt = 0;
  lastAccSeen = leaf.accAt; lastOutsideSeen = leaf.outsideAt;
  climateWh = auxWh = 0; accSeen = false;
  coveredMs = driveMs = 0; lastG2Seen = leaf.g2At;
  segCount = 0; segStartM = -1; segNetWh = 0;
  segLenM = 0.25f * (distUnit() == ODO_KM ? 1000.0f : 1609.344f);
  outsideSum = 0; outsideN = 0;
  Serial.printf("[trip] %u started, SOC %.1f%%\n", (unsigned)rec.id, leaf.socPct);
}

void tripBegin() {
  uint32_t n = storageTripCount();
  TripRec r;
  if (!n || !storageReadTrip(n - 1, r) || (r.flags & TRIP_COMPLETE)) return;
  if (isBlip(r)) {
    storageDropLastTrip(r.id);
    Serial.printf("[trip] %u dropped at boot (under a minute, no distance)\n", (unsigned)r.id);
  } else {
    r.flags |= TRIP_COMPLETE;
    storageWriteTrip(n - 1, r);
    // Not parked at the end: the car was switched off in Drive (or the power
    // cut out). The trip is kept as of its last save (last stop, or backup).
    if (r.flags & TRIP_PARKED) Serial.printf("[trip] %u closed at boot\n", (unsigned)r.id);
    else evlog("trip %u: switched off without Park; kept as of its last save", (unsigned)r.id);
  }
}

bool tripDrivingKwh(float& kwh) {
  if (!tripLive.active || !tripLive.accKnown) return false;
  kwh = (tripLive.whUsed - tripLive.whIn - tripLive.climateWh - tripLive.auxWh) / 1000.0f;
  return true;
}
bool recDrivingKwh(const TripRec& r, float& kwh) {
  if (r.climateWh == COUNT_NONE || r.auxWh == COUNT_NONE) return false;
  kwh = ((float)r.whUsed - (float)r.whIn - r.climateWh - r.auxWh) / 1000.0f;
  return true;
}

bool tripGidKwh(float& kwh) {
  if (!tripLive.active || !rec.gidStart || !leaf.gids || millis() - leaf.gidsAt > 60000) return false;
  const int used = (int)rec.gidStart - (int)leaf.gids;
  if (used < GID_MIN_USED) return false;
  kwh = used * WH_PER_GID / 1000.0f;
  return true;
}

void tripNew() {
  if (!tripLive.active || tripLive.moving) return;
  evlog("trip %u: split by hand, new trip starts", (unsigned)rec.id);
  tripEnd("split");               // the next reading starts the new one
}

void tripEnd(const char* why) {
  if (!tripLive.active) return;
  rec.flags |= TRIP_COMPLETE;
  save(why);
  tripLive.active = false;
  tripLive.moving = false;
  wantOdo = false;
  if (isBlip(rec)) {
    storageDropLastTrip(rec.id);
    Serial.printf("[trip] %u dropped (under a minute, no distance)\n", (unsigned)rec.id);
  }
}

// Charging detection: in Park (not moving), power into the pack > 0.8 kW for
// 20 s starts a session; under 0.3 kW for 30 s ends it.
static void chargeUpdate(bool carOn, uint32_t now) {
  static uint32_t inSince = 0, outSince = 0, lastAt = 0;
  float kw = -powerKw();                                   // + = into pack
  bool parked = !tripLive.moving;
  if (!carOn || !parked) { chargeLive.active = false; inSince = outSince = 0; return; }
  if (!chargeLive.active) {
    if (kw > 0.8f) {
      if (!inSince) inSince = now;
      else if (now - inSince > 20000) {
        chargeLive = ChargeLive();
        chargeLive.active = true;
        chargeLive.startMs = now;
        chargeLive.socStart = leaf.socPct;
        lastAt = leaf.g1At;
        Serial.println("[charge] started");
      }
    } else inSince = 0;
    return;
  }
  chargeLive.kw = kw > 0 ? kw : 0;
  if (leaf.g1At != lastAt) {
    if (lastAt && leaf.g1At - lastAt < 10000 && kw > 0) chargeLive.whAdded += kw * 1000 * (leaf.g1At - lastAt) / 3600000.0f;
    lastAt = leaf.g1At;
  }
  if (kw < 0.3f) {
    if (!outSince) outSince = now;
    else if (now - outSince > 30000) { chargeLive.active = false; outSince = 0; Serial.println("[charge] ended"); }
  } else outSince = 0;
}

void tripUpdate() {
  const uint32_t now = millis();
  const bool carOn = linkState == LINK_RUN && failsInRow < 3 && fresh(leaf.g1, leaf.g1At);
  voltsUpdate();
  chargeUpdate(carOn, now);

  if (!tripLive.active) {
    if (carOn && now - leaf.g1At < 3000) start();
    return;
  }

  if (!carOn) {
    // The car stopped answering (switched off, or the dongle link dropped).
    // Save right away: if the car is being switched off, power goes any
    // second; if it's a link drop mid-drive, nothing more can be measured
    // until it's back, and the car may be switched off before then.
    if (!carOffSince) {
      carOffSince = now;
      save("car not answering");
      evlog("trip %u: car stopped answering, saved", (unsigned)rec.id);
    }
    if (now - carOffSince > END_AFTER_MS) { tripEnd(); carOffSince = 0; }
    return;
  }
  carOffSince = 0;
  lastOnMs = now;
  if (!gearReadable()) tripLive.moving = true;   // can't tell: assume driving

  // New group-1 reading: integrate energy, track temperatures.
  if (leaf.g1At != lastG1Seen) {
    float kw = powerKw();
    // Energy since the last reading: this power over the time since then. A
    // gap of up to 30 s (dongle busy, radio shared with Wi-Fi) is bridged
    // that way (it used to be dropped past 10 s); longer gaps are left out
    // and show up as lower "coverage".
    if (lastG1Seen && leaf.g1At - lastG1Seen < GAP_BRIDGE_MS && packVoltsOk()) {
      const uint32_t gap = leaf.g1At - lastG1Seen;
      const float hours = gap / 3600000.0f;
      if (kw > 0) tripLive.whUsed += kw * 1000 * hours;
      else        tripLive.whIn   += -kw * 1000 * hours;
      ah1 += leaf.currentA * hours;
      ah2 += leaf.current2A * hours;
      wh2 += packVolts() * leaf.current2A * hours;
      coveredMs += gap;                            // energy counted for this stretch
      if (tripLive.moving) driveMs += gap;
      if (rolling(kw, now)) rollMs += gap;
    }
    lastG1Seen = leaf.g1At;
    // Peaks while driving (regen = power into the pack when not charging).
    if (tripLive.moving || !gearReadable()) {
      int16_t kw10 = (int16_t)lroundf(kw * 10);
      if (rec.peakKw10 == PEAK_NONE) rec.peakKw10 = rec.peakRegenKw10 = 0;
      if (kw10 > rec.peakKw10) rec.peakKw10 = kw10;
      if (-kw10 > rec.peakRegenKw10) rec.peakRegenKw10 = -kw10;
    }
    if (fresh(leaf.g2, leaf.g2At) && leaf.cellMax >= leaf.cellMin && leaf.cellMin > 2000) {
      uint16_t diff = leaf.cellMax - leaf.cellMin;
      if (rec.cellSpreadMv == COUNT_NONE || diff > rec.cellSpreadMv) rec.cellSpreadMv = diff;
    }
    if (leaf.v12 > 5 && leaf.v12 < 20) {
      uint16_t v = (uint16_t)lroundf(leaf.v12 * 100);
      if (!rec.v12Low10mV || v < rec.v12Low10mV) rec.v12Low10mV = v;
    }
    // New group-2 reading (every ~5 s): pack voltage and the lowest cell.
    if (leaf.g2At != lastG2Seen && fresh(leaf.g2, leaf.g2At)) {
      lastG2Seen = leaf.g2At;
      if (leaf.packV > 100 && leaf.packV < 500) {
        const uint16_t v = (uint16_t)lroundf(leaf.packV * 10);
        if (!rec.packVStart10) rec.packVStart10 = v;
        rec.packVEnd10 = v;
        if (!rec.packVMin10 || v < rec.packVMin10) rec.packVMin10 = v;
      }
      for (int i = 0; i < 96; i++) {
        const uint16_t c = leaf.cells[i];
        if (c > 2000 && c < 5000 && (!rec.cellLowMv || c < rec.cellLowMv)) { rec.cellLowMv = c; rec.cellLowNo = i + 1; }
      }
    }
    // Tires: first reading of the trip with all four sensors, so close to
    // cold pressure. Sensors only report once the car moves, so this usually
    // lands in the first minute or two.
    if (!rec.psiHi2 && leaf.tpms && leaf.tpmsAt >= tripLive.startMs &&
        leaf.psi[0] > 0 && leaf.psi[1] > 0 && leaf.psi[2] > 0 && leaf.psi[3] > 0) {
      float lo, hi;
      if (tireRange(lo, hi)) {
        rec.psiLo2 = (uint8_t)std::min(255L, lroundf(lo * 2));
        rec.psiHi2 = (uint8_t)std::min(255L, lroundf(hi * 2));
      }
    }
    // GIDs are read a few seconds after the car answers: catch the first one.
    if (!rec.gidStart && leaf.gids && now - leaf.gidsAt < 60000) rec.gidStart = leaf.gids;
    if (fresh(leaf.g4, leaf.g4At)) {
      if (leaf.tMin < rec.tMin) rec.tMin = leaf.tMin;
      if (leaf.tMax > rec.tMax) rec.tMax = leaf.tMax;
    }

    // Save once per stop while still in Drive (a light, a drive-thru), after
    // 5 s standing still. If the car is then switched off without Park, the
    // trip is already saved up to that stop. Standing still = wheel speed 0
    // if we have it, else the motor's share of the power near zero, else (no
    // accessory readings) all power near zero.
    if (tripLive.moving) {
      bool still;
      if (tripLive.speedKmh >= 0 && now - tripLive.speedAt < 6000) still = tripLive.speedKmh < 1;
      else if (leaf.accAt && now - leaf.accAt < 15000) still = !rolling(kw, now);
      else still = fabsf(kw) < 1.0f;
      if (!still) { stopSince = 0; stopSaved = false; }
      else if (!stopSaved) {
        if (!stopSince) stopSince = now;
        else if (now - stopSince >= STOP_SAVE_MS) { stopSaved = true; save("stopped"); wantOdo = true; }
      }
    }
  }

  // Accessory power (read every few seconds): integrate into Wh.
  if (leaf.accAt != lastAccSeen) {
    if (lastAccSeen && leaf.accAt - lastAccSeen < 30000) {
      const float hours = (leaf.accAt - lastAccSeen) / 3600000.0f;
      climateWh += leaf.climateW * hours;
      tripLive.climateWh = climateWh;
      auxWh += leaf.auxW * hours;
      tripLive.auxWh = auxWh;
    }
    accSeen = true;
    tripLive.accKnown = true;
    lastAccSeen = leaf.accAt;
  }
  if (leaf.outsideAt != lastOutsideSeen) {
    lastOutsideSeen = leaf.outsideAt;
    outsideSum += leaf.outsideC; outsideN++;
  }

  if (!tripLive.moving && gearReadable()) { lastRaw = 0; lastSpdMs = now; }   // in Park: not rolling
  if (odoFirstM != ODO_NONE) tripDistanceUpdate();
  if (now - lastOdoMs >= (tripLive.moving ? ODO_MOVING_MS : ODO_EVERY_MS)) wantOdo = true;
  if (now - lastSaveMs >= (tripLive.moving ? BACKUP_SAVE_MS : BACKUP_PARKED_MS)) save("backup");
}

// Live distance for the screen, between odometer steps too.
static void tripDistanceUpdate() {
  uint32_t a, b;
  if (!distanceEstimate(a, b) || b < a) return;
  rec.odoStartM = a; rec.odoEndM = b;
  tripLive.distanceM = (float)(b - a);
  tripLive.distanceKnown = true;
  segUpdate(tripLive.distanceM);
}

bool tripWantsOdometer() { return tripLive.active && wantOdo; }

bool tripWantsSpeed() {
  if (!tripLive.active || !tripLive.moving) return false;
  // Never heard this trip after 5 tries: this car/dongle doesn't give it; check once a minute.
  return millis() - lastSpdTry >= (!spdSeen && spdFails >= 5 ? 60000UL : SPEED_EVERY_MS);
}

void tripSpeed(bool ok, float raw) {
  const uint32_t now = millis();
  lastSpdTry = now;
  if (!ok) { if (spdFails < 255) spdFails++; return; }
  spdFails = 0;
  if (now - lastSpdMs <= SPEED_GAP_MS) rawInt += (raw + lastRaw) / 2.0 * (now - lastSpdMs);
  else if (spdSeen || tripLive.moving) spdGaps++;
  spdSeen = true;
  lastRaw = raw; lastSpdMs = now;
  const float k = speedScale();
  if (k > 0) { tripLive.speedKmh = k * raw * 3600.0f; tripLive.speedAt = now; }
}

// End of a drive: keep this trip's scale (if its miles agreed) for next time.
static void learnSpeedScale() {
  if (kN < 3) return;
  const float k = tripScale();
  if (k <= 0) return;
  const float old = settings.speedK;
  settings.speedK = old > 0 ? 0.7f * old + 0.3f * k : k;
  if (old <= 0) evlog("wheel speed calibrated from the odometer (%u whole units)", (unsigned)kN + 1);
  if (fabsf(settings.speedK - old) > 0.002f * settings.speedK) settingsSave();
}

void tripOdometer(bool ok, uint32_t odo, uint8_t units) {
  wantOdo = false;
  lastOdoMs = millis();
  if (ok && tripLive.active) {
    const uint32_t m = odoToMetres(odo, units);   // same unit whatever the car shows
    const uint32_t u = odoToMetres(1, units);
    odoNow = m;
    // Source changed mid-trip (km reading <-> miles): the two round down
    // differently, so this reading isn't a step. Start counting steps afresh.
    const bool switched = odoFirstM != ODO_NONE && u != unitM;
    unitM = u;
    if (switched) { odoSeenM = m; prevKM = ODO_NONE; }
    else if (odoFirstM == ODO_NONE) odoFirstM = odoSeenM = m;
    else if (m > odoSeenM) {
      // Stepped since the last reading (up to 3 s ago while driving): say it
      // happened halfway between the two readings.
      const float at = (rollAtRead + rollMs) / 2;
      const double atRaw = (rawAtRead + rawInt) / 2;
      // Scale from each whole unit with unbroken speed readings.
      if (prevKM != ODO_NONE && spdGaps == gapsAtPrevK && atRaw - tickPrevRawK > 0) {
        const float k = (float)((m - prevKM) / (atRaw - tickPrevRawK));
        kSum += k; kSqSum += k * k; kN++;
      }
      prevKM = m; tickPrevRawK = atRaw; gapsAtPrevK = spdGaps;
      if (tickFirstM == ODO_NONE) { tickFirstM = m; tickFirstRoll = at; tickFirstRaw = atRaw; gapsAtFirstTick = spdGaps; }
      else if (tickSecondM == ODO_NONE) { tickSecondM = m; tickSecondRoll = at; }
      if (tickLastM != ODO_NONE) { tickPrevM = tickLastM; tickPrevRoll = tickLastRoll; }
      tickLastM = m; tickLastRoll = at; tickLastRaw = atRaw; gapsAtLastTick = spdGaps;
      odoSeenM = m;
    }
    rollAtRead = rollMs;
    rawAtRead = rawInt;
    tripDistanceUpdate();
  }
  if (parkSavePending && tripLive.active) {
    parkSavePending = false;
    save("final odometer");
    tripLive.savedInPark = true;       // now the screen may say "saved"
    evlog("trip %u: saved at Park (%.1f km, %.2f kWh net)", (unsigned)rec.id,
          tripLive.distanceKnown ? tripLive.distanceM / 1000.0f : 0.0f, (tripLive.whUsed - tripLive.whIn) / 1000.0f);
    logCurrentCheck();
    calContribute();
  }
}

bool tripWantsGear() {
  // Standing still in Drive: check more often, so Park is caught (and saved)
  // before the car can be switched off.
  const uint32_t every = !gearReadable() ? GEAR_SLOW_MS : (tripLive.moving && stopSince) ? GEAR_STOPPED_MS : GEAR_EVERY_MS;
  return tripLive.active && millis() - lastGearMs >= every;
}

void tripGear(int8_t gear) {
  lastGearMs = millis();
  if (gear == GEAR_UNKNOWN) {
    if (gearFails < 255) gearFails++;
    if (gearFails == 3 && tripLive.active) evlog("gear: no reading 3 times; Park can't be seen, saving at every stop");
    return;
  }
  if (gearFails >= 3 && tripLive.active) evlog("gear: reading again");
  gearFails = 0;
  if (!tripLive.active) return;
  if (gear == GEAR_DRIVE || gear == GEAR_REVERSE) {
    wasMoving = true;
    tripLive.moving = true;
    tripLive.savedInPark = false;
    rec.flags &= ~TRIP_PARKED;
  } else {
    tripLive.moving = false;
    if (wasMoving) {
      // Shifted into Park: the car may be switched off (cutting our power)
      // any second. Save now, then once more with a final odometer reading;
      // the "saved" screen appears after that second save.
      wasMoving = false;
      rec.flags |= TRIP_PARKED;
      learnSpeedScale();
      if (packR > 0) evlog("pack resistance %u milliohm (for the voltage between readings)", (unsigned)lroundf(packR * 1000));
      save("Park");
      wantOdo = true;
      parkSavePending = true;
    }
  }
}
