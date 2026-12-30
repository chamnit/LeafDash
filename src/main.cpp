// LeafDash - Nissan Leaf (2011-2017, ZE0/AZE0) battery display.
//
// ESP32 connects to a BLE ELM327 OBD dongle, polls the battery controller
// (LBC, CAN ID 0x79B -> reply 0x7BB) the same way Leaf Spy does, and shows
// the results on a 128x64 I2C OLED (ui_oled.cpp) or the CrowPanel 2.13"
// e-paper (ui_epd.cpp).
//
// Decoding sources (cross-checked):
//   - OVMS3 vehicle_nissanleaf.cpp  (PollReply_Battery / BMS_Volt / BMS_Temp)
//   - Battery-Emulator NISSAN-LEAF-BATTERY.cpp (group 0x01 / 0x02 / 0x04)
//   - dalathegreat/leaf_can_bus_messages canmsgs.xlsx, sheet "79b-7bb"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <algorithm>
#include "shared.h"
#include "settings.h"
#include "clock.h"
#include "storage.h"
#include "trip.h"
#include "net.h"
#include "evlog.h"
#include "soccurve.h"
#include <WiFi.h>
#include <LittleFS.h>
#include <esp_system.h>

static void background();


// Decoded data and link state (types in shared.h)
LeafData leaf;

// =====================================================================
// Link state
// =====================================================================
LinkState linkState = LINK_SCAN;
uint8_t failsInRow = 0;     // LBC requests with no usable reply
uint32_t lastReplyAt = 0;
String dongleName = "-";
String dongleAddr = "-";
String lastError = "";
SeenDevice seenDevices[MAX_SEEN];
uint8_t seenCount = 0;
uint32_t scanCount = 0;
bool pickerActive = false;
static bool dongleChanged = false;

static NimBLEClient* client = nullptr;
static NimBLERemoteCharacteristic* chrTx = nullptr;   // we write commands here
static NimBLERemoteCharacteristic* chrRx = nullptr;   // dongle notifies replies here
static NimBLEAddress targetAddr;

// RX buffer filled from the BLE notify callback (NimBLE host task).
static const size_t RX_BUF_SIZE = 4096;
static char rxBuf[RX_BUF_SIZE];
static char rxSnap[RX_BUF_SIZE];
static volatile size_t rxLen = 0;
static portMUX_TYPE rxMux = portMUX_INITIALIZER_UNLOCKED;


// =====================================================================
// BLE
// =====================================================================
static volatile bool rxHeard = false;      // the dongle sent something since elmInit() started
static bool txWithRsp = false;             // send with a confirmation, even if the dongle also takes it without

static void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  portENTER_CRITICAL(&rxMux);
  size_t n = rxLen;
  for (size_t i = 0; i < len && n < RX_BUF_SIZE - 1; i++) rxBuf[n++] = (char)data[i];
  rxLen = n;
  if (len) rxHeard = true;
  portEXIT_CRITICAL(&rxMux);
}

static bool nameMatches(const String& upperName) {
  static const char* hints[] = DONGLE_NAME_HINTS;
  for (const char* h : hints)
    if (upperName.indexOf(h) >= 0) return true;
  return false;
}

// Scan a few seconds. Pick, in order: the remembered address, name match
// (best RSSI), then a device advertising a known ELM327 UART service.
// Also keeps a list of what was seen for the dongle picker.
static bool scanForDongle() {
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setActiveScan(true);
  // Wi-Fi and Bluetooth share one radio. Listen 30 ms out of every 100 ms
  // (instead of all the time), so a web page still loads while scanning.
  // With Wi-Fi off, listen all the time: finds the dongle fastest.
  scan->setInterval(100);
  scan->setWindow(WiFi.getMode() == WIFI_OFF ? 100 : 30);
  Serial.println("[scan] scanning...");
  // Scan in the background (3 s) and keep the buttons and screen alive meanwhile.
  if (!scan->start(3000, false, true)) { lastError = "Bluetooth scan didn't start"; delay(100); return false; }
  const uint32_t t0 = millis();
  while (scan->isScanning() && millis() - t0 < 4000) { background(); delay(5); }
  if (scan->isScanning()) scan->stop();
  NimBLEScanResults res = scan->getResults();
  scanCount++;

  // What we saw this scan (named devices only: unnamed ones aren't pickable).
  SeenDevice found[MAX_SEEN];
  int nFound = 0;
  for (int i = 0; i < res.getCount() && nFound < MAX_SEEN; i++) {
    const NimBLEAdvertisedDevice* d = res.getDevice(i);
    String name = d->getName().c_str();
    if (name.length() == 0) continue;
    String up = name; up.toUpperCase();
    bool obd = nameMatches(up) || d->isAdvertisingService(NimBLEUUID((uint16_t)0xFFF0)) ||
               d->isAdvertisingService(NimBLEUUID((uint16_t)0xFFE0)) ||
               d->isAdvertisingService(NimBLEUUID((uint16_t)0x18F0));
    found[nFound++] = { name, String(d->getAddress().toString().c_str()), d->getRSSI(), obd };
  }

  if (pickerActive) {
    // Picker open: keep the list order steady so the cursor doesn't jump.
    // Update signal strengths, add newcomers at the end.
    for (int i = 0; i < nFound; i++) {
      int k = 0;
      while (k < seenCount && !seenDevices[k].addr.equalsIgnoreCase(found[i].addr)) k++;
      if (k < seenCount) seenDevices[k].rssi = found[i].rssi;
      else if (seenCount < MAX_SEEN) seenDevices[seenCount++] = found[i];
    }
    scan->clearResults();
    return false;                                              // just listing
  }

  seenCount = nFound;
  for (int i = 0; i < nFound; i++) seenDevices[i] = found[i];
  // Insertion sort (at most MAX_SEEN items): likely OBD dongles first, then strongest signal.
  for (int i = 1; i < seenCount; i++) {
    SeenDevice d = seenDevices[i];
    int k = i - 1;
    while (k >= 0 && (d.obd != seenDevices[k].obd ? d.obd : d.rssi > seenDevices[k].rssi)) {
      seenDevices[k + 1] = seenDevices[k];
      k--;
    }
    seenDevices[k + 1] = d;
  }

  int bestName = -1, bestSvc = -1, rssiName = -999, rssiSvc = -999;
  for (int i = 0; i < res.getCount(); i++) {
    const NimBLEAdvertisedDevice* d = res.getDevice(i);
    String name = d->getName().c_str();
    String addr = d->getAddress().toString().c_str();
    String up = name; up.toUpperCase();
    int rssi = d->getRSSI();
    Serial.printf("[scan]  %s  rssi=%d  name='%s'\n", addr.c_str(), rssi, name.c_str());

    if (settings.dongleMac.length() > 0) {
      if (addr.equalsIgnoreCase(settings.dongleMac)) { bestName = i; break; }
      continue;
    }
    if (nameMatches(up) && rssi > rssiName) { bestName = i; rssiName = rssi; }
    bool svc = d->isAdvertisingService(NimBLEUUID((uint16_t)0xFFF0)) ||
               d->isAdvertisingService(NimBLEUUID((uint16_t)0xFFE0)) ||
               d->isAdvertisingService(NimBLEUUID((uint16_t)0x18F0));
    if (svc && rssi > rssiSvc) { bestSvc = i; rssiSvc = rssi; }
  }

  int pick = (bestName >= 0) ? bestName : bestSvc;
  if (pick < 0) {
    lastError = settings.dongleMac.length() ? "saved dongle not found" : "no dongle found";
    scan->clearResults();
    return false;
  }

  const NimBLEAdvertisedDevice* d = res.getDevice(pick);
  targetAddr = d->getAddress();
  dongleName = d->getName().c_str();
  if (dongleName.length() == 0) dongleName = "(no name)";
  dongleAddr = targetAddr.toString().c_str();
  Serial.printf("[scan] picked %s '%s'\n", dongleAddr.c_str(), dongleName.c_str());
  scan->clearResults();
  return true;
}

static bool isUartService(const NimBLEUUID& u) {
  return u == NimBLEUUID((uint16_t)0xFFF0) || u == NimBLEUUID((uint16_t)0xFFE0) ||
         u == NimBLEUUID((uint16_t)0x18F0);
}

static bool isStdService(const NimBLEUUID& u) {
  return u == NimBLEUUID((uint16_t)0x1800) || u == NimBLEUUID((uint16_t)0x1801) ||
         u == NimBLEUUID((uint16_t)0x180A) || u == NimBLEUUID((uint16_t)0x180F);
}

