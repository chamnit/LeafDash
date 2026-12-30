#include "net.h"
#include "shared.h"
#include "settings.h"
#include "clock.h"
#include "units.h"
#include "storage.h"
#include "trip.h"
#include "web_pages.h"
#include "metrics.h"
#include "evlog.h"
#include "soccurve.h"
#include "backup.h"
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>

NetStatus netStatus;

static WebServer server(80);
static DNSServer dns;
static bool setupMode = false;
static bool routesAdded = false, serverOn = false, mdnsOn = false;
static bool staTrying = false;
static bool staScanning = false;    // joining step 1: background scan for the network
static bool staBlind = false;       // joining a network the scan didn't see (hidden, or scan failed)
static uint8_t staFails = 0;        // failed attempts in a row (retry sooner at first)
static uint32_t staStartMs = 0, lastStaAttempt = 0, restartAtMs = 0;
static uint32_t hotspotUntil = 0;    // keep looking for the phone hotspot until then (set when the car comes on)
static uint8_t notSeen[3] = {0, 0, 0};   // attempts in a row where the network wasn't in the scan, per target
static volatile uint8_t lastDropReason = 0;   // why the network dropped us (ESP-IDF reason code)
static bool quickRetry = false;                // dropped while connected: try again in a few seconds
static bool homeAway = false;
// When the car last came on (0 = not this power-on). In the car with the
// clock not set, the phone hotspot is what's wanted: the phone's automation
// turns it on 10-15 s after the car starts, and home Wi-Fi from the driveway
// usually failed after its full 20 s, holding the hotspot up.
static uint32_t carOnAt = 0;
static uint8_t carTries = 0;                  // Wi-Fi tries since the car came on
static const uint32_t CAR_HOTSPOT_QUICK_MS = 60000;   // first minute: hotspot tries 3 s apart
static uint32_t joinedAt = 0;               // when the station connection came up (for the time log)        // home Wi-Fi wasn't in the last scan: we're probably not at home

static const uint32_t STA_RETRY_MS = 120000;   // retry home Wi-Fi every 2 min while parked
static const uint32_t STA_TIMEOUT_MS = 20000;

// =====================================================================
// Helpers
// =====================================================================
// Device name: the user's, or "LeafDash-XXXX" (last 4 hex digits of the MAC).
// It is also the Wi-Fi network name.
static String defaultName() {
  uint64_t mac = ESP.getEfuseMac();
  char b[32];
  snprintf(b, sizeof b, "%s%04X", SETUP_AP_PREFIX, (unsigned)((mac >> 32) & 0xFFFF));
  return b;
}
static String makeApName() { return settings.name.length() ? settings.name : defaultName(); }

// Web address name (http://<host>.local): the device name in lower case,
// letters and digits only, other characters as '-'. Default "leafdash".
String netHostName() {
  if (!settings.name.length()) return MDNS_NAME;
  String h;
  for (size_t i = 0; i < settings.name.length() && h.length() < 31; i++) {
    char c = settings.name[i];
    if (c == '\'') continue;                       // "Dad's" -> "dads"
    if (isalnum((unsigned char)c)) h += (char)tolower((unsigned char)c);
    else if (h.length() && h[h.length() - 1] != '-') h += '-';
  }
  while (h.length() && h[h.length() - 1] == '-') h.remove(h.length() - 1);
  return h.length() ? h : String(MDNS_NAME);
}

