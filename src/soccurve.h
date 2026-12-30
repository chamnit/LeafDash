// How much energy each 1% of the battery's reported SOC really holds.
//
// The battery's SOC isn't linear in energy on every pack: on the test
// car (2017, 30 kWh) it drops fast near full and crawls over the last part, so
// "SOC x capacity" (and GIDs, which follow it) gets a single drive's energy
// wrong by up to 2x. This module measures it: while driving, every bit of
// energy (by the battery current x voltage) is booked to the 1% SOC step the
// battery was in, together with how far the SOC fell. Over many drives each
// step gets its own "Wh per 1% SOC". From those:
//   - the measured usable capacity: the sum over 0-100% (steps not driven
//     through yet are filled in from their neighbours);
//   - energy left at any SOC: the sum of the steps below it.
//
// Kept in flash (/soccurve.bin, 100 steps x 12 bytes). Old data fades: once
// a step has seen 20% of SOC fall, its totals are halved, so it follows the
// pack as it ages.
#pragma once
#include <Arduino.h>

static const int SOC_STEPS = 100;

void socCurveBegin();                                  // load (after storageBegin)
// One stretch of driving: the SOC went from socBefore to socAfter (% x 1)
// while whNet / ahNet (+ = out of the pack) went through the battery.
void socCurveAdd(float socBefore, float socAfter, float whNet, float ahNet);
void socCurveSave();                                   // write to flash if changed

// Per step: Wh and Ah per 1% SOC, false if not measured enough yet.
bool socCurveStep(int step, float& whPerPct, float& ahPerPct, float& socSeen);
int socCurveCoverage();                                // steps measured (0-100)
// Measured usable capacity (0-100% SOC), kWh and Ah. False until enough
// steps are measured (10).
bool socCurveCapacity(float& kwh, float& ah);
// Energy left at this SOC by the measured curve, kWh. False as above.
bool socCurveKwhLeft(float soc, float& kwh);
// Whole curve as CSV (soc, wh_per_pct, ah_per_pct, soc_seen, filled).
String socCurveCsv();
// For backups: the curve as SOC_CURVE_BYTES bytes, and merging one back in.
// Per step the better measured of the two wins (not the sum, so importing the
// same backup twice changes nothing).
static const size_t SOC_CURVE_BYTES = SOC_STEPS * 12;
void socCurveExport(uint8_t* out);
void socCurveMerge(const uint8_t* in);
void socCurveReset();                                  // forget everything (new pack)

// A first, coarse curve from the trip log: each drive is one total over its
// SOC range, so the log is solved for one Wh-per-1% value per 10% band
// (least squares, neighbouring bands kept close). Used for steps not yet
// measured one by one. Run at power-on (after storageBegin), cheap.
void socCurveFitFromTrips();
// Fitted Wh per 1% for this step, false if its band wasn't covered by drives.
bool socCurveFitted(int step, float& whPerPct);
int socCurveFittedSteps();                             // steps with a fitted value
int socCurveFitDrives();                               // drives the fit used