// Find a service with one notify characteristic and one write characteristic.
// Known UART-style services (FFF0, FFE0, 18F0) are tried first, then any other.
// The dongle's service, if we learned it on an earlier connection: one
// targeted lookup instead of discovering every service and characteristic.
static bool tryService(NimBLERemoteService* s) {
  if (!s) return false;
  NimBLERemoteCharacteristic *n = nullptr, *w = nullptr;
  for (NimBLERemoteCharacteristic* c : s->getCharacteristics(true)) {
    if (!n && (c->canNotify() || c->canIndicate())) n = c;
    if (!w && (c->canWrite() || c->canWriteNoResponse())) w = c;
  }
  if (!n || !w) return false;
  chrRx = n; chrTx = w;
  return true;
}
static String usedSvc;                                   // the service this connection uses (to remember it)

static bool findUartChars() {
  chrTx = chrRx = nullptr;
  txWithRsp = false;
  if (settings.dongleSvc.length() && settings.dongleMac.equalsIgnoreCase(dongleAddr) &&
      tryService(client->getService(NimBLEUUID(std::string(settings.dongleSvc.c_str()))))) {
    usedSvc = settings.dongleSvc;
    return chrRx->subscribe(chrRx->canNotify(), onNotify);
  }
  const std::vector<NimBLERemoteService*>& svcs = client->getServices(true);
  for (int pass = 0; pass < 2 && !chrTx; pass++) {
    for (NimBLERemoteService* s : svcs) {
      NimBLEUUID u = s->getUUID();
      if (isStdService(u)) continue;
      if (pass == 0 && !isUartService(u)) continue;
      NimBLERemoteCharacteristic *n = nullptr, *w = nullptr;
      for (NimBLERemoteCharacteristic* c : s->getCharacteristics(true)) {
        if (!n && (c->canNotify() || c->canIndicate())) n = c;
        if (!w && (c->canWrite() || c->canWriteNoResponse())) w = c;
      }
      if (n && w) {
        chrRx = n; chrTx = w;
        usedSvc = u.toString().c_str();
        Serial.printf("[ble] service %s  rx %s  tx %s\n", u.toString().c_str(),
                      n->getUUID().toString().c_str(), w->getUUID().toString().c_str());
        break;
      }
    }
  }
  if (!chrTx) return false;
  return chrRx->subscribe(chrRx->canNotify(), onNotify);
}

static void dropConnection() {
  if (client) {
    if (client->isConnected()) client->disconnect();
    NimBLEDevice::deleteClient(client);
    client = nullptr;
  }
  chrTx = chrRx = nullptr;
}

// How to open the connection. 0 is the normal way. A dongle that connects but
// stays silent gets the next one on the following try, in case it's one of our
// requests right after connecting that it can't take: 1 = don't ask for bigger
// messages, 2 = don't ask for a faster connection, 3 = neither, and wait a
// second before the first command. The one that works is remembered.
static uint8_t linkStyle = 0;
static const char* const LINK_STYLES[4] = { "normal", "small messages", "slower connection", "small, slow, 1 s wait" };

static bool connectDongle(uint32_t timeoutMs) {
  dropConnection();
  client = NimBLEDevice::createClient();
  client->setConnectTimeout(timeoutMs);
  // Ask for a short connection interval (15-30 ms, from the usual 30-50):
  // every command to the dongle is a write and a reply, so this roughly
  // halves the wait on each. Timeout 4 s.
  if (linkStyle < 2) client->setConnectionParams(12, 24, 0, 400);
  // Connect in the background and keep the screen, buttons and web server
  // running while waiting: a plain connect() froze them for the whole
  // timeout (5 s per try, twice at power-on when the dongle is asleep).
  if (!client->connect(targetAddr, true, true, linkStyle == 0 || linkStyle == 2)) { lastError = "connect failed"; return false; }
  const uint32_t t0 = millis();
  while (!client->isConnected() && millis() - t0 < timeoutMs + 500) { background(); delay(5); }
  if (!client->isConnected()) { client->cancelConnect(); lastError = "connect failed"; return false; }
  if (!findUartChars()) { lastError = "no UART service"; return false; }
  if (linkStyle == 3) { const uint32_t t1 = millis(); while (millis() - t1 < 1000) { background(); delay(5); } }
  return true;
}

// =====================================================================
// ELM327
// =====================================================================

// Raw write to the dongle, in 20-byte BLE chunks.
static bool elmWrite(const String& text) {
  if (!client || !client->isConnected() || !chrTx) return false;
  const uint8_t* p = (const uint8_t*)text.c_str();
  const size_t n = text.length();
  const bool withRsp = txWithRsp || !chrTx->canWriteNoResponse();
  for (size_t off = 0; off < n; off += 20) {
    size_t chunk = std::min((size_t)20, n - off);
    if (!chrTx->writeValue(p + off, chunk, withRsp)) return false;
  }
  return true;
}

// Send one command and wait for the '>' prompt. Reply is returned without '>'.
static bool elmCommand(const char* cmd, String& reply, uint32_t timeoutMs) {
  reply = "";
  if (!client || !client->isConnected() || !chrTx) return false;

  portENTER_CRITICAL(&rxMux); rxLen = 0; portEXIT_CRITICAL(&rxMux);
  if (!elmWrite(String(cmd) + "\r")) return false;

  bool gotPrompt = false;
  size_t len = 0;
  const uint32_t t0 = millis();
  for (;;) {
    // Looked at before the time: background() can take longer than the whole
    // wait (sending a long trip log to the web page), and the reply came in
    // meanwhile. It counts, so check once more after the time is up.
    const bool timeUp = millis() - t0 >= timeoutMs;
    portENTER_CRITICAL(&rxMux);
    len = rxLen;
    gotPrompt = memchr(rxBuf, '>', len) != nullptr;
    if (gotPrompt) { memcpy(rxSnap, rxBuf, len); rxSnap[len] = 0; }
    portEXIT_CRITICAL(&rxMux);
    if (gotPrompt || timeUp) break;
    if (!client->isConnected()) return false;
    background();
    delay(5);
  }
  if (!gotPrompt) {
    portENTER_CRITICAL(&rxMux);
    len = rxLen; memcpy(rxSnap, rxBuf, len); rxSnap[len] = 0;
    portEXIT_CRITICAL(&rxMux);
    // The dongle may still be busy with this request: its late reply (and
    // prompt) would land in the next command's buffer and be read as that
    // reply. Any character makes the ELM stop and print a prompt: wait for
    // it (up to 500 ms), so the next command starts clean. Only for car
    // requests: a lone CR to an idle ELM repeats the last command, which for
    // "ATZ" on a slow clone would reset it again in the middle of setup.
    if (strncmp(cmd, "AT", 2) != 0 && elmWrite("\r")) {
      const uint32_t t1 = millis();
      while (millis() - t1 < 500) {
        bool prompt;
        portENTER_CRITICAL(&rxMux); prompt = memchr(rxBuf, '>', rxLen) != nullptr; portEXIT_CRITICAL(&rxMux);
        if (prompt || !client->isConnected()) break;
        background();
        delay(5);
      }
    }
  }
  reply = rxSnap;
  reply.replace(">", "");
#if DEBUG_RAW
  String shown = reply; shown.replace("\r", "|");
  Serial.printf("[elm] %s -> %s%s\n", cmd, shown.c_str(), gotPrompt ? "" : "  (TIMEOUT)");
#endif
  return gotPrompt;
}

static String elmBad;                      // the last command that didn't get its OK, and what came back
static bool elmOk(const char* cmd, uint32_t timeoutMs = 1000) {
  String r;
  const bool prompt = elmCommand(cmd, r, timeoutMs);
  const bool ok = prompt && r.indexOf("OK") >= 0;
  if (!ok) {
    String s;
    for (size_t i = 0; i < r.length() && s.length() < 24; i++) s += r[i] >= 32 && r[i] < 127 ? r[i] : '|';
    elmBad = String(cmd) + (s.length() ? " got '" + s + "'" : String(" got no reply")) + (prompt ? "" : ", no prompt");
  }
  if (!ok) { String s = r; s.replace("\r", "|"); Serial.printf("[elm] %s not OK: '%s'\n", cmd, s.c_str()); }
  return ok;
}