static String jsonEscape(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

static void isoUtc(uint32_t epoch, char* out, size_t n) {
  if (!epoch) { out[0] = 0; return; }
  time_t t = epoch; struct tm tm; gmtime_r(&t, &tm);
  strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

// =====================================================================
// Handlers
// =====================================================================
static String slotsJson() {
  String j;
  for (int i = 0; i < SLOT_COUNT; i++) { if (i) j += ","; j += String(settings.slots[i]); }
  return j;
}

static String metricsJson() {
  String j;
  for (int i = 0; i < M_COUNT; i++) { if (i) j += ","; j += "\"" + String(metricName(i)) + "\""; }
  j += "],\"morder\":[";
  for (int i = 0; i < M_COUNT; i++) { if (i) j += ","; j += String(METRIC_ORDER[i]); }
  return j;
}

// Last time a web page talked to us. An open trips or setup page asks for
// /api/status every few seconds, so this says "someone is using the page".
static uint32_t lastWebMs = 0;
bool netPageInUse() { return lastWebMs && millis() - lastWebMs < 30000; }

static void sendStatus() {
  lastWebMs = millis();
  const bool g1 = fresh(leaf.g1, leaf.g1At), g2 = fresh(leaf.g2, leaf.g2At), g4 = fresh(leaf.g4, leaf.g4At);
  String j = "{";
  j += "\"live\":" + String(g1 ? "true" : "false");
  if (g1) {
    j += ",\"soc\":" + String(leaf.socPct, 2) + ",\"soh\":" + String(leaf.sohPct, 2);
    j += ",\"hx\":" + String(leaf.hxPct, 2) + ",\"ah\":" + String(leaf.ah, 2);
    if (leaf.v12 > 0) j += ",\"v12\":" + String(leaf.v12, 2);
  }
  if (g1 && g2) j += ",\"kw\":" + String(livePowerKw(), 1) + ",\"packV\":" + String(leaf.packV, 1);
  if (g2) j += ",\"cellMin\":" + String(leaf.cellMin) + ",\"cellMax\":" + String(leaf.cellMax);
  if (g2) {                                      // all 96 cells, mV (0 = no reading), for the cell skyline
    j += ",\"cells\":[";
    for (int i = 0; i < 96; i++) { if (i) j += ","; j += String(leaf.cells[i]); }
    j += "]";
  }
  if (leaf.outsideAt && millis() - leaf.outsideAt < 300000) j += ",\"out\":" + String(leaf.outsideC, 0);
  if (g4) j += ",\"tMin\":" + String(leaf.tMin) + ",\"tMax\":" + String(leaf.tMax);
  float kwh = 0;
  if (packKwh(kwh)) j += ",\"kwh\":" + String(kwh, 1) + (leaf.gids ? ",\"gids\":" + String(leaf.gids) : String(""));
  float lo = 0, hi = 0;
  if (tireRange(lo, hi)) j += ",\"psiLo\":" + String(lo, 1) + ",\"psiHi\":" + String(hi, 1);
  j += ",\"psi\":[" + String(leaf.psi[0], 1) + "," + String(leaf.psi[1], 1) + "," + String(leaf.psi[2], 1) + "," + String(leaf.psi[3], 1) + "]";
  j += ",\"link\":\"" + String(linkText()) + "\"";
  j += ",\"trip\":{\"active\":" + String(tripLive.active ? "true" : "false");
  if (tripLive.active) {
    j += ",\"id\":" + String(tripLive.id) + ",\"min\":" + String((millis() - tripLive.startMs) / 60000);
    j += ",\"whUsed\":" + String(tripLive.whUsed, 0) + ",\"whIn\":" + String(tripLive.whIn, 0);
    if (tripLive.distanceKnown) j += ",\"distM\":" + String(tripLive.distanceM, 0);
  }
  j += "}";
  j += ",\"time\":{\"valid\":" + String(clockValid() ? "true" : "false") + ",\"source\":\"" + clockSource() +
       "\",\"rtc\":" + String(clockHasRtc() ? "true" : "false") + ",\"now\":" + String(clockNow()) + "}";
  // Used space: asking LittleFS walks the whole file system, so only every minute.
  static uint32_t usedKB = 0, usedAt = 0;
  if (!usedAt || millis() - usedAt > 60000) { usedKB = storageUsedKB(); usedAt = millis(); }
  j += ",\"store\":{\"usedKB\":" + String(usedKB) + ",\"totalKB\":" + String(storageTotalKB()) +
       ",\"trips\":" + String(storageTripCount()) + "}";
  j += ",\"car\":{\"gen\":" + String(leaf.gen) + ",\"genName\":\"" + genName(leaf.gen) + "\",\"g1len\":" + String(leaf.g1Len) +
       ",\"sohLbc\":" + String(leaf.sohLbc, 2) + "}";
  j += ",\"diag\":{\"tpms\":\"" + jsonEscape(diag.tpms) + "\",\"gear\":\"" + jsonEscape(diag.gear) +
       "\",\"odo\":\"" + jsonEscape(diag.odo) + "\",\"speed\":\"" + jsonEscape(diag.speed) + "\",\"err\":\"" + jsonEscape(lastError) + "\"}";
  j += ",\"fw\":{\"ver\":" + String(LEAFDASH_FW) + ",\"git\":\"" + LEAFDASH_GIT + "\",\"built\":\"" + LEAFDASH_BUILT +
       "\",\"heapKB\":" + String(ESP.getFreeHeap() / 1024) + ",\"upS\":" + String(millis() / 1000) + "}";
  j += ",\"net\":{\"setup\":" + String(setupMode ? "true" : "false") + ",\"host\":\"" + netHostName() + "\",\"ap\":\"" + jsonEscape(netStatus.apName) +
       "\",\"ip\":\"" + netStatus.ip + "\"}";
  j += ",\"settings\":{\"ssid\":\"" + jsonEscape(settings.ssid) + "\",\"hs\":\"" + jsonEscape(settings.hsSsid) + "\",\"ah\":" + String(settings.newPackAh, 1) +
       ",\"tempF\":" + String(settings.tempF ? "true" : "false") +
       ",\"distU\":" + String(settings.distUnits) + ",\"carU\":" + String(settings.carUnits) + ",\"du\":\"" + distName() + "\"" +
       ",\"clk24\":" + String(settings.clock24 ? "true" : "false") + ",\"datef\":" + String(settings.dateFmt) + ",\"slots\":[" + slotsJson() + "],\"metrics\":[" + metricsJson() + "]" +
       ",\"cards\":" + String(settings.cards) + ",\"chg\":" + String(settings.chargeScreen ? "true" : "false") +
       ",\"tz\":\"" + jsonEscape(settings.tz) + "\"" +
       ",\"name\":\"" + jsonEscape(settings.name) + "\",\"defName\":\"" + defaultName() + "\"" +
       ",\"cols\":\"" + jsonEscape(settings.cols) + "\"" +
       ",\"chart\":\"" + jsonEscape(settings.chart) + "\"" +
       ",\"appw\":" + String(settings.apPass.length() ? "true" : "false") + ",\"ownNet\":" + String(settings.ownNet ? "true" : "false") +
       ",\"gen\":" + String(settings.carGen) + ",\"odoU\":" + String(settings.odoUnits) +
       ",\"tires\":[" + String(settings.tireMap[0]) + "," + String(settings.tireMap[1]) + "," + String(settings.tireMap[2]) + "," + String(settings.tireMap[3]) + "]" +
#if BOARD_WAVESHARE_C6_147
       ",\"rot\":" + String(settings.screenRot) +          // the setup page shows the color LCD choices only if they're here
       ",\"accent\":" + String(settings.accent) +
       ",\"nPct\":" + String(settings.nightPct) + ",\"nFrom\":" + String(settings.nightFrom) + ",\"nTo\":" + String(settings.nightTo) +
#endif
       ",\"mac\":\"" + jsonEscape(settings.dongleMac) + "\",\"mname\":\"" + jsonEscape(settings.dongleName) + "\"}";
  j += "}";
  server.send(200, "application/json", j);
}

// SOH estimate, worked out from the stored capacity (not stored itself).
// Prefers the battery's own figure (saved since firmware 2); else Ah / new-pack Ah.
static double tripSoh(const TripRec& r) {
  if (r.sohLbc100) return r.sohLbc100 / 100.0;
  return settings.newPackAh > 0 ? r.ah100 / settings.newPackAh : 0;
}

static String tripJson(const TripRec& r) {
  char b[640];
  snprintf(b, sizeof b,
           "{\"id\":%u,\"start\":%u,\"dur\":%u,\"m0\":%ld,\"m1\":%ld,\"soc0\":%.2f,\"soc1\":%.2f,"
           "\"whU\":%u,\"whI\":%u,\"g0\":%u,\"g1\":%u,\"tmin\":%d,\"tmax\":%d,\"plo\":%.1f,\"phi\":%.1f,"
           "\"ah\":%.2f,\"hx\":%.2f,\"soh\":%.2f,\"qc\":%d,\"l12\":%d,"
           "\"pk\":%s,\"pr\":%s,\"cd\":%d,\"out\":%s,\"clim\":%d,\"aux\":%d,\"v12\":%s,"
           "\"fw\":%u,\"cov\":%d,\"drv\":%d,\"cl\":%u,\"cn\":%u,\"pv0\":%.1f,\"pv1\":%.1f,\"pvm\":%.1f,\"flags\":%u,\"ck\":%.4f}",
           (unsigned)r.id, (unsigned)r.startEpoch, (unsigned)r.durationS,
           r.odoStartM == ODO_NONE ? -1L : (long)r.odoStartM, r.odoEndM == ODO_NONE ? -1L : (long)r.odoEndM,
           r.socStart / 100.0, r.socEnd / 100.0, (unsigned)r.whUsed, (unsigned)r.whIn,
           r.gidStart, r.gidEnd, r.tMin == 127 ? 0 : r.tMin, r.tMax == -128 ? 0 : r.tMax,
           r.psiLo2 / 2.0, r.psiHi2 / 2.0, r.ah100 / 100.0, r.hx100 / 100.0, tripSoh(r),
           r.qcCount == COUNT_NONE ? -1 : (int)r.qcCount, r.l1l2Count == COUNT_NONE ? -1 : (int)r.l1l2Count,
           r.peakKw10 == PEAK_NONE ? "null" : String(r.peakKw10 / 10.0, 1).c_str(),
           r.peakKw10 == PEAK_NONE ? "null" : String(r.peakRegenKw10 / 10.0, 1).c_str(),
           r.cellSpreadMv == COUNT_NONE ? -1 : (int)r.cellSpreadMv,
           r.outsideC == TEMP_NONE ? "null" : String((int)r.outsideC).c_str(),
           r.climateWh == COUNT_NONE ? -1 : (int)r.climateWh, r.auxWh == COUNT_NONE ? -1 : (int)r.auxWh,
           r.v12Low10mV ? String(r.v12Low10mV / 100.0, 2).c_str() : "null",
           r.fw, r.coveragePct == COVER_NONE ? -1 : (int)r.coveragePct, r.driveS == COUNT_NONE ? -1 : (int)r.driveS,
           r.cellLowMv, r.cellLowNo, r.packVStart10 / 10.0, r.packVEnd10 / 10.0, r.packVMin10 / 10.0, r.flags, r.curK10k / 10000.0);
  return b;
}

// All trips (or only the last ?n=), oldest first.
static void sendTrips() {
  uint32_t count = storageTripCount();
  uint32_t n = server.hasArg("n") ? server.arg("n").toInt() : count;
  uint32_t from = count > n ? count - n : 0;
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  File f = LittleFS.open("/trips.bin", "r");
  String chunk = "[";
  bool first = true;
  if (f && f.seek(from * sizeof(TripRec))) {
    TripRec r;
    while (f.read((uint8_t*)&r, sizeof r) == sizeof r) {
      if (r.magic != TRIP_MAGIC) continue;
      if (!first) chunk += ",";
      first = false;
      chunk += tripJson(r);
      if (chunk.length() > 1400) { server.sendContent(chunk); chunk = ""; }
    }
  }
  if (f) f.close();
  chunk += "]";
  server.sendContent(chunk);
  server.sendContent("");
}

// Drives as CSV, one row per trip (UTC times; the web page also offers local
// times). Charging sessions are left out; the charge counters cover those.
// Blank cell = not read.
static String num(bool ok, double v, int dec) { return ok ? String(v, dec) : String(""); }

static void sendTripsCsv() {
  const bool f = settings.tempF;
  const char* tu = f ? "f" : "c";
  server.sendHeader("Content-Disposition", "attachment; filename=leafdash_trips.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent(String("trip,start_utc,duration_min,drive_min,odometer,distance,units,kwh_used,kwh_in,kwh_net,efficiency,"
                     "climate_kwh,aux_kwh,gids_start,gids_end,peak_kw,peak_regen_kw,pack_v_start,pack_v_end,pack_v_min,") +
                     "outside_temp_" + tu + ",pack_temp_min_" + tu + ",pack_temp_max_" + tu +
                     ",cell_spread_mv,lowest_cell_mv,lowest_cell_no,tire_start_low_psi,tire_start_high_psi,low_12v,"
                     "ah,hx,soh,quick_charges,l1l2_charges,coverage_pct,fw\n");
  File file = LittleFS.open("/trips.bin", "r");
  TripRec r;
  String chunk;
  while (file && file.read((uint8_t*)&r, sizeof r) == sizeof r) {
    if (r.magic != TRIP_MAGIC || (r.flags & TRIP_CHARGE)) continue;
    char t[24]; isoUtc(r.startEpoch, t, sizeof t);
    const bool odo = r.odoEndM != ODO_NONE;
    uint32_t m;
    const bool dist = tripMetres(r, m);
    const double d = metresTo(m);
    const double net = ((double)r.whUsed - (double)r.whIn) / 1000.0;
    const bool temps = r.tMin != 127 && r.tMax != -128;
    const bool peaks = r.peakKw10 != PEAK_NONE;
    auto tc = [f](int c) { return f ? c * 9.0 / 5 + 32 : (double)c; };
    String line = String(r.id) + "," + t + "," + String(r.durationS / 60.0, 1) + "," +
      num(r.driveS != COUNT_NONE, r.driveS / 60.0, 1) + "," +
      num(odo, round(metresTo(r.odoEndM)), 0) + "," + num(dist, d, 1) + "," + distName() + "," +
      String(r.whUsed / 1000.0, 2) + "," + String(r.whIn / 1000.0, 2) + "," + String(net, 2) + "," +
      num(dist && net > 0.05, d / net, 2) + "," +
      num(r.climateWh != COUNT_NONE, r.climateWh / 1000.0, 2) + "," + num(r.auxWh != COUNT_NONE, r.auxWh / 1000.0, 2) + "," +
      num(r.gidStart, r.gidStart, 0) + "," + num(r.gidEnd, r.gidEnd, 0) + "," +
      num(peaks, r.peakKw10 / 10.0, 1) + "," + num(peaks, r.peakRegenKw10 / 10.0, 1) + "," +
      num(r.packVStart10, r.packVStart10 / 10.0, 1) + "," + num(r.packVEnd10, r.packVEnd10 / 10.0, 1) + "," +
      num(r.packVMin10, r.packVMin10 / 10.0, 1) + "," +
      num(r.outsideC != TEMP_NONE, tc(r.outsideC), 0) + "," +
      num(temps, tc(r.tMin), 0) + "," + num(temps, tc(r.tMax), 0) + "," +
      num(r.cellSpreadMv != COUNT_NONE, r.cellSpreadMv, 0) + "," +
      num(r.cellLowMv, r.cellLowMv, 0) + "," + num(r.cellLowNo, r.cellLowNo, 0) + "," +
      num(r.psiLo2, r.psiLo2 / 2.0, 1) + "," + num(r.psiHi2, r.psiHi2 / 2.0, 1) + "," +
      num(r.v12Low10mV, r.v12Low10mV / 100.0, 2) + "," +
      num(r.ah100, r.ah100 / 100.0, 2) + "," + num(r.hx100, r.hx100 / 100.0, 2) + "," + num(r.ah100 || r.sohLbc100, tripSoh(r), 2) + "," +
      num(r.qcCount != COUNT_NONE, r.qcCount, 0) + "," + num(r.l1l2Count != COUNT_NONE, r.l1l2Count, 0) + "," +
      num(r.coveragePct != COVER_NONE, r.coveragePct, 0) + "," + num(r.fw, r.fw, 0) + "\n";
    chunk += line;
    if (chunk.length() > 1400) { server.sendContent(chunk); chunk = ""; }
  }
  if (file) file.close();
  server.sendContent(chunk);
  server.sendContent("");
}

// The page sends the browser's clock. Used only if we have nothing better.
// The SOC curve (soccurve.h): per 1% step, Wh and Ah per % where measured,
// plus the measured capacity and what the battery itself reports.
static void sendSocCurve() {
  lastWebMs = millis();
  String j = "{\"steps\":[";
  for (int i = 0; i < SOC_STEPS; i++) {
    float w, a, seen;
    const bool ok = socCurveStep(i, w, a, seen);
    if (i) j += ",";
    float fw;
    const String fit = socCurveFitted(i, fw) ? String(fw, 1) : String("null");
    j += ok ? "[" + String(w, 1) + "," + String(a, 4) + "," + String(seen, 2) + "," + fit + "]"
            : "[null,null," + String(seen, 2) + "," + fit + "]";
  }
  j += "],\"measured\":" + String(socCurveCoverage()) + ",\"fitted\":" + String(socCurveFittedSteps()) +
       ",\"fitDrives\":" + String(socCurveFitDrives());
  float kwh, ah;
  if (socCurveCapacity(kwh, ah)) j += ",\"kwh\":" + String(kwh, 2) + ",\"ah\":" + String(ah, 2);
  float left;
  if (fresh(leaf.g1, leaf.g1At) && socCurveKwhLeft(leaf.socPct, left)) j += ",\"kwhLeft\":" + String(left, 2) + ",\"soc\":" + String(leaf.socPct, 2);
  // What the battery reports, for comparison: its Ah, and full by GIDs.
  if (leaf.ah > 0) j += ",\"bmsAh\":" + String(leaf.ah, 2);
  if (leaf.gids && leaf.socPct > 5) j += ",\"bmsKwhFull\":" + String(leaf.gids * WH_PER_GID / 1000.0f / (leaf.socPct / 100.0f), 2);
  j += "}";
  server.send(200, "application/json", j);
}

static void handleTime() {
  uint32_t e = server.arg("epoch").toInt();
  if (e && (!clockValid() || (strcmp(clockSource(), "browser") == 0 && labs((long)(e - clockNow())) > 120)))
    clockSet(e, "browser");
  server.send(200, "application/json", String("{\"valid\":") + (clockValid() ? "true" : "false") + "}");
}

static void handleScan() {
  // Our own scan or a join is running: a blocking scan now would disturb it.
  if (staScanning || staTrying) { server.send(200, "application/json", "[]"); return; }
  if (!(WiFi.getMode() & WIFI_STA)) WiFi.mode(netStatus.apOn ? WIFI_AP_STA : WIFI_STA);
  int n = WiFi.scanNetworks();
  String j = "[";
  for (int i = 0; i < n; i++) {
    if (i) j += ",";
    j += "{\"ssid\":\"" + jsonEscape(WiFi.SSID(i)) + "\",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
  }
  j += "]";
  WiFi.scanDelete();
  server.send(200, "application/json", j);
}

// Bluetooth devices from the last scan (empty in setup mode: Bluetooth is off then).
static void handleBle() {
  String j = "[";
  for (int i = 0; i < seenCount; i++) {
    if (i) j += ",";
    j += "{\"name\":\"" + jsonEscape(seenDevices[i].name) + "\",\"addr\":\"" + seenDevices[i].addr +
         "\",\"rssi\":" + String(seenDevices[i].rssi) + ",\"obd\":" + (seenDevices[i].obd ? "true" : "false") + "}";
  }
  j += "]";
  server.send(200, "application/json", j);
}

// Changes may only come from LeafDash's own pages. A browser adds "Origin" to
// every form post; if it names another site (a web page trying to change
// LeafDash's settings in the background), refuse. No Origin = not a browser
// page (e.g. curl): allowed, as before.
static bool fromOwnPage() {
  const String o = server.header("Origin");
  if (!o.length()) return true;
  const String host = server.hostHeader();
  if (o == "http://" + host) return true;
  server.send(403, "text/plain", "changes are only accepted from LeafDash's own pages");
  return false;
}

static void handleSave() {
  if (!fromOwnPage()) return;
  String ssid = server.arg("ssid"); ssid.trim();
  String pass = server.arg("pass");
  if (!(ssid == settings.ssid && pass.length() == 0)) settings.pass = pass;   // blank = keep old password
  settings.ssid = ssid;
  String hs = server.arg("hs"); hs.trim();
  String hpass = server.arg("hpass");
  if (!(hs == settings.hsSsid && hpass.length() == 0)) settings.hsPass = hpass;   // blank = keep old password
  settings.hsSsid = hs;
  float ah = server.arg("ah").toFloat();
  if (ah >= 10 && ah <= 300) settings.newPackAh = ah;
  settings.tempF = server.arg("tempF") == "1";
  if (server.hasArg("distU")) { int v = server.arg("distU").toInt(); if (v >= 0 && v <= 2) settings.distUnits = v; }
  if (server.hasArg("clk")) settings.clock24 = server.arg("clk") == "24";
  if (server.hasArg("datef")) { int v = server.arg("datef").toInt(); if (v >= 0 && v <= 2) settings.dateFmt = v; }
  for (int i = 0; i < SLOT_COUNT; i++) {
    String a = "s" + String(i);
    if (server.hasArg(a)) { int v = server.arg(a).toInt(); if (v >= 0 && v < M_COUNT) settings.slots[i] = v; }
  }
  uint16_t cards = 0;
  for (int i = 0; i < 8; i++) if (server.hasArg("c" + String(i))) cards |= 1 << i;
  settings.cards = cards;
  settings.chargeScreen = server.hasArg("chg");
  settings.ownNet = server.hasArg("ownNet");
  if (server.hasArg("gen")) { int v = server.arg("gen").toInt(); if (v >= 0 && v <= 3) settings.carGen = v; }
  if (server.hasArg("rot")) { int v = server.arg("rot").toInt(); if (v >= 0 && v <= 3) settings.screenRot = v; }
  if (server.hasArg("nPct")) { int v = server.arg("nPct").toInt(); if (v >= 5 && v <= 100) settings.nightPct = v; }
  auto timeArg = [&](const char* name, uint16_t& out) {      // "19:30" -> minutes after midnight
    const String a = server.arg(name);
    const int c = a.indexOf(':');
    if (c < 1) return;
    const int m = a.substring(0, c).toInt() * 60 + a.substring(c + 1).toInt();
    if (m >= 0 && m < 1440) out = m;
  };
  timeArg("nFrom", settings.nightFrom);
  timeArg("nTo", settings.nightTo);
  if (server.hasArg("accent")) { int v = server.arg("accent").toInt(); if (v >= 0 && v < ACCENT_COLORS) settings.accent = v; }
  if (server.hasArg("odoU")) { int v = server.arg("odoU").toInt(); if (v >= 0 && v <= 2) settings.odoUnits = v; }
  if (server.hasArg("t0")) {                       // tire map: must use each sensor once
    uint8_t m[4], seen = 0;
    for (int w = 0; w < 4; w++) { int v = server.arg("t" + String(w)).toInt(); m[w] = (v >= 0 && v < 4) ? v : 0; seen |= 1 << m[w]; }
    if (seen == 0x0F) memcpy(settings.tireMap, m, 4);
  }
  // Device name: printable ASCII, up to 24 characters ("" = default).
  if (server.hasArg("name")) {
    String n = server.arg("name"); n.trim();
    String clean;
    for (size_t i = 0; i < n.length() && clean.length() < 24; i++) if (n[i] >= 32 && n[i] < 127) clean += n[i];
    settings.name = clean;
  }
  // Own-network password: 8-63 characters, blank = keep, "-" = remove.
  if (server.hasArg("appass")) {
    String p = server.arg("appass");
    if (p == "-") settings.apPass = "";
    else if (p.length() >= 8 && p.length() <= 63) settings.apPass = p;
  }
  String tz = server.arg("tz"); tz.trim();
  if (tz.length() && tz.length() < 64) settings.tz = tz;
  String mac = server.arg("mac"); mac.trim(); mac.toLowerCase();
  if (!mac.equalsIgnoreCase(settings.dongleMac)) {
    settings.dongleName = mac.length() ? server.arg("mname") : String("");
    settings.dongleType = 0; settings.dongleSvc = ""; settings.dongleStyle = 0;    // learned again on the first connection
  }
  settings.dongleMac = mac;
  settingsSave();
  String page = FPSTR(SAVED_HTML);                 // show the (possibly new) web address
  page.replace("leafdash.local", netHostName() + ".local");
  server.send(200, "text/html", page);
  restartAtMs = millis() + 1500;
}

// The whole log and the measured battery curve in one file, for another
// LeafDash (or safekeeping). Format: backup.h.
static void sendBackup() {
  lastWebMs = millis();
  BackupHead h = { BACKUP_MAGIC, 1, sizeof(TripRec), backupTripCount(), SOC_CURVE_BYTES };
  server.sendHeader("Content-Disposition", "attachment; filename=leafdash_backup.bin");
  server.setContentLength(sizeof h + h.trips * sizeof(TripRec) + SOC_CURVE_BYTES);
  server.send(200, "application/octet-stream", "");
  server.sendContent((const char*)&h, sizeof h);
  static TripRec chunk[14];                        // about one network packet
  for (uint32_t i = 0; i < h.trips;) {
    const uint32_t got = storageReadRange(i, chunk, std::min<uint32_t>(14, h.trips - i));
    if (!got) { server.client().stop(); return; }  // short file: the browser reports a failed download
    server.sendContent((const char*)chunk, got * sizeof(TripRec));
    i += got;
  }
  static uint8_t curve[SOC_CURVE_BYTES];
  socCurveExport(curve);
  server.sendContent((const char*)curve, sizeof curve);
}

// Import, step 1: the file arrives in pieces and goes to flash.
static File importFile;
static String importErr;
static bool importGot = false;
static size_t importRoom = 0;          // bytes the file may still take
static void importUpload() {
  HTTPUpload& u = server.upload();
  lastWebMs = millis();
  if (u.status == UPLOAD_FILE_START) {
    importGot = false; importErr = "";
    // Keep some room for the running log; the merge checks again for its own copy.
    const size_t freeB = LittleFS.totalBytes() - LittleFS.usedBytes();
    importRoom = freeB > 32768 ? freeB - 32768 : 0;
    if (importFile) importFile.close();
    const String o = server.header("Origin");
    if (o.length() && o != "http://" + server.hostHeader()) importErr = "Changes are only accepted from LeafDash's own pages.";
    else if (tripLive.active) importErr = "LeafDash is recording a trip. Import with the car off: power LeafDash from a USB charger.";
    else { importFile = LittleFS.open(IMPORT_FILE, "w"); if (!importFile) importErr = "LeafDash couldn't store the file."; }
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (importErr.length() || !importFile) return;
    if (u.currentSize > importRoom || importFile.write(u.buf, u.currentSize) != u.currentSize) importErr = "The file doesn't fit in LeafDash's free storage.";
    else importRoom -= u.currentSize;
  } else {
    if (importFile) importFile.close();
    importGot = u.status == UPLOAD_FILE_END;
  }
}

// Step 2, once the whole file is here: merge it and say what happened.
static void handleImport() {
  ImportResult r;
  if (importGot && !importErr.length()) r = importRun();
  else {
    r.error = importErr.length() ? importErr : String("The file didn't arrive completely. Try again.");
    if (LittleFS.exists(IMPORT_FILE)) LittleFS.remove(IMPORT_FILE);
  }
  importGot = false; importErr = "";
  lastWebMs = millis();
  server.send(200, "application/json", String("{\"ok\":") + (r.ok ? "true" : "false") + ",\"leafSpy\":" + (r.leafSpy ? "true" : "false") +
              ",\"error\":\"" + jsonEscape(r.error) + "\",\"found\":" + String(r.found) + ",\"added\":" + String(r.added) +
              ",\"already\":" + String(r.already) + ",\"filled\":" + String(r.filled) + ",\"unreadable\":" + String(r.unreadable) + "}");
}

// Trips page -> Advanced. The typed word is checked here too, so a stray
// request can't erase anything.
static void handleErase() {
  if (!fromOwnPage()) return;
  lastWebMs = millis();
  if (server.arg("confirm") != "ERASE") { server.send(400, "text/plain", "Not confirmed. Nothing was erased."); return; }
  const String err = eraseTripData();
  server.send(err.length() ? 409 : 200, "text/plain", err.length() ? err : String("erased"));
}

// Captive portal: send any unknown request on our own network to the page.
static void handleNotFound() {
  if (netStatus.apOn && server.hostHeader() != WiFi.softAPIP().toString()) {
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + (setupMode ? "/setup" : "/"), true);
    server.send(302, "text/plain", "");
    return;
  }
  server.send(404, "text/plain", "not found");
}

