#include "evlog.h"
#include <LittleFS.h>
#include <stdarg.h>

static const char* CUR = "/events.log";
static const char* PREV = "/events.prev.log";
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

void evlogBegin() {
  if (LittleFS.exists(PREV)) LittleFS.remove(PREV);
  if (LittleFS.exists(CUR)) LittleFS.rename(CUR, PREV);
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

String evlogRead(bool previous) {
  if (!previous) flushRepeats();
  File f = LittleFS.open(previous ? PREV : CUR, "r");
  if (!f) return "";
  String s = f.readString();
  f.close();
  return s;
}
