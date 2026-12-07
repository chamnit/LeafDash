#include "evlog.h"
#include <LittleFS.h>
#include <stdarg.h>

// This power-on and the three before it. A drive's log used to be lost after
// two power-ons at home (e.g. plugging LeafDash in indoors to read trips).
static const char* LOGS[EVLOG_KEEP] = { "/events.log", "/events.prev.log", "/events.2.log", "/events.3.log" };
static const char* CUR = LOGS[0];
static bool ready = false, full = false;
static size_t written = 0;
static char lastMsg[96] = "";
static uint16_t repeats = 0;
static uint32_t lastAt = 0;

static void writeLine(const char* line) {
  if (!ready || full) return;
  File f = LittleFS.open(CUR, "a");
  if (!f) return;
  const size_t n = strlen(line);
  if (written + n + 40 > EVLOG_MAX) { f.print("(log full)\n"); full = true; }
  else { f.print(line); written += n; }
  f.close();
}

// "m:ss" since power-on.
static void stamp(char* b, size_t n, uint32_t ms) {
  const uint32_t s = ms / 1000;
  snprintf(b, n, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

static void flushRepeats() {
  if (repeats == 0) return;
  char t[16], line[64];
  stamp(t, sizeof t, lastAt);
  snprintf(line, sizeof line, "%s   ...same again x%u\n", t, repeats);
  writeLine(line);
  repeats = 0;
}

// A power-on that logged next to nothing (a restart for flashing or reading
// the flash over USB lasts about a second) isn't kept: it would push the
// log of a real drive out of the four kept.
static bool worthKeeping(const char* path) {
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  int lines = 0;
  while (f.available() && lines < 3) if (f.read() == '\n') lines++;
  f.close();
  return lines >= 3;
}

void evlogBegin() {
  if (LittleFS.exists(CUR) && !worthKeeping(CUR)) {
    LittleFS.remove(CUR);                 // start over in its place; the older logs stay where they are
  } else {
    if (LittleFS.exists(LOGS[EVLOG_KEEP - 1])) LittleFS.remove(LOGS[EVLOG_KEEP - 1]);
    for (int i = EVLOG_KEEP - 1; i > 0; i--)
      if (LittleFS.exists(LOGS[i - 1])) LittleFS.rename(LOGS[i - 1], LOGS[i]);
  }
  ready = true;
  written = 0;
  full = false;
}

void evlog(const char* fmt, ...) {
  char msg[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  const uint32_t now = millis();
  Serial.printf("[event] %s\n", msg);
  if (strcmp(msg, lastMsg) == 0) { repeats++; lastAt = now; return; }   // same as last time: just count it
  flushRepeats();
  char t[16], line[120];
  stamp(t, sizeof t, now);
  snprintf(line, sizeof line, "%s  %s\n", t, msg);
  writeLine(line);
  strncpy(lastMsg, msg, sizeof lastMsg - 1);
  lastMsg[sizeof lastMsg - 1] = 0;
  lastAt = now;
}

String evlogRead(int age) {
  if (age < 0 || age >= EVLOG_KEEP) return "";
  if (age == 0) flushRepeats();
  File f = LittleFS.open(LOGS[age], "r");
  if (!f) return "";
  String s = f.readString();
  f.close();
  return s;
}