static void addRoutes() {
  if (routesAdded) return;
  routesAdded = true;
  // Trips page. Reachable in setup mode too (the captive-portal pop-up still
  // lands on /setup, via handleNotFound()).
  server.on("/", HTTP_GET, [] { lastWebMs = millis(); server.send_P(200, "text/html", INDEX_HTML); });
  server.on("/setup", HTTP_GET, [] { lastWebMs = millis(); server.send_P(200, "text/html", SETUP_HTML); });
  server.on("/api/status", HTTP_GET, sendStatus);
  server.on("/api/trips", HTTP_GET, sendTrips);
  server.on("/trips.csv", HTTP_GET, sendTripsCsv);
  server.on("/backup.bin", HTTP_GET, sendBackup);
  server.on("/api/import", HTTP_POST, handleImport, importUpload);
  server.on("/api/erase", HTTP_POST, handleErase);
  server.on("/api/time", HTTP_GET, handleTime);
  server.on("/api/soccurve", HTTP_GET, sendSocCurve);
  server.on("/soccurve.csv", HTTP_GET, [] {
    lastWebMs = millis();
    server.sendHeader("Content-Disposition", "attachment; filename=leafdash_soc_curve.csv");
    server.send(200, "text/csv", socCurveCsv());
  });
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/ble", HTTP_GET, handleBle);
  server.on("/api/save", HTTP_POST, handleSave);
  // Trips table layout from the web page: "date,time,dist,..." (letters,
  // digits and commas only). Saved without a restart.
  // Web page layout choices, saved on LeafDash so every phone and computer sees the same.
  // Only short lists of letters, digits and commas are accepted.
  auto saveLayout = [](String& dest) {
    if (!fromOwnPage()) return;
    String v = server.arg("v");
    bool ok = v.length() <= 400;
    for (size_t i = 0; ok && i < v.length(); i++) ok = isalnum((unsigned char)v[i]) || v[i] == ',';
    if (ok) { dest = v; settingsSave(); }
    server.send(ok ? 200 : 400, "text/plain", ok ? "saved" : "bad");
  };
  // What happened this power-on and the one before (Bluetooth, Wi-Fi, car).
  server.on("/events.txt", HTTP_GET, [] {
    lastWebMs = millis();
    static const char* TITLE[EVLOG_KEEP] = { "This power-on", "Previous power-on", "2 power-ons ago", "3 power-ons ago" };
    String out;
    for (int a = 0; a < EVLOG_KEEP; a++) {
      const String l = evlogRead(a);
      if (a && !l.length()) continue;
      out += String(a ? "\n" : "") + TITLE[a] + (a ? "" : " (minutes:seconds since power-on)") + ":\n" + (l.length() ? l : String("(nothing yet)\n"));
    }
    server.send(200, "text/plain; charset=utf-8", out);
  });
  server.on("/api/cols", HTTP_POST, [saveLayout] { saveLayout(settings.cols); });
  server.on("/api/chart", HTTP_POST, [saveLayout] { saveLayout(settings.chart); });
  server.onNotFound(handleNotFound);
}

