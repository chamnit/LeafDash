#include "soccurve.h"
#include <LittleFS.h>
#include <math.h>
#include <algorithm>
#include "storage.h"
#include "shared.h"

static const char* FILE_PATH = "/soccurve.bin";
static const uint32_t MAGIC = 0x31435344;          // "DSC1"
static const float MIN_SEEN = 0.5f;                // % of SOC fallen through a step before it counts
static const float FADE_AT = 20.0f;                // % seen: halve the step's totals (follows ageing)
static const int MIN_STEPS = 10;                   // steps measured before a capacity is given

struct Step { float wh, ah, seen; };               // energy, charge and SOC fallen in this 1% step
static Step steps[SOC_STEPS];
static bool dirty = false;

void socCurveBegin() {
  memset(steps, 0, sizeof steps);
  File f = LittleFS.open(FILE_PATH, "r");
  if (!f) return;
  uint32_t m = 0;
  if (f.read((uint8_t*)&m, 4) == 4 && m == MAGIC) f.read((uint8_t*)steps, sizeof steps);
  f.close();
  for (Step& s : steps) if (!(s.seen >= 0 && s.seen < 1000) || !isfinite(s.wh) || !isfinite(s.ah)) s = Step{ 0, 0, 0 };
}

void socCurveSave() {
  if (!dirty) return;
  File f = LittleFS.open(FILE_PATH, "w");
  if (!f) return;
  f.write((const uint8_t*)&MAGIC, 4);
  f.write((const uint8_t*)steps, sizeof steps);
  f.close();
  dirty = false;
}

static_assert(sizeof steps == SOC_CURVE_BYTES, "curve backup size");
void socCurveExport(uint8_t* out) { memcpy(out, steps, sizeof steps); }

void socCurveMerge(const uint8_t* in) {
  for (int i = 0; i < SOC_STEPS; i++) {
    Step s;
    memcpy(&s, in + i * sizeof s, sizeof s);
    if (!(s.seen > steps[i].seen && s.seen < 1000) || !isfinite(s.wh) || !isfinite(s.ah)) continue;
    steps[i] = s;
    dirty = true;
  }
  socCurveSave();
}

void socCurveReset() {
  memset(steps, 0, sizeof steps);
  dirty = true;
  socCurveSave();
}

void socCurveAdd(float socBefore, float socAfter, float whNet, float ahNet) {
  if (!(socBefore > 0 && socBefore <= 100 && socAfter > 0 && socAfter <= 100)) return;
  const float mid = (socBefore + socAfter) / 2;
  const int i = std::max(0, std::min(SOC_STEPS - 1, (int)floorf(mid)));
  Step& s = steps[i];
  s.wh += whNet; s.ah += ahNet; s.seen += socBefore - socAfter;   // regen: both go negative together
  if (s.seen > FADE_AT) { s.wh /= 2; s.ah /= 2; s.seen /= 2; }
  dirty = true;
}

bool socCurveStep(int i, float& whPerPct, float& ahPerPct, float& seen) {
  if (i < 0 || i >= SOC_STEPS) return false;
  const Step& s = steps[i];
  seen = s.seen;
  if (s.seen < MIN_SEEN || s.wh <= 0 || s.ah <= 0) return false;
  whPerPct = s.wh / s.seen;
  ahPerPct = s.ah / s.seen;
  return true;
}

int socCurveCoverage() {
  int n = 0; float a, b, c;
  for (int i = 0; i < SOC_STEPS; i++) if (socCurveStep(i, a, b, c)) n++;
  return n;
}

// ---- First curve from the trip log ----
static const int BANDS = 10, BAND = 10;            // 10% bands
static float fitWh[BANDS];                         // Wh per 1% per band, 0 = not covered
static float fitV = 370;                           // average pack voltage of those drives (for Ah)
static int fitDrives = 0;

