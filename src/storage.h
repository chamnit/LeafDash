// Trip log on the board's flash (LittleFS).
//
//   /trips.bin    one 96-byte TripRec per trip, kept for the life of the car
#pragma once
#include <Arduino.h>

enum : uint8_t { ODO_UNKNOWN = 0, ODO_KM = 1, ODO_MI = 2 };
enum : uint8_t { TRIP_COMPLETE = 0x01, TRIP_CHARGE = 0x02, TRIP_PARKED = 0x04, TRIP_SIGNFIX = 0x08,
                 TRIP_RESCALED = 0x10,     // energy recorded with the 1st current value, rescaled at boot (see storage.cpp)
                 TRIP_LEAFSPY = 0x20 };    // imported from Leaf Spy's trip log (backup.cpp)
static const uint32_t ODO_NONE = 0xFFFFFFFFUL;

#pragma pack(push, 1)
struct TripRec {               // 96 bytes
  uint32_t magic;              // 'LDT6'
  uint32_t id;                 // 1, 2, 3... (matching key for exports and Sheets)
  uint32_t bootId;             // power-on session  } to fill in the date later if the
  uint32_t startUptime;        // seconds since boot } clock wasn't set at the start
  uint32_t startEpoch;         // UTC seconds, 0 = date unknown
  uint32_t durationS;
  uint32_t odoStartM, odoEndM; // car odometer in metres (always), ODO_NONE if not read
  uint16_t socStart, socEnd;   // % x 100
  uint32_t whUsed;             // energy out of the pack
  uint32_t whIn;               // energy into the pack (regen / charging)
  uint16_t gidStart, gidEnd;   // GIDs, 0 = not read
  int8_t   tMin, tMax;         // pack temperature, deg C
  uint8_t  psiLo2, psiHi2;     // lowest / highest tire, first reading of the trip (near cold), psi x 2, 0 = not read
  uint16_t ah100;              // capacity at end, Ah x 100 (SOH = this / new-pack Ah)
  uint16_t hx100;              // Hx at end, % x 100
  uint8_t  flags;              // TRIP_COMPLETE, TRIP_CHARGE, TRIP_PARKED
  uint16_t qcCount;            // car's lifetime quick-charge count, COUNT_NONE if not read
  uint16_t l1l2Count;          // car's lifetime L1/L2 charge count, COUNT_NONE if not read
  int16_t  peakKw10;           // highest power out of the pack while driving, kW x 10, PEAK_NONE if not tracked
  int16_t  peakRegenKw10;      // highest power into the pack while driving, kW x 10 (positive)
  uint16_t cellSpreadMv;       // largest highest-minus-lowest cell seen, mV, COUNT_NONE if not tracked
  int8_t   outsideC;           // average outside temperature, deg C, TEMP_NONE if not read
  uint16_t climateWh;          // heater / A/C energy, Wh, COUNT_NONE if not read
  uint16_t auxWh;              // other accessories (lights, fans, 12V charging...), Wh, COUNT_NONE if not read
  uint16_t v12Low10mV;         // lowest 12V battery voltage, 10 mV units, 0 if not read
  uint8_t  fw;                 // LEAFDASH_FW that recorded the trip, 0 = before versions existed
  uint8_t  coveragePct;        // % of the trip with good battery readings, COVER_NONE if not tracked
  uint16_t driveS;             // seconds in Drive or Reverse, COUNT_NONE if not tracked
  uint16_t cellLowMv;          // lowest single cell voltage seen, mV, 0 if not tracked
  uint8_t  cellLowNo;          // which cell (1..96), 0 if not tracked
  uint16_t packVStart10;       // pack voltage at start, end and lowest, V x 10, 0 if not read
  uint16_t packVEnd10;
  uint16_t packVMin10;
  uint16_t sohLbc100;          // the battery's own SOH (group 0x61, as Leaf Spy shows), % x 100, 0 if not read
  uint16_t rollS;              // seconds actually rolling (Drive, wheels turning), 0 if not tracked
  uint8_t  edgeKmh;             // rolling speed in the first and last whole mile/km (streets near the ends), km/h, 0 if not measured
  uint16_t curK10k;            // firmware 5 only: the SOC-based current correction used (x 10000); 0 otherwise. Undone at boot, see storage.cpp
  uint8_t  reserved[2];        // room for future fields without another layout change (zeros)
};
#pragma pack(pop)

static_assert(sizeof(TripRec) == 96, "TripRec must be 96 bytes");

static const uint32_t TRIP_MAGIC = 0x3654444C;   // "LDT6"  96 bytes (older layouts: see storage.cpp)
static const uint16_t COUNT_NONE = 0xFFFF;
static const int16_t  PEAK_NONE = INT16_MIN;
static const int8_t   TEMP_NONE = INT8_MIN;
static const uint8_t  COVER_NONE = 0xFF;

bool storageBegin();
bool storageFormatted();                                // the file system had to be formatted at this power-on
uint32_t storageTripCount();
bool storageReadTrip(uint32_t index, TripRec& r);      // index 0 = first trip
// Up to n trips from index first, oldest first, in one file read. Returns how
// many were read (records with a bad magic are included: check r.magic).
uint32_t storageReadRange(uint32_t first, TripRec* out, uint32_t n);
uint32_t storageNewTrip(TripRec& r);                    // assigns id, returns index
bool storageWriteTrip(uint32_t index, const TripRec& r);
void storageDropLastTrip(uint32_t id);                   // remove the newest trip
void storageBackfillDates(uint32_t bootId, uint32_t nowEpoch, uint32_t nowUptime);
// Swap in a complete new trip log of n trips (already written to /trips.new).
bool storageReplace(const char* newFile, uint32_t n);
bool storageErase();                                    // remove every trip, for good
uint32_t storageUsedKB();
uint32_t storageTotalKB();
