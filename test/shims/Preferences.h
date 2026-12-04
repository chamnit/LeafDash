#pragma once
// Host-test stand-in for the ESP32 NVS key/value store (in memory).
#include "Arduino.h"
#include <map>
#include <vector>
struct Preferences {
  static std::map<std::string, std::vector<uint8_t>>& m() { static std::map<std::string, std::vector<uint8_t>> x; return x; }
  bool begin(const char*, bool) { return true; }
  void end() {}
  template <typename T> T get(const char* k, T d) { auto it = m().find(k); if (it == m().end() || it->second.size() != sizeof(T)) return d; T v; memcpy(&v, it->second.data(), sizeof(T)); return v; }
  template <typename T> void put(const char* k, T v) { std::vector<uint8_t> b(sizeof(T)); memcpy(b.data(), &v, sizeof(T)); m()[k] = b; }
  uint32_t getUInt(const char* k, uint32_t d) { return get(k, d); }      void putUInt(const char* k, uint32_t v) { put(k, v); }
  float getFloat(const char* k, float d) { return get(k, d); }           void putFloat(const char* k, float v) { put(k, v); }
  bool getBool(const char* k, bool d) { return get(k, d); }              void putBool(const char* k, bool v) { put(k, v); }
  uint8_t getUChar(const char* k, uint8_t d) { return get(k, d); }       void putUChar(const char* k, uint8_t v) { put(k, v); }
  int32_t getInt(const char* k, int32_t d) { return get(k, d); }        void putInt(const char* k, int32_t v) { put(k, v); }
  uint16_t getUShort(const char* k, uint16_t d) { return get(k, d); }    void putUShort(const char* k, uint16_t v) { put(k, v); }
  String getString(const char* k, const char* d) { auto it = m().find(k); return it == m().end() ? String(d) : String(std::string(it->second.begin(), it->second.end()).c_str()); }
  void putString(const char* k, const String& v) { m()[k] = std::vector<uint8_t>(v.c_str(), v.c_str() + v.length()); }
  size_t getBytes(const char* k, void* out, size_t n) { auto it = m().find(k); if (it == m().end()) return 0; n = std::min(n, it->second.size()); memcpy(out, it->second.data(), n); return n; }
  void putBytes(const char* k, const void* p, size_t n) { m()[k] = std::vector<uint8_t>((const uint8_t*)p, (const uint8_t*)p + n); }
};