// Connected, but the dongle never says anything: the usual channel pair may be
// the wrong one, its replies may not be switched on, or it may want its
// commands sent the other way (with / without confirmation). Listen on every
// channel of its serial services and ask "ATI" (version, changes nothing) each
// way until it answers. Only the known serial services: writing to an unknown
// one could be a firmware update channel.
static bool elmFindVoice() {
  static bool listed = false;              // the channel list goes in the log once per power-on
  if (!client || !client->isConnected()) return false;
  chrTx = chrRx = nullptr;                 // the refresh below frees these
  std::vector<NimBLERemoteCharacteristic*> listen, send;
  for (NimBLERemoteService* s : client->getServices(true)) {
    const NimBLEUUID u = s->getUUID();
    if (isStdService(u)) continue;
    const bool uart = isUartService(u);
    for (NimBLERemoteCharacteristic* c : s->getCharacteristics(true)) {
      const bool hears = c->canNotify() || c->canIndicate();
      const bool hasSwitch = hears && c->getDescriptor(NimBLEUUID((uint16_t)0x2902)) != nullptr;
      if (!listed)
        evlog("dongle channel %s/%s:%s%s%s%s%s", u.toString().c_str(), c->getUUID().toString().c_str(),
              c->canNotify() ? " notify" : "", c->canIndicate() ? " indicate" : "", c->canWrite() ? " write" : "",
              c->canWriteNoResponse() ? " write-nr" : "", hears && !hasSwitch ? " NO SWITCH" : "");
      if (!uart) continue;
      if (hears) listen.push_back(c);
      if (c->canWrite() || c->canWriteNoResponse()) send.push_back(c);
    }
  }
  listed = true;
  for (NimBLERemoteCharacteristic* c : listen) {
    if (!c->subscribe(c->canNotify(), onNotify)) evlog("dongle: couldn't switch on replies on %s", c->getUUID().toString().c_str());
    else if (!chrRx) chrRx = c;
  }
  if (!chrRx) return false;
  String r;
  for (NimBLERemoteCharacteristic* c : send)
    for (int confirmed = 0; confirmed < 2; confirmed++) {
      if (confirmed ? !c->canWrite() : !c->canWriteNoResponse()) continue;
      chrTx = c; txWithRsp = confirmed; rxHeard = false;
      elmCommand("ATI", r, 1200);
      if (!client->isConnected()) { evlog("dongle: link dropped while trying %s", c->getUUID().toString().c_str()); return false; }
      if (rxHeard) {
        evlog("dongle: answers on %s, %s confirmation", c->getUUID().toString().c_str(), confirmed ? "with" : "without");
        return true;
      }
    }
  evlog("dongle: silent on all %u channels tried (MTU %u)", (unsigned)send.size(), (unsigned)client->getMTU());
  return false;
}

// Set up the ELM327 to talk to the LBC.
// - Protocol 6 = ISO 15765-4 CAN, 11-bit IDs, 500 kbit/s.
// - Headers on, spaces off: each reply line is "7BB" + raw frame bytes (PCI
//   included), so we do the ISO-TP reassembly ourselves.
// - Flow control: the ELM's default would answer to 0x7BB - 8 = 0x7B3, but the
//   LBC wants it on 0x79B. So set a custom flow-control frame: 30 00 00
//   (clear to send, no block limit, no gap).
static bool elmInit(bool fullReset) {
  String r;
  rxHeard = false;
  // Warm start (ATWS) is a quick reset without the power-on self test: a
  // fraction of a second instead of up to 2.8 s for ATZ. Every setting we
  // rely on is set below anyway. If setup then fails, the caller retries
  // with the full ATZ reset.
  if (fullReset) { elmCommand("ATZ", r, 2500); delay(300); }
  else elmCommand("ATWS", r, 1500);
  bool ok = true;
  String why;                    // the first needed command that failed, for the connection log
  auto need = [&](const char* cmd) { if (!elmOk(cmd)) { if (ok) why = elmBad; ok = false; } };
  need("ATE0");                  // echo off
  if (!rxHeard) {                // not one character: the other commands would only time out too (11 s)
    lastError = "ELM init failed";
    evlog("dongle setup (%s): %s", fullReset ? "full reset" : "quick",
          client && client->isConnected() ? "connected, but it sent nothing at all" : "Bluetooth link dropped");
    return false;
  }
  elmOk("ATL0");                 // linefeeds off (not critical)
  elmOk("ATS0");                 // spaces off (parser strips spaces anyway)
  need("ATH1");                  // headers on
  need("ATSP6");                 // CAN 11-bit 500k
  elmOk("ATCAF1");               // auto formatting (PCI on send) - default on
  need("ATSH79B");               // send to LBC
  need("ATFCSH79B");             // flow control header
  need("ATFCSD300000");          // flow control data
  need("ATFCSM1");               // use our flow control settings
  elmOk("ATCRA7BB");             // only show LBC replies (parser filters too)
  if (!ok) {
    lastError = "ELM init failed";
    evlog("dongle setup (%s): %s", fullReset ? "full reset" : "quick", client && client->isConnected() ? why.c_str() : "Bluetooth link dropped");
  }
  return ok;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Rebuild one ISO-TP message from the ELM's per-frame lines.
// Returns the payload (starting at the service byte, e.g. 0x61).
static bool parseIsoTp(const String& reply, uint16_t wantId, uint8_t* out, size_t outMax, size_t& outLen) {
  outLen = 0;
  size_t total = 0;
  bool started = false;
  uint8_t nextSeq = 1;

  int pos = 0;
  while (pos < (int)reply.length()) {
    int end = reply.indexOf('\r', pos);
    if (end < 0) end = reply.length();
    String line = reply.substring(pos, end);
    pos = end + 1;
    line.replace(" ", "");
    line.trim();
    if (line.length() < 5 || (line.length() - 3) % 2 != 0) continue;

    bool allHex = true;
    for (size_t i = 0; i < line.length(); i++) if (hexVal(line[i]) < 0) { allHex = false; break; }
    if (!allHex) continue;   // "NO DATA", "CAN ERROR", "SEARCHING..." etc.

    uint16_t id = (hexVal(line[0]) << 8) | (hexVal(line[1]) << 4) | hexVal(line[2]);
    if (id != wantId) continue;

    uint8_t b[8]; size_t n = 0;
    for (size_t i = 3; i + 1 < line.length() && n < 8; i += 2)
      b[n++] = (hexVal(line[i]) << 4) | hexVal(line[i + 1]);
    if (n < 2) continue;

    uint8_t pci = b[0] >> 4;
    if (pci == 0x0) {                           // single frame
      total = b[0] & 0x0F;
      for (size_t i = 1; i < n && outLen < total && outLen < outMax; i++) out[outLen++] = b[i];
      return total > 0 && outLen == total;
    } else if (pci == 0x1) {                    // first frame
      total = ((b[0] & 0x0F) << 8) | b[1];
      outLen = 0; started = true; nextSeq = 1;
      for (size_t i = 2; i < n && outLen < total && outLen < outMax; i++) out[outLen++] = b[i];
    } else if (pci == 0x2 && started) {         // consecutive frame
      if ((b[0] & 0x0F) != nextSeq) return false;   // lost a frame
      nextSeq = (nextSeq + 1) & 0x0F;
      for (size_t i = 1; i < n && outLen < total && outLen < outMax; i++) out[outLen++] = b[i];
    }
    if (started && (outLen >= total || outLen >= outMax)) return true;   // complete (or as much as fits)
  }
  return false;
}

// =====================================================================
// Odometer. The instrument cluster broadcasts it on the car CAN bus (the one
// the OBD port's pins 6/14 carry), so we briefly switch the ELM327 into
// monitor mode to catch one frame (OVMS vehicle_nissanleaf.cpp, Leaf DBC):
//   0x5C5 bytes 1..3: odometer, 24-bit, in the car's market units
//   0x355 byte 6 bit 5: 1 = miles, 0 = km
// =====================================================================
// Catch one broadcast frame with the given ID. Frames can be 1 to 8 bytes
// long (0x421, the gear, is a single byte); out[] gets the bytes, the rest
// zero. Returns the number of bytes, 0 if none was seen in time.
// CAN auto-formatting is switched off while listening: with it on, the ELM
// treats the first data byte as an ISO-TP length/type and can hide or
// reshape ordinary broadcast frames.
static int elmCatchFrame(uint16_t id, uint8_t out[8], uint32_t timeoutMs) {
  char cmd[12];
  snprintf(cmd, sizeof cmd, "ATCRA%03X", id);
  int got = 0;
  memset(out, 0, 8);
  if (!broadcastsReachable()) return 0;             // 2018+: blocked by the gateway, don't wait for it
  if (elmOk("ATCAF0") && elmOk(cmd)) {
    portENTER_CRITICAL(&rxMux); rxLen = 0; portEXIT_CRITICAL(&rxMux);
    if (elmWrite("ATMA\r")) {
      char want[4]; snprintf(want, sizeof want, "%03X", id);
      const uint32_t t0 = millis();
      while (!got && millis() - t0 < timeoutMs) {
        size_t len;
        portENTER_CRITICAL(&rxMux);
        len = rxLen; memcpy(rxSnap, rxBuf, len); rxSnap[len] = 0;
        portEXIT_CRITICAL(&rxMux);
        // Complete lines only: "421" + 2..16 hex digits (spaces stripped).
        String all(rxSnap);
        all.replace(" ", "");
        int pos = 0;
        while (pos < (int)all.length()) {
          int end = all.indexOf('\r', pos);
          if (end < 0) break;                       // line not finished yet
          String line = all.substring(pos, end);
          pos = end + 1;
          line.trim();
          const int hexLen = (int)line.length() - 3;
          if (hexLen < 2 || hexLen > 16 || hexLen % 2 || !line.startsWith(want)) continue;
          bool hex = true;
          for (int i = 3; i < (int)line.length(); i++) if (hexVal(line[i]) < 0) hex = false;
          if (!hex) continue;
          for (int i = 0; i < hexLen / 2; i++) out[i] = (hexVal(line[3 + 2 * i]) << 4) | hexVal(line[4 + 2 * i]);
          got = hexLen / 2;
          break;
        }
        if (!got) { background(); delay(5); }
      }
      // Any character stops monitor mode; wait for the prompt.
      elmWrite("\r");
      const uint32_t t1 = millis();
      while (millis() - t1 < 1000) {
        bool prompt;
        portENTER_CRITICAL(&rxMux); prompt = memchr(rxBuf, '>', rxLen) != nullptr; portEXIT_CRITICAL(&rxMux);
        if (prompt) break;
        delay(5);
      }
    }
  }
  elmOk("ATCAF1");                                  // back to normal for the LBC requests
  elmOk("ATCRA7BB");                                // and LBC replies only
#if DEBUG_RAW
  Serial.printf("[can] 0x%03X %s\n", id, got ? "seen" : "not seen");
#endif
  return got;
}

// Diagnostic requests to other modules (service 22, single-frame replies).
// The ELM is pointed at the module, asked, then pointed back at the LBC.
static bool moduleSelect(uint16_t tx, uint16_t rx) {
  char a[12], b[14], c[12];
  snprintf(a, sizeof a, "ATSH%03X", tx);
  snprintf(b, sizeof b, "ATFCSH%03X", tx);
  snprintf(c, sizeof c, "ATCRA%03X", rx);
  return elmOk(a) && elmOk(b) && elmOk(c);
}
static void lbcSelect() { elmOk("ATSH79B"); elmOk("ATFCSH79B"); elmOk("ATCRA7BB"); }

Diag diag;

static inline uint32_t u24c(const uint8_t* p, size_t i) { return ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8) | p[i + 2]; }