// =====================================================================
// Radio control
// =====================================================================
static void startServer() {
  addRoutes();
  if (!serverOn) {
    static const char* keep[] = { "Origin" };      // headers the handlers read (Host is always kept)
    server.collectHeaders(keep, 1);
    server.begin(); serverOn = true;
  }
}

static void stopServer() {
  if (serverOn) { server.stop(); serverOn = false; }
}

static void startAp() {
  if (netStatus.apOn) return;
  netStatus.apName = makeApName();
  WiFi.mode(staTrying || netStatus.staOn ? WIFI_AP_STA : WIFI_AP);
  // Setup mode is always open, so a forgotten password can't lock anyone out.
  const bool pw = !setupMode && settings.apPass.length() >= 8;
  WiFi.softAP(netStatus.apName.c_str(), pw ? settings.apPass.c_str() : nullptr);
  delay(100);
  dns.start(53, "*", WiFi.softAPIP());
  netStatus.apOn = true;
  if (!netStatus.staOn) netStatus.ip = WiFi.softAPIP().toString();
  startServer();
  Serial.printf("[wifi] own network '%s' at %s\n", netStatus.apName.c_str(), WiFi.softAPIP().toString().c_str());
}

enum StaTarget : uint8_t { STA_NONE, STA_HOME, STA_HOTSPOT };
static StaTarget staTarget = STA_NONE, lastFailed = STA_NONE;
static StaTarget lastJoined = STA_NONE;        // the network we were last on: tried first when parked