void socCurveFitFromTrips() {
  memset(fitWh, 0, sizeof fitWh); fitDrives = 0;
  // Normal equations of: each drive's energy = sum over bands of (band's Wh
  // per %) x (how much of the band the drive's SOC range covered), plus a
  // pull keeping neighbouring bands close (the curve is smooth).
  double N[BANDS][BANDS] = {}, v[BANDS] = {}, cover[BANDS] = {}, vSum = 0;
  static TripRec chunk[16];
  const uint32_t n = storageTripCount();
  for (uint32_t first = 0; first < n; first += 16) {
    const uint32_t got = storageReadRange(first, chunk, 16);
    for (uint32_t j = 0; j < got; j++) {
      const TripRec& r = chunk[j];
      // Firmware 3 on (older ones undercounted energy when readings lagged),
      // not charging, a real SOC drop, few missed readings.
      if (r.magic != TRIP_MAGIC || r.fw < 3 || (r.flags & TRIP_CHARGE) || r.coveragePct == COVER_NONE || r.coveragePct < 90) continue;
      const float s1 = r.socStart / 100.0f, s0 = r.socEnd / 100.0f;
      if (s1 - s0 < 1.0f || s1 > 100.5f || s0 <= 0) continue;
      const double e = (double)r.whUsed - (double)r.whIn;
      if (e <= 0) continue;
      double a[BANDS];
      for (int b = 0; b < BANDS; b++) a[b] = std::max(0.0f, std::min(s1, (float)(b + 1) * BAND) - std::max(s0, (float)b * BAND));
      for (int b = 0; b < BANDS; b++) { cover[b] += a[b]; v[b] += a[b] * e; for (int c = 0; c < BANDS; c++) N[b][c] += a[b] * a[c]; }
      vSum += r.packVStart10 && r.packVEnd10 ? (r.packVStart10 + r.packVEnd10) / 20.0 : 370;
      fitDrives++;
    }
  }
  if (fitDrives < 3) { fitDrives = 0; return; }
  fitV = (float)(vSum / fitDrives);
  // Solve only for bands the drives went through (2% of SOC or more).
  int idx[BANDS], m = 0;
  for (int b = 0; b < BANDS; b++) if (cover[b] >= 2.0) idx[m++] = b;
  if (!m) return;
  const double LAMBDA = 2.0;
  double M[BANDS][BANDS + 1] = {};
  for (int i = 0; i < m; i++) { for (int j = 0; j < m; j++) M[i][j] = N[idx[i]][idx[j]]; M[i][m] = v[idx[i]]; }
  for (int i = 0; i + 1 < m; i++) if (idx[i + 1] == idx[i] + 1) {
    M[i][i] += LAMBDA; M[i + 1][i + 1] += LAMBDA; M[i][i + 1] -= LAMBDA; M[i + 1][i] -= LAMBDA;
  }
  for (int c = 0; c < m; c++) {                       // Gauss-Jordan with pivoting
    int p = c;
    for (int r = c + 1; r < m; r++) if (fabs(M[r][c]) > fabs(M[p][c])) p = r;
    if (fabs(M[p][c]) < 1e-9) return;
    for (int k = 0; k <= m; k++) std::swap(M[c][k], M[p][k]);
    for (int r = 0; r < m; r++) if (r != c) {
      const double f = M[r][c] / M[c][c];
      for (int k = c; k <= m; k++) M[r][k] -= f * M[c][k];
    }
  }
  for (int i = 0; i < m; i++) {
    const double w = M[i][m] / M[i][i];
    if (w > 20 && w < 2000) fitWh[idx[i]] = (float)w;  // Wh per 1%: anything else is nonsense
  }
}

bool socCurveFitted(int step, float& whPerPct) {
  if (step < 0 || step >= SOC_STEPS) return false;
  const float w = fitWh[step / BAND];
  if (w <= 0) return false;
  whPerPct = w;
  return true;
}
int socCurveFittedSteps() { int n = 0; float w; for (int i = 0; i < SOC_STEPS; i++) if (socCurveFitted(i, w)) n++; return n; }
int socCurveFitDrives() { return fitDrives; }