static String hexStr(const uint8_t* b, size_t n) {
  String s; char h[4];
  for (size_t i = 0; i < n; i++) { snprintf(h, sizeof h, "%02X", b[i]); s += h; if (i + 1 < n) s += ' '; }
  return s;
}

// Send one request (hex, e.g. "2110") to the selected module; out = the
// whole reply payload, multi-frame replies reassembled.
static bool modRequest(uint16_t rx, const char* cmd, uint8_t* out, size_t outMax, size_t& len) {
  String r;
  len = 0;
  if (!elmCommand(cmd, r, REQ_TIMEOUT_MS)) return false;
  return parseIsoTp(r, rx, out, outMax, len) && len > 0;
}

// Ask one value; out = the data bytes after "62 PID PID".
static bool modRead(uint16_t rx, uint16_t pid, uint8_t* out, size_t want) {
  char cmd[8];
  snprintf(cmd, sizeof cmd, "22%04X", pid);
  uint8_t b[16]; size_t len = 0;
  if (!modRequest(rx, cmd, b, sizeof b, len) || len < 3 + want || b[0] != 0x62 ||
      b[1] != (pid >> 8) || b[2] != (pid & 0xFF)) return false;
  memcpy(out, b + 3, want);
  return true;
}

// Gear, same codes from both sources: 1 Park, 2 Reverse, 3 Neutral,
// 4 Drive, 7 Drive/B (Eco). Neutral counts as Park (not moving under power).
//  - broadcast 0x421 (1 byte), bits 3..5 (OVMS)
//  - asked from the VCM: 0x797 service 22 PID 1156, one byte (Leaf CAN
//    message list, dalathegreat/NJbubo). Used when the broadcast is missed
//    3 times in a row; slower (the ELM has to switch modules) but reliable.
static void gearFrom(uint8_t code) {
  switch (code) {
    case 2:          tripGear(GEAR_REVERSE); break;
    case 4: case 7:  tripGear(GEAR_DRIVE);   break;
    default:         tripGear(GEAR_PARK);    break;
  }
}

static uint8_t gearCatchFails = 0;      // broadcast misses in a row (reset per connection)

static void readGear() {
  static bool usedVcm = false;
  static uint8_t sinceTry = 0;
  uint8_t f[8];
  // After 3 misses the VCM is asked instead (slower: about 7 exchanges with
  // the dongle). The broadcast is tried again every 15th read (~30 s), so one
  // bad patch doesn't slow the polling for the rest of the drive.
  if (gearCatchFails < 3 || ++sinceTry >= 15) {
    sinceTry = 0;
    if (elmCatchFrame(0x421, f, 400) >= 1) { gearCatchFails = 0; diag.gear = "broadcast 421: " + hexStr(f, 1); gearFrom((f[0] >> 3) & 7); return; }
    if (gearCatchFails < 255) gearCatchFails++;
  }
  uint8_t v = 0;
  const bool ok = moduleSelect(0x797, 0x79A) && modRead(0x79A, 0x1156, &v, 1) && v >= 1 && v <= 7;
  lbcSelect();
  diag.gear = ok ? "VCM 1156: " + hexStr(&v, 1) : String("broadcast and VCM: no reply");
  if (!ok) { tripGear(GEAR_UNKNOWN); return; }
  if (!usedVcm) { usedVcm = true; Serial.printf("[gear] broadcast not seen, asking the VCM (now %u)\n", v); }
  gearFrom(v);
}

// Tire pressures, FL, FR, RR, RL in psi. Three sources, tried in order until
// one gives a reading:
//  1. the TPMS broadcast 0x385, bytes 2..5 = FL, FR, RR, RL in 1/4 psi
//     (OVMS, Leaf DBC);
//  2. the instrument cluster, 0x743 -> 0x763, service 22 PIDs 0E25 FR,
//     0E26 FL, 0E27 RR, 0E28 RL, 1/4 psi each (py-nissan-leaf-obd-ble; may be
//     2018+ only);
//  3. the body control module, 0x745 -> 0x765, service 21 ID 10: where Leaf
//     Spy gets them (Leaf Spy's author on mynissanleaf.com). The reply layout
//     isn't published, so it's shown raw in the Diagnostics box on the web
//     page until it can be decoded.
// 0 means that sensor hasn't reported (they wake up after ~500 ft of driving).
static uint32_t lastTpmsMs = 0;
static uint8_t tpmsFails = 0;
static uint8_t clusterTpmsFails = 0;    // cluster gave no pressures (2017 rejects service 22): skip it after 2 (per connection)

static bool tpmsDue() {
  return millis() - lastTpmsMs >= (tpmsFails >= 3 ? 120000UL : 30000UL);
}