static const uint32_t HOTSPOT_WINDOW_MS = 600000;   // first 10 min after power-on...
static const uint32_t HOTSPOT_CAR_MS = 300000;      // ...and 5 min after the car starts answering
static const uint32_t HOTSPOT_RETRY_MS = 12000;
static const uint32_t HOTSPOT_RETRY_MOVING_MS = 30000;   // while driving: give Bluetooth more of the radio
static const uint32_t HOTSPOT_TIMEOUT_MS = 15000;   // phones can be slow to hand out an address

static bool haveHome() { return settings.ssid.length() > 0; }
static bool haveHotspot() { return settings.hsSsid.length() > 0; }

// Joining is two steps: a quick scan (a couple of seconds, in the background),
// then WiFi.begin() with the network's exact name as seen in the scan. The
// scan lets us
//  - match names loosely: iPhones name their hotspot with a curly apostrophe
//    ("Dad’s iPhone") that's easy to type as a straight one, and case or
//    stray spaces don't matter either;
//  - tell "not seen at all" (off, out of range, or 5 GHz only: the ESP32 is
//    2.4 GHz only) apart from "seen but wouldn't let us in" (password).
static const char* targetName(StaTarget t) { return t == STA_HOME ? "home Wi-Fi" : "hotspot"; }

// The phone hotspot's exact name as it was last joined (curly apostrophe and
// all), kept in flash. With it, LeafDash joins straight away by name, without
// a scan first. That matters for iPhones: their hotspot usually doesn't show
// up in scans unless the phone's Personal Hotspot page is open, but it still
// answers a device that asks for it by name.
static String hsExact;
// Home Wi-Fi's channel and access point as last joined: joining with them
// skips the scan (a couple of seconds) and goes straight to that radio.
static uint8_t homeBssid[6];
static int32_t homeCh = 0;                      // 0 = not known
static void hsExactLoad() {
  Preferences p; p.begin("leafdash", true);
  if (p.getString("hsFor", "") == settings.hsSsid) hsExact = p.getString("hsName", "");   // only for the hotspot set now
  if (p.getString("hFor", "") == settings.ssid && p.getBytes("hBss", homeBssid, 6) == 6) homeCh = p.getInt("hCh", 0);
  p.end();
}
static void homeSave() {
  const uint8_t* b = WiFi.BSSID();
  const int32_t ch = WiFi.channel();
  if (!b || ch <= 0 || (ch == homeCh && !memcmp(b, homeBssid, 6))) return;
  memcpy(homeBssid, b, 6); homeCh = ch;
  Preferences p; p.begin("leafdash", false);
  p.putBytes("hBss", homeBssid, 6); p.putInt("hCh", homeCh); p.putString("hFor", settings.ssid);
  p.end();
}
static void hsExactSave(const String& name) {
  if (name == hsExact) return;
  hsExact = name;
  Preferences p; p.begin("leafdash", false);
  p.putString("hsName", name); p.putString("hsFor", settings.hsSsid);
  p.end();
}

