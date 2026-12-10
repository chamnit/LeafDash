// Trip detection and logging (one summary record per trip).
//
// A trip starts when the battery controller starts answering (car on).
// LeafDash is meant to run without a battery: the car's USB port loses power
// as soon as the car is switched off. So the trip is saved when the car is
// shifted into Park (with a fresh odometer reading), and the screen then says
// it is safe to switch off. A backup save every 5 minutes covers the rare
// power cut that comes without Park (or a dongle that can't read the gear).
#pragma once
#include <Arduino.h>
#include "storage.h"

struct TripLive {
  bool active = false;
  uint32_t id = 0;
  uint32_t startMs = 0;
  float socStart = 0;
  float whUsed = 0, whIn = 0;
  float distanceM = 0;         // metres (show with metresTo())
  bool distanceKnown = false;
  float climateWh = 0;         // heater / A/C energy so far
  float auxWh = 0;             // other accessories (lights, fans, 12V) so far
  bool accKnown = false;       // climate / accessory power has been read this trip
  bool moving = false;         // in Drive/Reverse (or gear unknown and trip running)
  bool savedInPark = false;    // shifted into Park and saved; cleared on Drive
  float speedKmh = -1;         // from the wheel-speed signal, once calibrated (-1 = unknown)
  uint32_t speedAt = 0;
};
extern TripLive tripLive;

// Efficiency per quarter mile (or quarter km, in the display unit) for the
// current trip, oldest first. Each value is metres per kWh of net energy
// (out minus regen) for that stretch; SEG_REGEN means it took no net energy
// (downhill).
static const int SEG_MAX = 120;
static const float SEG_REGEN = 1e9f;
int tripSegments(float* out, int max);
uint32_t tripSegmentCount();     // total bars this trip (changes when a new one is added)
float tripSegmentMetres();       // length of one bar, metres

// Charging: car on, in Park, energy flowing into the pack for 20 s.
struct ChargeLive {
  bool active = false;
  uint32_t startMs = 0;
  float socStart = 0;
  float whAdded = 0;
  float kw = 0;                // charge power, positive
};
extern ChargeLive chargeLive;

// Call once at boot, after storageBegin(). Without a battery the board loses
// power when the car is switched off, so the last trip is closed here instead:
// marked complete, or dropped if it was a short car-on blip that went nowhere.
void tripBegin();

// Call after every battery poll attempt (success or not).
void tripUpdate();

// The trip logic asks for odometer and gear readings; main.cpp does the ELM work.
bool tripWantsOdometer();
// odo in the car's units (ODO_KM / ODO_MI, as read from CAN 0x355 just now)
void tripOdometer(bool ok, uint32_t odo, uint8_t units);

// Wheel speed (2011-2017: CAN 0x284), read every 2 s while driving. raw is
// the signal as broadcast; its scale is learned from the odometer.
bool tripWantsSpeed();
void tripSpeed(bool ok, float raw);

enum : int8_t { GEAR_UNKNOWN = -2, GEAR_REVERSE = -1, GEAR_PARK = 0, GEAR_DRIVE = 1 };
bool tripParkSaving();             // shifted into Park, final save not done yet
bool tripWantsGear();
void tripGear(int8_t gear);

// Close the current trip now (car off while still powered, or before a restart).
void tripEnd(const char* why = "car off");

// In Park: end this trip and start a new one right away (MENU -> Split trip).
void tripNew();

// Energy this trip by the car's own meter (GIDs, ~80 Wh each), for a second
// efficiency figure like Leaf Spy's. False until at least GID_MIN_USED are used.
static const int GID_MIN_USED = 10;
bool tripGidKwh(float& kwh);

// Pack resistance learned from voltage and current readings (ohms, 0 = not
// yet), used to estimate the voltage between voltage readings.
float tripPackResistance();

// Driving-only energy: net energy minus heater/A/C and accessories (kWh), so
// what moved the car. False if the accessory power wasn't read.
bool tripDrivingKwh(float& kwh);
// The same for a saved trip.
bool recDrivingKwh(const TripRec& r, float& kwh);