static void readTpms() {
  lastTpmsMs = millis();
  bool any = false;
  float raw[4] = { 0, 0, 0, 0 };                    // as the car reports them: FL, FR, RR, RL sensor slots
  String src = "none";
  uint8_t f[8];
  const int n = elmCatchFrame(0x385, f, 1500);
  if (n >= 6) {
    diag.tpms = "broadcast 385: " + hexStr(f, n);
    for (int i = 0; i < 4; i++) if (f[2 + i]) { raw[i] = f[2 + i] / 4.0f; any = true; }
    if (any) src = "broadcast";
  } else diag.tpms = "broadcast 385: not seen";
  if (!any && clusterTpmsFails < 2 && moduleSelect(0x743, 0x763)) {
    static const uint16_t pid[4] = { 0x0E26, 0x0E25, 0x0E27, 0x0E28 };   // FL, FR, RR, RL
    String hex;
    for (int i = 0; i < 4; i++) {
      uint8_t v;
      if (modRead(0x763, pid[i], &v, 1)) { hex += hexStr(&v, 1) + " "; if (v && v != 0xFF) { raw[i] = v / 4.0f; any = true; } }
      else hex += "-- ";
    }
    diag.tpms += " | cluster: " + hex;
    if (any) { src = "cluster"; clusterTpmsFails = 0; } else clusterTpmsFails++;
  }
  if (!any && moduleSelect(0x745, 0x765)) {
    uint8_t b[64]; size_t len = 0;
    diag.tpms += modRequest(0x765, "2110", b, sizeof b, len) ? " | BCM 21 10: " + hexStr(b, len) : String(" | BCM 21 10: no reply");
  }
  lbcSelect();
  // Tire rotation (setup page / menu): the car keeps reporting each sensor in
  // the slot it was registered in, so put each reading on the wheel it's on now.
  for (int w = 0; w < 4; w++) { const float v = raw[settings.tireMap[w]]; if (v > 0) leaf.psi[w] = v; }
  if (any) { leaf.tpms = true; leaf.tpmsAt = millis(); tpmsFails = 0; }
  else if (tpmsFails < 255) tpmsFails++;
  Serial.printf("[tpms] %s FL %.1f FR %.1f RR %.1f RL %.1f  (%s)\n", src.c_str(),
                leaf.psi[0], leaf.psi[1], leaf.psi[2], leaf.psi[3], diag.tpms.c_str());
}

// GIDs: 0x5B3 (VCM to dashboard), 10 bits big-endian from bit 33 in the
// Leaf DBC = (byte 4 & 0x03) << 8 | byte 5. Sanity-checked: a new 30 kWh pack
// is ~360 GIDs, so anything over 500 is ignored.
static uint32_t lastGidsMs = 0;
static uint8_t gidsFails = 0;

static bool gidsDue() {
  if (!broadcastsReachable()) return false;         // 2018+: kWh comes from SOC x capacity instead
  return millis() - lastGidsMs >= (gidsFails >= 3 ? 120000UL : 10000UL);
}

static void readGids() {
  lastGidsMs = millis();
  uint8_t f[8];
  if (elmCatchFrame(0x5B3, f, 800) < 6) { if (gidsFails < 255) gidsFails++; return; }
  uint16_t g = ((f[4] & 0x03) << 8) | f[5];
  if (g == 0 || g > 500) { if (gidsFails < 255) gidsFails++; return; }
  gidsFails = 0;
  leaf.gids = g;
  leaf.gidsAt = millis();
  Serial.printf("[gids] %u (%.1f kWh)\n", g, g * WH_PER_GID / 1000.0f);
}

// Values asked from the VCM (0x797 -> reply 0x79A), service 22. Decodes as
// used by the py-nissan-leaf-obd-ble project (Home Assistant integration),
// which talks to the car through the same kind of ELM327 BLE dongle:
//   12 03 -> HH LL   lifetime quick-charge count       (Leaf Spy "QCs")
//   12 05 -> HH LL   lifetime L1/L2 charge count       (Leaf Spy "L1/L2s")
//   11 51 -> XX      A/C system power, XX x 250 W
//   11 52 -> XX      auxiliary equipment power, XX x 100 W
//   11 5D -> XX      outside temperature, XX / 2 - 40 deg C (same scale as
//                    the car's own 0x54C broadcast in OVMS)
// One header switch covers everything that's due, then back to the LBC.
static uint32_t lastCountsMs = 0, lastAccMs = 0, lastOutsideMs = 0;
static uint8_t countsFails = 0, accFails = 0, outsideFails = 0;
static bool countsRead = false;
static const uint32_t ACC_EVERY_MS = 5000, OUTSIDE_EVERY_MS = 60000;

static bool countsDue() {
  if (countsRead) return false;
  const uint32_t wait = countsFails == 0 ? 3000UL : countsFails < 3 ? 20000UL : 600000UL;
  return millis() - lastCountsMs >= wait;
}
static bool accDue()     { return millis() - lastAccMs >= (accFails < 3 ? ACC_EVERY_MS : 120000UL); }
static bool outsideDue() { return millis() - lastOutsideMs >= (outsideFails < 3 ? OUTSIDE_EVERY_MS : 600000UL); }
static bool vcmDue()     { return countsDue() || accDue() || outsideDue(); }

static bool vcmRead(uint16_t pid, uint8_t* out, size_t want) { return modRead(0x79A, pid, out, want); }

static void readVcm() {
  const bool doCounts = countsDue(), doAcc = accDue(), doOut = outsideDue();
  const uint32_t now = millis();
  if (doCounts) lastCountsMs = now;
  if (doAcc) lastAccMs = now;
  if (doOut) lastOutsideMs = now;
  const bool hdr = moduleSelect(0x797, 0x79A);
  uint8_t d[2];
  if (doCounts) {
    bool qc = hdr && vcmRead(0x1203, d, 2);
    if (qc && (d[0] != 0xFF || d[1] != 0xFF)) leaf.qcCount = (d[0] << 8) | d[1]; else qc = false;
    bool l12 = hdr && vcmRead(0x1205, d, 2);
    if (l12 && (d[0] != 0xFF || d[1] != 0xFF)) leaf.l1l2Count = (d[0] << 8) | d[1]; else l12 = false;
    countsRead = qc && l12;
    if (!countsRead && countsFails < 255) countsFails++;
    Serial.printf("[vcm] QC %d  L1/L2 %d\n", qc ? leaf.qcCount : -1, l12 ? leaf.l1l2Count : -1);
  }
  if (doAcc) {
    uint8_t ac, aux;
    if (hdr && vcmRead(0x1151, &ac, 1) && vcmRead(0x1152, &aux, 1)) {
      leaf.climateW = ac * 250.0f;
      leaf.auxW = aux * 100.0f;
      leaf.accAt = millis();
      accFails = 0;
#if DEBUG_RAW
      Serial.printf("[vcm] climate %.0f W  aux %.0f W\n", leaf.climateW, leaf.auxW);
#endif
    } else if (accFails < 255) accFails++;
  }
  if (doOut) {
    uint8_t t;
    if (hdr && vcmRead(0x115D, &t, 1) && t != 0xFF) {
      leaf.outsideC = t / 2.0f - 40;
      leaf.outsideAt = millis();
      outsideFails = 0;
      Serial.printf("[vcm] outside %.1f C\n", leaf.outsideC);
    } else if (outsideFails < 255) outsideFails++;
  }
  lbcSelect();                                      // back to the battery controller
}

// Vehicle speed: CAN 0x284 (ABS), bytes 4-5 (OVMS uses the same field).
// Only on 2011-2017 cars: 2018+ block broadcasts at the OBD port. The scale
// doesn't matter: trip.cpp calibrates it against the odometer.
static void readSpeed() {
  uint8_t f[8];
  const int n = elmCatchFrame(0x284, f, 400);
  if (n >= 6) diag.speed = "broadcast 284: " + hexStr(f, n);
  else if (diag.speed.length() == 0) diag.speed = "broadcast 284: not seen";
  tripSpeed(n >= 6, n >= 6 ? (float)(((uint16_t)f[4] << 8) | f[5]) : 0);
}

// Odometer sources, best first:
//  1. Instrument cluster, Nissan service 21 ID 19 (0x743 -> 0x763): three
//     bytes, whole km. Found on a 2017 (AZE0) whose cluster rejects service 22.
//     Finer than the US broadcast (1 km = 0.62 mi), so twice the steps for
//     the trip distance. Used only after it agrees with source 2 or 3 once
//     per connection (so a different cluster can't give a wrong distance).
//  2. Broadcast 0x5C5 (2011-2017), in the car's market units: 0x355 byte 6
//     bit 5 (OVMS); the dash display setting doesn't change it.
//  3. Cluster service 22 PID 0E01 (py-nissan-leaf-obd-ble), same units as 2.
static uint8_t odoUnits = 0;    // car's odometer units, read once per connection
static uint8_t unitsFails = 0;  // 0x355 missed this many times: after 3, use the saved units (saves 1.5 s per read)
static uint8_t odoCatchFails = 0;   // 0x5C5 missed this many times in a row
static int8_t clusterKm = 0;
static uint8_t clusterMismatch = 0;   // checks this connection where the cluster's km didn't match: given up after 3    // source 1: 0 = not checked yet, 1 = in use, -1 = not usable this connection
static uint8_t clusterKmFails = 0;