static String normName(const String& in) {
  String s = in;
  s.replace("\xE2\x80\x99", "'");                  // ’ (UTF-8) -> '
  s.replace("\xE2\x80\x98", "'");                  // ‘ -> '
  s.trim();
  s.toLowerCase();
  return s;
}

static void startSta(StaTarget t) {
  Serial.printf("[wifi] trying %s (%s)\n", targetName(t),
                t == STA_HOME && homeCh > 0 && staFails == 0 && notSeen[STA_HOME] == 0 ? "straight to the saved access point" :
                t == STA_HOTSPOT && hsExact.length() && staFails % 3 != 2 ? "by name" : "scan first");
  WiFi.mode(netStatus.apOn ? WIFI_AP_STA : WIFI_STA);
  WiFi.setHostname(netHostName().c_str());          // name shown in the router's device list
  staTarget = t;
  staStartMs = lastStaAttempt = millis();
  staTrying = true;
  if (t == STA_HOME && homeCh > 0 && staFails == 0 && notSeen[STA_HOME] == 0) {
    // Joined before, and nothing has failed since: straight to the same access
    // point and channel, no scan. Any failure goes back to scanning first,
    // which also tells quickly when we're away from home.
    staScanning = false; staBlind = false;
    WiFi.begin(settings.ssid.c_str(), settings.pass.c_str(), homeCh, homeBssid);
    return;
  }
  if (t == STA_HOTSPOT && hsExact.length() && staFails % 3 != 2) {
    // Joined this hotspot before: ask for it by name right away (no scan).
    // Every third try after failures scans instead, in case the phone was
    // renamed.
    staScanning = false; staBlind = false;
    WiFi.begin(hsExact.c_str(), settings.hsPass.c_str());
    return;
  }
  WiFi.scanDelete();
  WiFi.scanNetworks(true);                          // async
  staScanning = true;
}

static void staOff();

// This attempt is over without a connection.
static void attemptFailed(uint32_t now, int status) {
  const String who = staTarget == STA_HOME ? "home Wi-Fi" : "hotspot";
  // Status 6 (disconnected) after the timeout: it never got an answer, which
  // was weak signal (home Wi-Fi from the driveway), not a wrong password.
  const bool noAnswer = !staBlind && status == WL_DISCONNECTED;
  netStatus.result = staBlind ? who + " not found" : noAnswer ? who + ": no answer" : who + ": password?";
  evlog("Wi-Fi: couldn't join %s (%s, status %d)", targetName(staTarget),
        staBlind ? "not seen; 2.4 GHz only" : noAnswer ? "no answer; weak signal?" : "seen; check the password", status);
  if (staFails < 255) staFails++;
  lastFailed = staTarget;
  staOff();
  lastStaAttempt = now;
}

// Scan finished: find the network and join it.
static void scanDone(int n, uint32_t now) {
  staScanning = false;
  const String& want = staTarget == STA_HOME ? settings.ssid : settings.hsSsid;
  const String& pass = staTarget == STA_HOME ? settings.pass : settings.hsPass;
  const String key = normName(want);
  String found, seen;
  int rssi = 0;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (seen.length() < 160) seen += (seen.length() ? ", " : "") + s;
    if (found.length() == 0 && normName(s) == key) { found = s; rssi = WiFi.RSSI(i); }
  }
  WiFi.scanDelete();
  if (staTarget == STA_HOME) homeAway = !found.length();
  if (!found.length()) {
    // Not in the scan: off, out of range, 5 GHz only, or a hidden network
    // (those never show up). Give up right away, so the radio is free for
    // Bluetooth; every 4th time, try the saved name anyway for the hidden case.
    staBlind = true;
    Serial.printf("[wifi] %s '%s' not seen (networks seen: %s)\n",
                  targetName(staTarget), want.c_str(), n > 0 ? seen.c_str() : "none");
    if (notSeen[staTarget] < 255) notSeen[staTarget]++;
    // A phone hotspot often hides from scans but answers when asked by name:
    // always try it. Home Wi-Fi not seen means we're away: only every 4th time
    // (in case it's a hidden network).
    if (staTarget == STA_HOME && notSeen[staTarget] % 4 != 0) { attemptFailed(now, -1); return; }
    Serial.println("[wifi] asking for it by name");
    WiFi.begin(want.c_str(), pass.c_str());
    staStartMs = now;
    return;
  }
  notSeen[staTarget] = 0;
  staBlind = false;
  if (found != want) Serial.printf("[wifi] using '%s' for '%s'\n", found.c_str(), want.c_str());
  Serial.printf("[wifi] joining %s '%s' (signal %d)\n", targetName(staTarget), found.c_str(), rssi);
  WiFi.begin(found.c_str(), pass.c_str());
  staStartMs = now;
}

static void onStaConnected() {
  staTrying = false;
  joinedAt = millis();
  if (staTarget == STA_HOTSPOT) { const String n = WiFi.SSID(); if (n.length()) hsExactSave(n); }
  if (staTarget == STA_HOME) homeSave();
  netStatus.staOn = true;
  netStatus.onHotspot = staTarget == STA_HOTSPOT;
  netStatus.ip = WiFi.localIP().toString();
  lastFailed = STA_NONE;
  staFails = 0;
  lastJoined = staTarget;
  evlog("Wi-Fi: joined %s, %s", netStatus.onHotspot ? "hotspot" : "home Wi-Fi", netStatus.ip.c_str());
  netStatus.result = clockValid() ? "" : "joined, getting time";
  configTime(0, 0, "pool.ntp.org", "time.nist.gov", "time.google.com");   // UTC; clockValid() adopts it
  // configTime() also sets the board's time zone to UTC (Arduino core:
  // esp32-hal-time.c setTimeZone), which made the screen show UTC after
  // every Wi-Fi join. Put the user's time zone back.
  settingsApplyTimezone();
  if (!mdnsOn && MDNS.begin(netHostName().c_str())) { MDNS.addService("http", "tcp", 80); mdnsOn = true; }
  startServer();
  Serial.printf("[wifi] connected to %s, http://%s.local or http://%s\n",
                netStatus.onHotspot ? "hotspot" : "home Wi-Fi", netHostName().c_str(), netStatus.ip.c_str());
}