// Every step's Wh and Ah per %: measured ones as measured, else the fit from
// the trip log; the rest straight lines between the nearest known steps.
// Below the lowest known step: the car's own average (its capacity in Ah over
// 100 steps, at the voltage of that lowest step). That used to be the lowest
// step's value carried down flat, but the lowest measured steps are the
// biggest (about 0.78 Ah each against the car's 0.52), so 38 unmeasured steps
// added some 10 Ah that nobody had seen. With the car off, its capacity as
// saved with the last trip; flat if there's none. Above the highest: flat (only a step or two near full).
// False if too few steps are known.
// The car's capacity in Ah: live, else the last trip's (car off), else 0.
static float carAh() {
  if (leaf.ah > 1) return leaf.ah;
  static uint32_t cachedN = UINT32_MAX;
  static float cached = 0;
  const uint32_t n = storageTripCount();
  if (n != cachedN) {
    cachedN = n; cached = 0;
    TripRec r;
    for (uint32_t i = n; i > 0 && i + 5 > n; i--)            // the last few trips: the newest with a reading
      if (storageReadTrip(i - 1, r) && r.ah100 > 100) { cached = r.ah100 / 100.0f; break; }
  }
  return cached;
}

static bool filled(float* wh, float* ah, bool* measured) {
  int last = -1; float c;
  for (int i = 0; i < SOC_STEPS; i++) {
    measured[i] = socCurveStep(i, wh[i], ah[i], c);
    bool known = measured[i];
    if (!known && socCurveFitted(i, wh[i])) { ah[i] = wh[i] / fitV; known = true; }
    if (!known) continue;
    if (last < 0) {                                                                     // below the lowest
      const float cap = carAh();
      const bool car = cap > 1 && ah[i] > 0;
      const float a = car ? cap / SOC_STEPS : ah[i];
      const float w = car ? a * (wh[i] / ah[i]) : wh[i];
      for (int j = 0; j < i; j++) { wh[j] = w; ah[j] = a; }
    }
    else for (int j = last + 1; j < i; j++) {                                            // gap: straight line
      const float t = (float)(j - last) / (i - last);
      wh[j] = wh[last] + t * (wh[i] - wh[last]);
      ah[j] = ah[last] + t * (ah[i] - ah[last]);
    }
    last = i;
  }
  if (last < 0) return false;
  for (int j = last + 1; j < SOC_STEPS; j++) { wh[j] = wh[last]; ah[j] = ah[last]; }      // above the highest: flat
  int n = 0; float fw;
  for (int i = 0; i < SOC_STEPS; i++) if (measured[i] || socCurveFitted(i, fw)) n++;
  return n >= MIN_STEPS;
}

bool socCurveCapacity(float& kwh, float& ah) {
  float w[SOC_STEPS], a[SOC_STEPS]; bool m[SOC_STEPS];
  if (!filled(w, a, m)) return false;
  double sw = 0, sa = 0;
  for (int i = 0; i < SOC_STEPS; i++) { sw += w[i]; sa += a[i]; }
  kwh = (float)(sw / 1000.0); ah = (float)sa;
  return true;
}

bool socCurveKwhLeft(float soc, float& kwh) {
  float w[SOC_STEPS], a[SOC_STEPS]; bool m[SOC_STEPS];
  if (!filled(w, a, m) || !(soc >= 0)) return false;
  soc = std::min(soc, 100.0f);
  const int whole = (int)floorf(soc);
  double sw = 0;
  for (int i = 0; i < whole && i < SOC_STEPS; i++) sw += w[i];
  if (whole < SOC_STEPS) sw += w[whole] * (soc - whole);
  kwh = (float)(sw / 1000.0);
  return true;
}

String socCurveCsv() {
  float w[SOC_STEPS], a[SOC_STEPS]; bool m[SOC_STEPS];
  const bool ok = filled(w, a, m);
  String s = "soc_from,soc_to,wh_per_pct,ah_per_pct,soc_seen,measured,fitted_wh_per_pct\n";
  for (int i = 0; i < SOC_STEPS; i++) {
    float c = steps[i].seen;
    s += String(i) + "," + String(i + 1) + ",";
    if (ok || m[i]) s += String(w[i], 1) + "," + String(a[i], 4);
    else s += ",";
    float fw;
    s += "," + String(c, 2) + "," + (m[i] ? "1" : "0") + "," + (socCurveFitted(i, fw) ? String(fw, 1) : String("")) + "\n";
  }
  return s;
}