static bool readClusterKm(uint32_t& km) {
  uint8_t b[16]; size_t len = 0;
  bool ok = moduleSelect(0x743, 0x763) && modRequest(0x763, "2119", b, sizeof b, len) && len >= 5 && b[0] == 0x61 && b[1] == 0x19;
  if (ok) { km = u24c(b, 2); ok = km != 0 && km != 0xFFFFFF; }
  if (ok) diag.odo = "cluster 21 19: " + hexStr(b + 2, 3) + " (" + String(km) + " km)";
  lbcSelect();
  return ok;
}

// Sources 2 and 3, in the car's units.
static bool readOdoMarket(uint32_t& odo) {
  uint8_t f[8];
  // After 3 misses in a row the cluster is asked instead, but the broadcast is
  // still tried every 5th read: on 2013-2017 cars the cluster rejects that
  // request, and the cluster's km reading needs one broadcast to check
  // against, so giving up on it for good meant no distance for the drive.
  static uint8_t sinceTry = 0;
  const bool tryBroadcast = odoCatchFails < 3 || ++sinceTry >= 5;
  if (tryBroadcast) sinceTry = 0;
  bool ok = tryBroadcast && elmCatchFrame(0x5C5, f, 1500) >= 4;
  odo = ok ? ((uint32_t)f[1] << 16) | ((uint32_t)f[2] << 8) | f[3] : 0;
  if (ok && (odo == 0 || odo == 0xFFFFFF)) ok = false;
  if (ok) { odoCatchFails = 0; diag.odo = "broadcast 5C5: " + hexStr(f, 8); } else if (tryBroadcast && odoCatchFails < 255) odoCatchFails++;
  static bool usedCluster = false;
  if (!ok) {
    uint8_t d[3];
    if (moduleSelect(0x743, 0x763) && modRead(0x763, 0x0E01, d, 3)) {
      odo = ((uint32_t)d[0] << 16) | ((uint32_t)d[1] << 8) | d[2];
      ok = odo != 0 && odo != 0xFFFFFF;
      if (ok && !usedCluster) { usedCluster = true; Serial.println("[odo] using the instrument cluster's odometer"); }
      diag.odo = "cluster 0E01: " + hexStr(d, 3);
    }
    lbcSelect();
  }
  return ok;
}

static void readOdometer() {
  uint8_t f[8];
  if (!odoUnits && unitsFails < 3) {
    if (elmCatchFrame(0x355, f, 1500) >= 7) odoUnits = (f[6] & 0x20) ? ODO_MI : ODO_KM;
    else unitsFails++;
  }
  if (odoUnits && odoUnits != settings.carUnits) { settings.carUnits = odoUnits; settingsSave(); }
  // Units: the setting if forced (needed on 2018+, where 0x355 can't be heard),
  // else what the car broadcast, else the last value seen.
  const uint8_t units = settings.odoUnits ? settings.odoUnits : odoUnits ? odoUnits : settings.carUnits;

  if (clusterKm >= 0) {
    uint32_t km;
    if (readClusterKm(km)) {
      clusterKmFails = 0;
      if (clusterKm == 0) {
        // First reading this connection: check it against the car's own odometer.
        uint32_t odo;
        if (readOdoMarket(odo)) {
          const double kmOther = units == ODO_MI ? odo * 1.609344 : odo;
          if (fabs(kmOther - km) <= 3.0) {
            clusterKm = 1;
            evlog("odometer: using the cluster's km reading (%u km)", (unsigned)km);
          } else {
            // One bad reading on either side shouldn't cost the whole drive
            // the finer km odometer: check again on the next reads, give up
            // after 3 mismatches. This reading uses the car's own odometer.
            if (++clusterMismatch >= 3) {
              clusterKm = -1;
              evlog("odometer: cluster's km (%u) doesn't match the car's (%u %s) 3 times, not used",
                    (unsigned)km, (unsigned)odo, units == ODO_MI ? "mi" : "km");
            }
            tripOdometer(true, odo, units);
            return;
          }
        } else {
          tripOdometer(false, 0, units);           // can't check yet: try again next time
          return;
        }
      }
      if (clusterKm > 0) { tripOdometer(true, km, ODO_KM); return; }
    } else if (++clusterKmFails >= 3) {
      clusterKm = -1;
      evlog("odometer: cluster's km reading not answering, using the car's");
    }
  }

  uint32_t odo;
  const bool ok = readOdoMarket(odo);
  static uint32_t lastShown = 0;
  if (!ok || odo != lastShown) {
    Serial.printf("[odo] %s %u %s\n", ok ? "read" : "not seen", (unsigned)odo, units == ODO_MI ? "mi" : "km");
    if (ok) lastShown = odo;
  }
  if (!ok) diag.odo = "broadcast and cluster: no reading";
  tripOdometer(ok, odo, units);
}

// =====================================================================
// LBC decoding. p[] starts at the reply's service byte: p[0]=0x61, p[1]=group.
// =====================================================================
static inline uint16_t u16(const uint8_t* p, size_t i) { return (uint16_t)((p[i] << 8) | p[i + 1]); }
static inline uint32_t u24(const uint8_t* p, size_t i) { return ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8) | p[i + 2]; }

// Group 0x01, three layouts told apart by length (Battery-Emulator, OVMS,
// py-nissan-leaf-obd-ble):
//   0x29 (ZE0 2011-12), 0x2B (AZE0 2013-17):
//     p[2..5] current (signed, A/1024), p[22..23] 12 V (mV), p[28..29] Hx (%/100),
//     p[31..33] SOC (%/10000), p[35..37] capacity (Ah/10000)
//   0x35 (ZE1 2018+): same current and 12 V; SOC p[33..35], capacity
//     p[37..39] (py-nissan-leaf-obd-ble); Hx and the authoritative capacity
//     come from group 0x61 instead (Battery-Emulator)
//   0x2C: what a ZE1 answers just after waking up. Not mapped: skipped quietly.
static bool decodeGroup1(const uint8_t* p, size_t len) {
  leaf.g1Len = len;
  if (len == 0x2C) return false;                     // ZE1 still waking up: next poll
  uint8_t gen = len == 0x29 ? GEN_ZE0 : len == 0x2B ? GEN_AZE0 : len == 0x35 ? GEN_ZE1 : GEN_UNKNOWN;
  if (!gen) {
    Serial.printf("[lbc] group 1 length 0x%02X: unknown layout\n", (unsigned)len);
    lastError = "unknown G1 layout";
    return false;
  }
  if (leaf.gen != gen) { leaf.gen = gen; Serial.printf("[lbc] car: %s\n", genName(gen)); }
  int32_t iraw = (int32_t)(((uint32_t)p[2] << 24) | ((uint32_t)p[3] << 16) | ((uint32_t)p[4] << 8) | p[5]);
  // Two current values: p[2..5] and p[8..11] (py-nissan-leaf-obd-ble:
  // "hv_battery_current_1" and "_2", both A/1024). The second is the one
  // used: on the 2017 test car the first read a steady 1.36x the second,
  // which put a gentle 13-mile commute at 3.5 mi/kWh against the 5.0 the
  // owner knows from the dash and Leaf Spy; the second gives 4.8-4.9.
  // The first is kept for the per-trip check line in the connection log.
  leaf.current1A = CURRENT_SIGN * (iraw / 1024.0f);
  leaf.currentA = leaf.current1A;                   // if the reply is too short for the second (not seen)
  if (len >= 12) {
    const int32_t i2 = (int32_t)(((uint32_t)p[8] << 24) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 8) | p[11]);
    leaf.currentA = CURRENT_SIGN * (i2 / 1024.0f);
  }
  uint16_t v12 = u16(p, 22);
  if (v12 > 6000 && v12 < 20000) leaf.v12 = v12 / 1000.0f;
  if (gen == GEN_ZE1) {
    leaf.socPct = u24(p, 33) / 10000.0f;
    if (!(leaf.sohLbcAt && leaf.ah > 0)) leaf.ah = u24(p, 37) / 10000.0f;   // group 0x61 value wins
  } else {
    leaf.hxPct  = u16(p, 28) / 100.0f;
    leaf.socPct = u24(p, 31) / 10000.0f;
    leaf.ah     = u24(p, 35) / 10000.0f;
  }
  // SOH: the LBC's own figure (group 0x61) when we have it, else capacity / new capacity.
  leaf.sohPct = leaf.sohLbc > 0 ? leaf.sohLbc : leaf.ah / settings.newPackAh * 100.0f;
  leaf.g1 = true; leaf.g1At = millis();
  return true;
}

