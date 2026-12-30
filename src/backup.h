// Moving the trip log between boards, and bringing in Leaf Spy's history.
//
// Backup file (GET /backup.bin), little-endian:
//   16-byte BackupHead, then the TripRec records as stored, then the measured
//   battery curve (socCurveExport()).
// Import takes that file, or Leaf Spy's trip/charge log (TripChrgLog_*.csv,
// one row per trip), and merges it into this board's log: sorted by date,
// trips already here skipped, all renumbered. The log is replaced only once
// the merged copy is completely written.
#pragma once
#include <Arduino.h>

#pragma pack(push, 1)
struct BackupHead {
  uint32_t magic;              // 'LDBK'
  uint16_t version, recSize;   // 1, sizeof(TripRec)
  uint32_t trips, curveBytes;
};
#pragma pack(pop)
static_assert(sizeof(BackupHead) == 16, "BackupHead");
static const uint32_t BACKUP_MAGIC = 0x4B42444C;   // "LDBK"

static const char* const IMPORT_FILE = "/import.tmp";   // the uploaded file (removed at power-on if left over)

struct ImportResult {
  bool ok = false;
  bool leafSpy = false;
  String error;                // plain words, for the web page
  uint32_t found = 0;          // trips in the file
  uint32_t added = 0;
  uint32_t already = 0;        // skipped: in the log already
  uint32_t filled = 0;         // of those already here: Leaf Spy trips that got their missing Ah/SOH/Hx
  uint32_t unreadable = 0;     // skipped: damaged, unfinished or not understood
};

// How many trips a backup made now holds (a trip being recorded is left out).
uint32_t backupTripCount();
// Merge IMPORT_FILE into the log. The file is removed either way. Refused
// while a trip is being recorded.
ImportResult importRun();
// Erase every trip and the measured battery curve. Settings stay. Refused
// while a trip is being recorded. Returns an empty string, or what went wrong.
String eraseTripData();
