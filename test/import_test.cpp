// Backup and import (src/backup.cpp) against the in-memory file system.
// All rows here are made up. Build and run: make -C test import
#include "Arduino.h"
uint32_t g_ms = 1000; time_t g_epoch_base = 0; bool g_epoch_set = false;
#include "LittleFS.h"
MemFS g_fs;
#include "shared.h"
#include "settings.h"
#include "storage.h"
#include "trip.h"
#include "soccurve.h"
#include "backup.h"
void evlog(const char*, ...) {}
LeafData leaf; Settings settings; TripLive tripLive;

static int bad = 0;
static void check(const char* what, bool ok) { printf("  %-66s %s\n", what, ok ? "ok" : "WRONG"); if (!ok) bad++; }
static void put(const char* path, const std::string& s) { g_fs.files[path].assign(s.begin(), s.end()); }
static TripRec at(uint32_t i) { TripRec r; memset(&r, 0, sizeof r); storageReadTrip(i, r); return r; }
static void wipe() { g_fs.files.clear(); storageBegin(); socCurveBegin(); }
static void addTrip(uint32_t epoch, uint32_t dur, uint32_t odoM, uint32_t wh, uint8_t flags = TRIP_COMPLETE) {
  TripRec r; memset(&r, 0, sizeof r);
  r.startEpoch = epoch; r.durationS = dur; r.odoStartM = odoM; r.odoEndM = odoM + 5000; r.whUsed = wh; r.whIn = 50; r.flags = flags; r.fw = LEAFDASH_FW; r.bootId = 7;
  storageNewTrip(r);
}
static std::string backup() {               // what GET /backup.bin sends
  BackupHead h = { BACKUP_MAGIC, 1, sizeof(TripRec), backupTripCount(), SOC_CURVE_BYTES };
  std::string s((char*)&h, sizeof h);
  for (uint32_t i = 0; i < h.trips; i++) { TripRec r = at(i); s.append((char*)&r, sizeof r); }
  uint8_t c[SOC_CURVE_BYTES]; socCurveExport(c); s.append((char*)c, sizeof c);
  return s;
}
static ImportResult import(const std::string& s) { put(IMPORT_FILE, s); return importRun(); }
static bool numbered() { for (uint32_t i = 0; i < storageTripCount(); i++) if (at(i).id != i + 1) return false; return true; }
static bool sorted() { uint32_t l = 0; for (uint32_t i = 0; i < storageTripCount(); i++) { const uint32_t e = at(i).startEpoch; if (!e) continue; if (e < l) return false; l = e; } return true; }

static const char* HEAD = "Date,Time,odo mi,Duration,dist mi,elv ft,Energy,Gids,SGids,EGids,AHr,SOH,Hx,SHVolt,EHVolt,Drive,Regen,Charge,L1/L2,QC\r\n";