// Group 0x61, the health block (Battery-Emulator, from the LBC history guide):
//   p[2..3] Hx (%/100, ZE1 only; ZE0/AZE0 take Hx from group 1)
//   p[4..5] SOH (%/100), all models: the SOH Leaf Spy shows
//   p[14..17] capacity (Ah/10000), ZE1 only
// The reply is long (it runs past 255 bytes), so it's asked for rarely.
static bool decodeGroup61(const uint8_t* p, size_t len) {
  if (len < 6) return false;
  const uint16_t hx = u16(p, 2), soh = u16(p, 4);
  if (soh > 0 && soh <= 10000) { leaf.sohLbc = soh / 100.0f; leaf.sohLbcAt = millis(); }
  if (carGen() == GEN_ZE1) {
    if (hx > 0 && hx <= 20000) leaf.hxPct = hx / 100.0f;
    if (len >= 18) {
      const uint32_t cap = ((uint32_t)p[14] << 24) | ((uint32_t)p[15] << 16) | ((uint32_t)p[16] << 8) | p[17];
      if (cap > 10000 && cap <= 4000000) leaf.ah = cap / 10000.0f;
    }
  }
  Serial.printf("[lbc] health: SOH %.2f%%  Hx %.2f%%\n", soh / 100.0, hx / 100.0);
  return true;
}

// Group 0x02: 96 cells as u16 mV at p[2..193], then pack voltage V/100 at p[194..195].
static bool decodeGroup2(const uint8_t* p, size_t len) {
  if (len < 2 + 192) return false;
  uint16_t mn = 0xFFFF, mx = 0;
  for (int i = 0; i < 96; i++) {
    uint16_t mv = u16(p, 2 + 2 * i);
    leaf.cells[i] = (mv >= 5000) ? 0 : mv;  // 0xFFFF = no reading
    if (mv == 0 || mv >= 5000) continue;
    if (mv < mn) mn = mv;
    if (mv > mx) mx = mv;
  }
  if (mx == 0) return false;
  leaf.cellMin = mn; leaf.cellMax = mx;
  if (len >= 2 + 194) leaf.packV = u16(p, 194) / 100.0f;
  leaf.g2 = true; leaf.g2At = millis();
  return true;
}

// Group 0x04 (16 bytes on ZE0/AZE0): 4 sensors, each [thermistor u16][deg C s8].
// Sensor 3 reads FFFF on 2013+ packs (only 3 sensors).
static bool decodeGroup4(const uint8_t* p, size_t len) {
  if (len < 14) return false;
  int8_t mn = 127, mx = -128; int found = 0;
  for (int i = 0; i < 4; i++) {
    if (u16(p, 2 + 3 * i) == 0xFFFF) continue;
    int8_t t = (int8_t)p[4 + 3 * i];
    if (t < mn) mn = t;
    if (t > mx) mx = t;
    found++;
  }
  if (!found) return false;
  leaf.tMin = mn; leaf.tMax = mx;
  leaf.g4 = true; leaf.g4At = millis();
  return true;
}

static bool pollGroup(uint8_t g) {
  char cmd[8];
  snprintf(cmd, sizeof cmd, "21%02X", g);
  String r;
  if (!elmCommand(cmd, r, REQ_TIMEOUT_MS)) return false;

  static uint8_t buf[600];                 // group 0x61 runs past 255 bytes
  size_t len = 0;
  if (!parseIsoTp(r, 0x7BB, buf, sizeof buf, len) || len < 2 || buf[0] != 0x61 || buf[1] != g) {
    String s = r; s.replace("\r", "|"); s.trim();
    Serial.printf("[lbc] group %u: no usable reply '%s'\n", g, s.substring(0, 60).c_str());
    return false;
  }
  bool ok = false;
  switch (g) {
    case 0x01: ok = decodeGroup1(buf, len); break;
    case 0x02: ok = decodeGroup2(buf, len); break;
    case 0x04: ok = decodeGroup4(buf, len); break;
    case 0x61: ok = decodeGroup61(buf, len); break;
  }
  if (ok) lastReplyAt = millis();
  return ok;
}

// =====================================================================
// Main
// =====================================================================
// Work that must keep running while we wait on the dongle.
static void background() {
  uiService();
  // Wi-Fi only when not driving: car off, or on but in Park.
  netService(tripLive.active && tripLive.moving);
}

// Called by the UI or web page to choose a different dongle ("" = automatic).
void chooseDongle(const String& addr, const String& name) {
  if (!addr.equalsIgnoreCase(settings.dongleMac)) { settings.dongleType = 0; settings.dongleSvc = ""; settings.dongleStyle = 0; linkStyle = 0; }   // learned on the first connection
  settings.dongleMac = addr;
  settings.dongleName = addr.length() ? name : String("");
  settingsSave();
  pickerActive = false;
  dongleChanged = true;     // loop() drops the current connection
  Serial.printf("[ble] dongle set to %s\n", addr.length() ? addr.c_str() : "automatic");
}

void setup() {
  Serial.begin(115200);
  Serial.println("LeafDash starting");
  settingsLoad();
  linkStyle = settings.dongleStyle & 3;
  const bool forceSetup = settingsTakeSetupRequest();
  uiBegin();
  clockBegin();          // after uiBegin: the OLED build shares its I2C bus with the RTC
  storageBegin();
  socCurveBegin();
  socCurveFitFromTrips();   // first curve from the trip log, for steps not measured yet
  evlogBegin();
  if (storageFormatted()) evlog("storage couldn't be read: formatted it (trip log is empty)");
  LittleFS.remove("/probe.json");   // left over from the trip meter scan experiment
  {
    // Why we (re)started: a crash or watchdog reset shows up here.
    const esp_reset_reason_t r = esp_reset_reason();
    evlog("power on, firmware %d (%s)", LEAFDASH_FW,
          r == ESP_RST_POWERON ? "power applied" : r == ESP_RST_SW ? "restart" : r == ESP_RST_PANIC ? "CRASH" :
          r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ? "WATCHDOG" :
          r == ESP_RST_BROWNOUT ? "power dipped (brownout)" : "other reset");
  }
  tripBegin();           // close the trip cut short by the last power-off
  netBegin(forceSetup);  // may sync the clock over home Wi-Fi before we start
  if (!netSetupMode()) NimBLEDevice::init("LeafDash");
}

// Start Bluetooth again from scratch. Used when the dongle hasn't been found
// or connected for a while: clears any stuck state in the Bluetooth stack
// (the same thing a power cycle does).
static void resetBluetooth(const char* why) {
  evlog("Bluetooth: restarting it (%s)", why);
  NimBLEDevice::getScan()->stop();
  dropConnection();
  NimBLEDevice::deinit(true);
  delay(200);
  NimBLEDevice::init("LeafDash");
}

