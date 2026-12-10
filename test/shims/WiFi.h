#pragma once
#include "Arduino.h"
typedef int wl_status_t; enum { WL_CONNECTED=3, WL_CONNECT_FAILED=4, WL_NO_SSID_AVAIL=1, WL_DISCONNECTED=6 }; enum { WIFI_OFF, WIFI_STA, WIFI_AP, WIFI_AP_STA }; enum { WIFI_SCAN_RUNNING=-1, WIFI_SCAN_FAILED=-2 };
typedef int arduino_event_id_t; enum { ARDUINO_EVENT_WIFI_STA_DISCONNECTED = 1 };
struct arduino_event_info_t { struct { uint8_t reason; } wifi_sta_disconnected; };
struct IPAddress { IPAddress(){} IPAddress(uint8_t,uint8_t,uint8_t,uint8_t){} String toString() const { return String("1.2.3.4"); } };
struct WiFiClient { bool connect(const IPAddress&, uint16_t, int32_t=0){return false;} size_t print(const char*){return 0;} int available(){return 0;} bool connected(){return false;} String readStringUntil(char){return String("");} void stop(){} void setTimeout(uint32_t){} };
struct WiFiC { int getMode(){return 0;} void mode(int){} void softAP(const char*, const char* =nullptr){} IPAddress softAPIP(){return {};} IPAddress localIP(){return {};}
 void begin(const char*,const char*){} void begin(const char*,const char*,int32_t,const uint8_t*){} uint8_t* BSSID(){static uint8_t b[6];return b;} int32_t channel(){return 1;} wl_status_t status(){return 0;} void disconnect(bool=false){} void softAPdisconnect(bool){} int scanNetworks(bool=false){return 0;} int scanComplete(){return 0;}
 void scanDelete(){} String SSID(int){return "";} String SSID(){return "";} int RSSI(int){return 0;} void setHostname(const char*){} bool setSleep(bool){return true;}
 template <class F> void onEvent(F, arduino_event_id_t) {} };
static WiFiC WiFi;