int main(int argc, char** argv) {
  settings.newPackAh = 79; settings.tz = "PST8PDT,M3.2.0,M11.1.0";
  setenv("TZ", settings.tz.c_str(), 1); tzset();
  const uint32_t T0 = 1760000000;

  puts("backup from one board into another:");
  wipe();
  addTrip(T0, 600, 1000000, 900); addTrip(0, 700, 1010000, 950); addTrip(T0 + 90000, 800, 1020000, 1000);
  for (int i = 0; i < 40; i++) socCurveAdd(60, 59.9f, 20, 0.055f);
  tripLive.active = true; addTrip(T0 + 95000, 30, 1025000, 40, 0);
  const std::string A = backup();
  check("a trip being recorded is left out", backupTripCount() == 3);
  check("import is refused during a trip", !import(A).ok && storageTripCount() == 4);
  tripLive.active = false;
  wipe();
  addTrip(T0 + 50000, 500, 1015000, 800); addTrip(T0 + 200000, 500, 1030000, 810);
  ImportResult r = import(A);
  check("3 added", r.ok && !r.leafSpy && r.found == 3 && r.added == 3 && storageTripCount() == 5);
  check("sorted by date, numbered 1-5", sorted() && numbered());
  check("the undated trip stays behind the one before it", at(1).startEpoch == 0 && at(1).whUsed == 950);
  check("imported trips don't keep the other board's power-on count", at(0).bootId == 0 && at(2).bootId == 7);
  float w, a, seen; check("battery curve came along", socCurveStep(59, w, a, seen) && fabs(seen - 4) < 0.05);
  const auto before = g_fs.files["/trips.bin"];
  r = import(A);
  socCurveStep(59, w, a, seen);
  check("same file again changes nothing", r.ok && !r.added && r.already == 3 && g_fs.files["/trips.bin"] == before && fabs(seen - 4) < 0.05);
  check("temporary files are gone", !g_fs.files.count("/import.tmp") && !g_fs.files.count("/import.rec") && !g_fs.files.count("/trips.new"));
  check("a cut-off backup is refused", !import(A.substr(0, A.size() - 10)).ok && g_fs.files["/trips.bin"] == before);
  check("an empty file is refused", !import("").ok && g_fs.files["/trips.bin"] == before);
  storageBegin();
  check("the log survives a restart as it is", g_fs.files["/trips.bin"] == before);

  puts("erase all trip data:");
  tripLive.active = true;
  check("refused during a trip", eraseTripData().length() && g_fs.files["/trips.bin"] == before);
  tripLive.active = false;
  put("/trips.new", "x"); put("/trips.tmp", "x");      // leftovers mustn't bring trips back
  check("trips and curve are gone", !eraseTripData().length() && storageTripCount() == 0 && !socCurveStep(59, w, a, seen));
  storageBegin(); socCurveBegin();
  check("still gone after a restart", storageTripCount() == 0 && !socCurveStep(59, w, a, seen));
  r = import(A); check("a backup can be imported into the empty log", r.ok && r.added == 3 && storageTripCount() == 3 && numbered());
  wipe(); check("erasing an empty log is fine", !eraseTripData().length());

  puts("Leaf Spy's trip log:");
  wipe();
  const std::string L = std::string(HEAD) +
    "07/04/2025,12:00:00,50000.0,00:20:00,10.0,5,2000,28,200,172,60.125,75.10%,45.20,380.10,370.20,2000,-300,0,100,3\r\n"
    "7/4/2025,14:00:00,50010.0,01:00:00,0.0,0,-5000,-70,172,242,60.125,75.10%,45.20,371.00,390.00,2000,0,-5000,101,3\r\n"
    "12/20/2025,12:00:00,0.0,00:10:00,50100.0,0,-300,-4,80,84,60.000,75.00%,45.00,0.00,360.00,0,0,-5300,102,3\r\n"
    "12/21/2025,12:00:00,0.0,00:10:00,50110.0,0,700,9,84,75,60.000,75.00%,45.00,0.00,360.00,0,0,-5300,102,3\r\n"
    "12/22/2025,12:00:00,50111.0,00:05:00,0.5,0,-5,0,75,75,60.000,75.00%,45.00,360.00,360.00,-5,-40,-5300,102,3\r\n"
    "12/23/2025,12:00:00,garbage\r\n";
  settings.tz = "UTC0";
  check("refused until the time zone is set", !import(L).ok && storageTripCount() == 0);
  settings.tz = "PST8PDT,M3.2.0,M11.1.0";
  r = import(L);
  check("5 added, the broken row skipped", r.ok && r.leafSpy && r.found == 6 && r.added == 5 && r.unreadable == 1);
  TripRec d = at(0);
  check("summer time: noon is 19:00 UTC", d.startEpoch == 1751655600);
  check("winter time: noon is 20:00 UTC", at(2).startEpoch == 1766260800);
  check("energy out = net + regen, regen kept", d.whUsed == 2300 && d.whIn == 300);
  check("10.0 miles, odometer in metres", d.odoStartM == 80467200 && d.odoEndM - d.odoStartM == 16093);
  check("GIDs, volts, health and counts", d.gidStart == 200 && d.gidEnd == 172 && d.packVStart10 == 3801 && d.ah100 == 6013 && d.sohLbc100 == 7510 && d.hx100 == 4520 && d.l1l2Count == 100 && d.qcCount == 3);
  check("values Leaf Spy doesn't have are blank", !d.socStart && !d.socEnd && d.tMin == 127 && d.outsideC == TEMP_NONE && d.climateWh == COUNT_NONE && d.peakKw10 == PEAK_NONE && d.driveS == COUNT_NONE);
  check("charging row", (at(1).flags & TRIP_CHARGE) && at(1).whIn == 5000 && at(1).whUsed == 0);
  check("charging without odometer: end reading used", at(2).odoStartM == at(2).odoEndM && at(2).odoEndM == (uint32_t)llround(50100 * 1609.344));
  check("drive with only the end reading: distance blank", at(3).odoStartM == ODO_NONE && at(3).odoEndM != ODO_NONE && !(at(3).flags & TRIP_CHARGE));
  check("downhill drive isn't taken for charging", !(at(4).flags & TRIP_CHARGE) && at(4).whUsed == 35 && at(4).whIn == 40);
  { const auto b2 = g_fs.files["/trips.bin"]; storageBegin();
    check("old-firmware energy fixes leave these trips alone", g_fs.files["/trips.bin"] == b2); }
  socCurveFitFromTrips(); check("kept out of the battery curve", socCurveFitDrives() == 0);
  r = import(L); check("same file again adds nothing", r.ok && r.added == 0 && r.already == 5);
  wipe(); addTrip(1751655600 + 60, 1100, 80467200, 2300);
  r = import(L); check("a trip LeafDash recorded too is skipped", r.ok && r.already == 1 && r.added == 4 && at(0).fw == LEAFDASH_FW);
  { std::string k = L; k.replace(k.find("odo mi"), 6, "odo km"); k.replace(k.find("dist mi"), 7, "dist km");
    size_t p; for (const char* s : { "07/04/2025", "7/4/2025", "12/20/2025", "12/21/2025", "12/22/2025", "12/23/2025" }) { p = k.find(std::string("\n") + s); int x, y, z; sscanf(s, "%d/%d/%d", &x, &y, &z); k.replace(p + 1, strlen(s), std::to_string(y) + "/" + std::to_string(x) + "/" + std::to_string(z)); }
    wipe(); r = import(k); check("day/month dates and km", r.ok && r.added == 5 && at(0).startEpoch == 1751655600 && at(0).odoStartM == 50000000); }
  { // the same Ah/SOH/Hx on many rows is kept as written
    std::string k = HEAD; char b[200];
    for (int i = 0; i < 60; i++) { snprintf(b, sizeof b, "%d/%d/2025,12:00:00,%d.0,00:10:00,5.0,0,1000,14,200,186,60.000,75.00%%,45.00,380.00,370.00,1000,-10,0,100,3\r\n", 1 + i / 28, 1 + i % 28, 40000 + i * 10); k += b; }
    wipe(); addTrip(1735732800, 600, 60000000, 777);              // a LeafDash trip without Ah, before and in between
    r = import(k);
    auto withAh = [&] { uint32_t c = 0; for (uint32_t i = 0; i < storageTripCount(); i++) { const TripRec t = at(i); if (t.ah100 == 6000 && t.sohLbc100 == 7500 && t.hx100 == 4500) c++; } return c; };
    check("60 rows with the same battery readings all keep them", r.ok && r.added == 60 && r.filled == 0 && withAh() == 60);
    const auto whole = g_fs.files["/trips.bin"];
    for (uint32_t i = 10; i < 50; i++) { TripRec t = at(i); t.ah100 = t.sohLbc100 = t.hx100 = 0; storageWriteTrip(i, t); }
    r = import(k);
    check("blank battery readings are filled in by importing again", r.ok && r.added == 0 && r.already == 60 && r.filled == 40 && g_fs.files["/trips.bin"] == whole); }
  check("some other CSV is refused", !import("a,b,c\n1,2,3\n").ok);

  if (argc > 1) {
    printf("real Leaf Spy file:\n");
    FILE* f = fopen(argv[1], "rb"); if (!f) { puts("  can't open it"); return 1; }
    std::string s; char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n); fclose(f);
    wipe(); addTrip(1796000000, 600, 133000000, 900);
    r = import(s);
    double m = 0, wh = 0; int ch = 0, noDist = 0;
    for (uint32_t i = 0; i < storageTripCount(); i++) { TripRec t = at(i); if (!(t.flags & TRIP_LEAFSPY)) continue; if (t.flags & TRIP_CHARGE) { ch++; continue; } if (t.odoStartM == ODO_NONE) { noDist++; continue; } m += t.odoEndM - t.odoStartM; wh += (double)t.whUsed - t.whIn; }
    printf("  %u rows: %u added, %u already here, %u unreadable, %u filled in; %d charging, %d without distance; %.0f mi, %.2f mi/kWh %s\n", r.found, r.added, r.already, r.unreadable, r.filled, ch, noDist, m / 1609.344, m / 1609.344 / (wh / 1000), r.error.c_str());
    check("sorted and numbered", r.ok && sorted() && numbered());
    r = import(s); check("again: nothing added", r.ok && !r.added);
  }
  if (bad) { printf("%d import check(s) failed\n", bad); return 1; }
  puts("import: all ok");
}