void loop() {
  background();
  if (netSetupMode()) { delay(5); return; }   // setup portal only, BLE off
  tripUpdate();
  static uint32_t lastG1 = 0, lastG2 = 0, lastG4 = 0, lastG61 = 0, runSince = 0, lastReinit = 0;
  static uint16_t misses = 0;        // dongle searches / connects in a row that didn't work
  static bool carAnswering = false;
  static uint8_t directFails = 0;    // connects straight to the saved dongle that didn't work (then scan)
  static bool directTry = false;     // this connect is one of those

  // Bluetooth first: no new Wi-Fi attempts while connecting to the dongle,
  // or in the first 20 s after power-on while looking for it. Wi-Fi and
  // Bluetooth share the radio, and you're usually about to drive off.
  // Once a full search has found nothing (car off, or board on the desk),
  // Wi-Fi goes ahead: waiting out the 20 s only delayed it.
  // Also right after Park, until the final save is done: Wi-Fi starting up
  // then slowed the last odometer reading, so "saved" came late.
  netHoldForBluetooth(linkState == LINK_CONNECT || linkState == LINK_INIT || tripParkSaving() ||
                      (linkState == LINK_SCAN && !pickerActive && misses == 0 && millis() < 20000));

  // Picker open or dongle changed: drop any connection and go back to scanning.
  if ((pickerActive || dongleChanged) && !tripLive.active) {
    if (linkState != LINK_SCAN) { dropConnection(); linkState = LINK_SCAN; }
    dongleChanged = false;
  }

  switch (linkState) {
    case LINK_SCAN: {
      // Wi-Fi and Bluetooth share one radio. While a web page is open, don't
      // search for the dongle at all (it resumes 30 s after the page closes);
      // otherwise pause between searches, longer while on Wi-Fi.
      // No dongle in range and a web page open (e.g. on a charger indoors):
      // switch Bluetooth off completely. With Bluetooth on, the ESP32 must keep
      // Wi-Fi in power-save, which makes every page request slow. Bluetooth
      // comes back 30 s after the page is closed.
      static uint32_t lastScanEnd = 0;
      static bool bleOn = true;
      if (netPageInUse() && !pickerActive) {
        if (bleOn) {
          NimBLEDevice::getScan()->stop();
          NimBLEDevice::deinit(true);
          bleOn = false;
          WiFi.setSleep(false);
          Serial.println("[ble] off while the web page is open");
        }
        delay(10);
        break;
      }
      if (!bleOn) {
        WiFi.setSleep(true);                          // required again once Bluetooth is on
        NimBLEDevice::init("LeafDash");
        bleOn = true;
        lastScanEnd = 0;
        Serial.println("[ble] back on");
      }
      // Saved dongle: connect straight to it, no 3 s search first. Bluetooth
      // connects as soon as the dongle advertises. Two tries, then search
      // (which also picks up a changed address type).
      if (settings.dongleMac.length() && !pickerActive && directFails < 2) {
        targetAddr = NimBLEAddress(std::string(settings.dongleMac.c_str()), settings.dongleType);
        dongleAddr = settings.dongleMac;
        dongleName = settings.dongleName.length() ? settings.dongleName : settings.dongleMac;
        directTry = true;
        linkState = LINK_CONNECT;
        break;
      }
      // Joining a network right now (a few seconds): let it finish, the radio is busy.
      if (netJoining() && !pickerActive) { delay(10); break; }
      // Connected to Wi-Fi: search every 15 s so web pages stay quick. Otherwise every second.
      const uint32_t pause = pickerActive ? 300 : netStatus.staOn || netStatus.apOn ? 15000 : 1000;
      if (lastScanEnd && millis() - lastScanEnd < pause) { delay(10); break; }
      if (scanForDongle()) { lastError = ""; linkState = LINK_CONNECT; lastScanEnd = 0; evlog("Bluetooth: found %s", dongleName.c_str()); }
      else {
        lastScanEnd = millis();
        if (!pickerActive) {
          misses++;
          if (misses == 1 || misses % 10 == 0) evlog("Bluetooth: %s (search %u)", lastError.c_str(), misses);
          // Not found for a while (about 30 searches): restart Bluetooth, like a power cycle would.
          if (misses % 30 == 0) resetBluetooth("dongle not found for a while");
        }
      }
      break;
    }

    case LINK_CONNECT:
      if (connectDongle(directTry ? 5000 : 8000)) { lastError = ""; linkState = LINK_INIT;
        evlog("Bluetooth: connected to %s, service %s, rx %s, tx %s", dongleName.c_str(), usedSvc.c_str(),
              chrRx->getUUID().toString().c_str(), chrTx->getUUID().toString().c_str()); }
      else if (directTry) {
        directTry = false;
        if (directFails < 255) directFails++;
        evlog("Bluetooth: saved dongle didn't answer (%s), searching", lastError.c_str());
        dropConnection(); linkState = LINK_SCAN;     // search right away
      } else {
        evlog("Bluetooth: %s", lastError.c_str());
        dropConnection(); delay(1000); linkState = LINK_SCAN;
        if (++misses % 3 == 0) resetBluetooth("couldn't connect 3 times");
      }
      break;

    case LINK_INIT: {
      bool ready = elmInit(false);                  // quick warm start
      if (!ready && !rxHeard) elmFindVoice();        // silent: look for the channel it does answer on
      if (!ready && client && client->isConnected() && chrTx) { evlog("dongle: quick setup didn't work, full reset"); ready = elmInit(true); }
      directTry = false;
      if (ready) {
        directFails = 0;
        if (linkStyle) evlog("dongle: works when connected this way: %s", LINK_STYLES[linkStyle]);
        evlog("dongle ready, asking the car");
        misses = 0; carAnswering = false; lastReinit = millis();
        lastError = ""; failsInRow = 0;
        lastG1 = lastG2 = lastG4 = lastG61 = 0;
        runSince = millis();
        odoUnits = 0; unitsFails = 0; odoCatchFails = 0; clusterKm = 0; clusterKmFails = 0; clusterMismatch = 0;
        gearCatchFails = 0; clusterTpmsFails = 0;
        countsRead = false; countsFails = accFails = outsideFails = 0;
        lastCountsMs = millis(); lastAccMs = lastOutsideMs = 0;
        linkState = LINK_RUN;
        Serial.println("[elm] ready");
        // First dongle that works is remembered, so we never connect to a
        // stranger's dongle in a parking lot. Change it with the picker.
        if (settings.dongleMac.length() == 0) {
          settings.dongleMac = dongleAddr;
          settings.dongleName = dongleName;
          settingsSave();
          Serial.printf("[ble] remembered dongle %s '%s'\n", dongleAddr.c_str(), dongleName.c_str());
        }
        // Remember how to reach it next time without searching: its address
        // type and its serial service.
        if (settings.dongleMac.equalsIgnoreCase(dongleAddr) &&
            (settings.dongleType != targetAddr.getType() || settings.dongleSvc != usedSvc || settings.dongleStyle != linkStyle)) {
          settings.dongleType = targetAddr.getType();
          settings.dongleSvc = usedSvc;
          settings.dongleStyle = linkStyle;
          settingsSave();
        }
      } else {
        evlog("dongle didn't answer setup commands");
        if (!rxHeard) { linkStyle = (linkStyle + 1) % 4; evlog("dongle: next try connects another way (%s)", LINK_STYLES[linkStyle]); }
        dropConnection(); delay(1000); linkState = LINK_SCAN;
        if (++misses % 3 == 0) resetBluetooth("dongle setup failed 3 times");
      }
      break;
    }

    case LINK_RUN: {
      if (!client || !client->isConnected()) {
        evlog("Bluetooth: disconnected");
        dropConnection(); linkState = LINK_SCAN;
        break;
      }
      // Back off when the car does not answer (car off / LBC asleep).
      const uint32_t slow = (failsInRow >= 3) ? 5000 : 0;
      const uint32_t now = millis();
      int8_t g = -1;
      if (now - lastG1 >= POLL_G1_MS + slow)       { g = 1; lastG1 = now; }
      else if (failsInRow < 3 && now - lastG2 >= POLL_G2_MS) { g = 2; lastG2 = now; }
      else if (failsInRow < 3 && now - lastG4 >= POLL_G4_MS) { g = 4; lastG4 = now; }
      // Health block (real SOH; Hx and capacity on 2018+): 10 s after connecting, then every 10 min.
      else if (failsInRow < 3 && leaf.g1 && now - runSince > 10000 && (lastG61 == 0 || now - lastG61 >= 600000UL)) {
        g = 0x61; lastG61 = now;
      }
      if (g > 0) {
        if (g == 0x61) pollGroup(g);           // optional extra: a miss isn't a link problem
        else if (pollGroup(g)) {
          failsInRow = 0; if (lastError != "unknown G1 layout") lastError = "";
          if (!carAnswering) { carAnswering = true; evlog("car answering (%s)", genName(carGen())); netCarOn(); }
        }
        else {
          if (failsInRow < 255) failsInRow++;
          if (failsInRow == 3) { evlog("car not answering (off or asleep)"); carAnswering = false; }
          // Still no answer a minute later: the dongle may have started up
          // while the car was asleep and got stuck. Set it up again (every
          // minute for the first 10 minutes, then every 10 minutes).
          if (failsInRow >= 12 && now - lastReinit > (now - runSince < 600000UL ? 60000UL : 600000UL)) {
            lastReinit = now;
            evlog("still no answer: setting the dongle up again");
            if (!elmInit(true)) { evlog("dongle didn't answer: reconnecting"); dropConnection(); linkState = LINK_SCAN; break; }
          }
        }
      } else if (tripWantsOdometer() && failsInRow < 3) {
        readOdometer();
      } else if (tripWantsGear() && failsInRow < 3) {
        readGear();
      } else if (broadcastsReachable() && tripWantsSpeed() && failsInRow < 3) {
        readSpeed();
      } else if (tpmsDue() && failsInRow < 3) {
        readTpms();
      } else if (gidsDue() && failsInRow < 3) {
        readGids();
      } else if (vcmDue() && failsInRow < 3) {
        readVcm();
      } else {
        delay(10);
      }
      break;
    }
  }
}