// ---- Getting the time quickly once joined ----
// The ESP32's built-in time client (configTime) waits a few seconds before
// its first request and about 15 s before retrying a lost one, so on a phone
// hotspot (with Bluetooth sharing the radio) the time sometimes took 30-40 s.
// This asks three time servers directly, by address (no name lookup to wait
// on), every 1.5 s until one answers. If none has after 6 s (some networks
// block time requests), it reads the date from a web server's reply instead.
// configTime() still runs too, as a backup and to keep the clock in step.
static WiFiUDP ntpUdp;
static bool ntpOpen = false, httpTried = false;
static uint32_t ntpStart = 0, ntpLastSend = 0;
static const uint8_t NTP_IPS[3][4] = { { 216, 239, 35, 0 },     // time.google.com
                                       { 162, 159, 200, 1 },    // time.cloudflare.com
                                       { 129, 6, 15, 28 } };    // time-a-g.nist.gov
static const uint32_t NTP_1900_TO_1970 = 2208988800UL;

// Days since 1970-01-01 for a calendar date (Howard Hinnant's algorithm).
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return (int64_t)era * 146097 + (int64_t)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}

static void timeSetFast(uint32_t epoch, const char* how) {
  clockSet(epoch, how);
  evlog("time: %u s after joining Wi-Fi", (unsigned)((millis() - joinedAt) / 1000));
}

// "Date: Tue, 08 Dec 2026 17:15:02 GMT" from a web server (Cloudflare's
// 1.1.1.1, by address). One try per join; waits up to 3 s.
static bool timeFromWeb() {
  WiFiClient c;
  c.setTimeout(3);
  if (!c.connect(IPAddress(1, 1, 1, 1), 80, 3000)) return false;
  c.print("HEAD / HTTP/1.1\r\nHost: 1.1.1.1\r\nConnection: close\r\n\r\n");
  const uint32_t t0 = millis();
  bool ok = false;
  while (millis() - t0 < 3000 && (c.connected() || c.available())) {
    if (!c.available()) { delay(5); continue; }
    String line = c.readStringUntil('\n');
    if (!line.startsWith("Date:") && !line.startsWith("date:")) { if (line.length() <= 2) break; continue; }
    int d, y, H, M, S; char mon[4] = "";
    if (sscanf(line.c_str() + 5, " %*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &H, &M, &S) == 6) {
      static const char* MONTHS = "JanFebMarAprMayJunJulAugSepOctNovDec";
      const char* p = strstr(MONTHS, mon);
      if (p && strlen(mon) == 3) {
        const int64_t e = daysFromCivil(y, (unsigned)((p - MONTHS) / 3 + 1), (unsigned)d) * 86400 + H * 3600 + M * 60 + S;
        if (e > 1704067200LL && e < 4102444800LL) { timeSetFast((uint32_t)e, "web date"); ok = true; }
      }
    }
    break;
  }
  c.stop();
  return ok;
}

static void fastTimeService(uint32_t now) {
  if (!netStatus.staOn || clockValid()) {
    if (ntpOpen) { ntpUdp.stop(); ntpOpen = false; }
    return;
  }
  if (!ntpOpen) {
    if (!ntpUdp.begin(4123)) return;
    ntpOpen = true; ntpStart = now; ntpLastSend = 0; httpTried = false;
  }
  // Answer in?
  uint8_t b[48];
  while (ntpUdp.parsePacket() >= 48) {
    if (ntpUdp.read(b, 48) != 48) break;
    const uint8_t mode = b[0] & 7, stratum = b[1];
    const uint32_t secs = ((uint32_t)b[40] << 24) | ((uint32_t)b[41] << 16) | ((uint32_t)b[42] << 8) | b[43];
    if (mode == 4 && stratum >= 1 && stratum <= 15 && secs > NTP_1900_TO_1970 + 1704067200UL) {
      timeSetFast(secs - NTP_1900_TO_1970, "NTP");
      ntpUdp.stop(); ntpOpen = false;
      return;
    }
  }
  // Ask again every 1.5 s, all three at once.
  if (!ntpLastSend || now - ntpLastSend >= 1500) {
    memset(b, 0, sizeof b);
    b[0] = 0x23;                                    // version 4, client
    for (const auto& ip : NTP_IPS) {
      ntpUdp.beginPacket(IPAddress(ip[0], ip[1], ip[2], ip[3]), 123);
      ntpUdp.write(b, sizeof b);
      ntpUdp.endPacket();
    }
    ntpLastSend = now;
  }
  // No answer after 6 s: the date from a web server, once.
  if (!httpTried && now - ntpStart > 6000) { httpTried = true; timeFromWeb(); }
}

// Drop the station connection only (our own network, if up, stays up).
static void staOff() {
  if (mdnsOn) { MDNS.end(); mdnsOn = false; }
  if (!netStatus.apOn) stopServer();
  WiFi.disconnect(true);
  if (!netStatus.apOn) WiFi.mode(WIFI_OFF);
  netStatus.staOn = netStatus.onHotspot = false;
  staTrying = staScanning = false;
  netStatus.ip = netStatus.apOn ? WiFi.softAPIP().toString() : String("");
}

// Connection attempt in progress / connection dropped.
static void serviceSta(uint32_t now) {
  // Read the clock here, not the caller's: when an attempt was just started
  // in the same pass, the caller's time is a few ms before staStartMs, and
  // "now - staStartMs" wrapped around to a huge number, so every attempt was
  // judged timed out the instant it began (the by-name hotspot join and the
  // saved-access-point home join failed every time; the scan step was cut
  // short to "scan failed, joining directly").
  now = millis();
  if (staScanning) {
    const int n = WiFi.scanComplete();
    if (n >= 0) scanDone(n, now);
    else if (n == WIFI_SCAN_FAILED || now - staStartMs > 8000) {
      // Scan didn't work: join by the saved name directly.
      Serial.println("[wifi] scan failed, joining directly");
      WiFi.scanDelete();
      staScanning = false; staBlind = true;
      const String& want = staTarget == STA_HOME ? settings.ssid : settings.hsSsid;
      WiFi.begin(want.c_str(), (staTarget == STA_HOME ? settings.pass : settings.hsPass).c_str());
      staStartMs = now;
    }
    return;
  }
  if (staTrying) {
    uint32_t timeout = staTarget == STA_HOTSPOT ? HOTSPOT_TIMEOUT_MS : STA_TIMEOUT_MS;
    const wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) onStaConnected();
    // Nobody answered to the name after a few rounds of asking: not there
    // (off, or out of range). Give up early so the radio is free for
    // Bluetooth, instead of waiting out the whole timeout.
    else if (st == WL_NO_SSID_AVAIL && now - staStartMs > 7000) { staBlind = true; attemptFailed(now, (int)st); }
    else if (now - staStartMs > timeout || st == WL_CONNECT_FAILED) {
      // Seen in the scan but not joined: almost always the password.
      // Not seen and not joined: off, out of range or 5 GHz.
      attemptFailed(now, (int)st);
    }
  } else if (netStatus.staOn && WiFi.status() != WL_CONNECTED) {
    const uint8_t r = lastDropReason;
    // Common reasons: 200 = stopped hearing the network (signal, or the radio
    // too busy with Bluetooth), 8 = the network ended it, 201 = network gone.
    evlog("Wi-Fi: connection lost (reason %u%s)", r, r == 200 ? ", stopped hearing it" : r == 8 ? ", network ended it" :
          r == 201 ? ", network gone" : r == 2 || r == 15 ? ", login timed out" : "");
    staOff();
    lastStaAttempt = now;
    quickRetry = true;
  } else if (netStatus.staOn && !clockValid() && netStatus.result.length() && now - staStartMs > 30000) {
    if (netStatus.result != "joined, no internet time") evlog("Wi-Fi: joined, but no time from the internet");
    netStatus.result = "joined, no internet time";   // connected, but NTP never answered
  }
  fastTimeService(now);
}

static void allOff() {
  if (mdnsOn) { MDNS.end(); mdnsOn = false; }
  stopServer();
  if (netStatus.apOn) { dns.stop(); WiFi.softAPdisconnect(true); }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  netStatus.apOn = netStatus.staOn = netStatus.onHotspot = false;
  staTrying = staScanning = false;
  WiFi.scanDelete();
  netStatus.ip = "";
}

// =====================================================================
// Public
// =====================================================================
bool netSetupMode() { return setupMode; }
bool netJoining() { return staTrying; }
void netCarOn() { hotspotUntil = millis() + HOTSPOT_CAR_MS; carOnAt = millis(); if (!carOnAt) carOnAt = 1; carTries = 0; }

// Starts held: netService() runs once before loop() first sets this, and a
// join started then fought the first dongle connection (and timed out).
static bool btHold = true;

// Time for the next Wi-Fi attempt? Before the first attempt of this
// power-on, at once: measured from power-on (lastStaAttempt 0), the hotspot
// was first tried only 30 s in (0:31 in the logs), and parked 20 s in.
static bool staDue(uint32_t now, uint32_t every) { return lastStaAttempt == 0 || now - lastStaAttempt > every; }
void netHoldForBluetooth(bool hold) { btHold = hold; }

void netRetry() {
  if (setupMode || netStatus.staOn) return;
  const uint32_t now = millis();
  hotspotUntil = now + HOTSPOT_CAR_MS;          // look for the phone hotspot again for 5 min (even while driving, until the clock is set)
  staFails = 0;
  notSeen[STA_HOME] = notSeen[STA_HOTSPOT] = 0;
  lastFailed = STA_NONE;
  if (!staTrying) lastStaAttempt = now - STA_RETRY_MS - 1;   // try on the next pass
  netStatus.result = "";
  evlog("Wi-Fi: retry asked for on the device");
}

String netShortText() {
  if (netStatus.staOn) return (netStatus.onHotspot ? String("hotspot ") : String("")) + netStatus.ip;
  if (netStatus.apOn) return netStatus.apName;
  if (staTrying) return "joining...";
  if (netStatus.result.length()) return netStatus.result;
  return "off";
}

void netBegin(bool forceSetup) {
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) { lastDropReason = info.wifi_sta_disconnected.reason; },
               ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  netStatus.apName = makeApName();
  hsExactLoad();
  setupMode = forceSetup;
  if (setupMode) {
    Serial.println("[wifi] setup mode");
    startAp();
    WiFi.setSleep(false);          // Bluetooth is off in setup mode: full-speed Wi-Fi
    return;
  }
  // Nothing else here: Bluetooth starts first, and Wi-Fi joins once the
  // dongle is connected (netService(), see netHoldForBluetooth()). Joining
  // home Wi-Fi here used to hold up the dongle by up to 19 s when the car was
  // in range of home. Trips started before the clock is set get their date
  // filled in once it is.
}

void netService(bool carActive) {
  if (restartAtMs && (int32_t)(millis() - restartAtMs) > 0) {
    // Settings saved on the web page: restart to use them. Close the trip
    // first, or everything since its last save would be lost.
    if (tripLive.active) tripEnd("settings saved");
    ESP.restart();
  }

  if (setupMode) {
    dns.processNextRequest();
    server.handleClient();
    return;
  }

  const uint32_t now = millis();
  if (clockValid() && netStatus.result.startsWith("joined")) netStatus.result = "";
  // Hotspot window: early in each power-on, until the clock is set, keep
  // trying the phone hotspot (iPhone Shortcut turns it on when the phone
  // connects to the car's Bluetooth). Allowed even while driving: it's brief.
  const bool hotspotWindow = haveHotspot() && !clockValid() &&
                             (now < HOTSPOT_WINDOW_MS || (int32_t)(hotspotUntil - now) > 0);

  if (carActive) {
    if (hotspotWindow) {
      if (netStatus.apOn || ((staTrying || netStatus.staOn) && staTarget != STA_HOTSPOT)) allOff();
      // Every 30 s, but 3 s after home Wi-Fi failed (pulling away from
      // home or work): on one drive the hotspot was only tried 30 s after
      // home failed, so the clock was set 53 s after power-on.
      // Also 3 s apart in the first minute after the car came on: the phone
      // turns its hotspot on 10-15 s after the car starts.
      const bool quick = lastFailed != STA_HOTSPOT || (carOnAt && now - carOnAt < CAR_HOTSPOT_QUICK_MS);
      const uint32_t every = quick ? 3000UL : HOTSPOT_RETRY_MOVING_MS;
      if (!btHold && !netStatus.staOn && !staTrying && staDue(now, every)) startSta(STA_HOTSPOT);
      serviceSta(now);
      if (serverOn) server.handleClient();
      return;
    }
    if (netStatus.apOn || netStatus.staOn || staTrying) { allOff(); evlog("Wi-Fi: off while driving"); }
    return;
  }

  // Parked (or not driving yet).
  // Our own network: only if the user turned it on (setup page). The setup network
  // (MENU -> Setup network) is the other, explicit, way to get it.
  if (settings.ownNet) startAp();
  if (haveHome() || haveHotspot()) {
    // One network just failed and the other one is set up: try the other one
    // in 3 s instead of waiting the usual 20 s (weak home Wi-Fi in the
    // driveway: straight on to the phone hotspot). Failures alternate
    // between the two, so after both have failed, the usual wait applies.
    const bool tryOther = haveHome() && haveHotspot() && lastFailed != STA_NONE && staFails % 2 == 1;
    // Car on, clock not set: the hotspot first (see carOnAt), home Wi-Fi
    // every 3rd try; 3 s apart in the first minute.
    const bool carHotspot = hotspotWindow && carOnAt && haveHotspot();
    const bool carQuick = carHotspot && now - carOnAt < CAR_HOTSPOT_QUICK_MS;
    const uint32_t retry = quickRetry || tryOther || carQuick ? 3000UL : hotspotWindow ? HOTSPOT_RETRY_MS : staFails < 4 ? 20000UL : STA_RETRY_MS;
    if (!btHold && !netStatus.staOn && !staTrying && staDue(now, retry)) {
      // Home first; the hotspot if there's no home Wi-Fi or home just failed.
      // Away from home while looking for the hotspot: mostly the hotspot,
      // home only every 4th try.
      static uint8_t tries = 0;
      tries++;
      StaTarget t = (haveHome() && !(lastFailed == STA_HOME && haveHotspot())) ? STA_HOME : STA_HOTSPOT;
      if (lastJoined != STA_NONE && lastFailed != lastJoined) t = lastJoined;   // back on the one we were using (e.g. after a drive)
      if (hotspotWindow && homeAway && tries % 4 != 0) t = STA_HOTSPOT;
      if (carHotspot) t = (haveHome() && ++carTries % 3 == 0) ? STA_HOME : STA_HOTSPOT;
      if (quickRetry) { t = staTarget; quickRetry = false; }    // the network we just lost
      startSta(t);
    }
    serviceSta(now);
  }

  if (netStatus.apOn) dns.processNextRequest();
  if (serverOn) server.handleClient();
}
