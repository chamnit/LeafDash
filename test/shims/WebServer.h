#pragma once
#include "Arduino.h"
#include <functional>
enum { HTTP_GET, HTTP_POST }; static const int CONTENT_LENGTH_UNKNOWN = -1;
struct WebServer { WebServer(int){} void on(const char*, int, std::function<void()>){} void onNotFound(std::function<void()>){} void begin(){} void stop(){} void handleClient(){}
 String arg(const char*){return "";} String arg(const String&){return "";} bool hasArg(const char*){return false;} bool hasArg(const String&){return false;} String hostHeader(){return "";} String header(const char*){return "";} void collectHeaders(const char**, size_t){}
 void send(int,const char*,const char*){} void send(int,const char*,const String&){} void send_P(int,const char*,const char*){} void sendHeader(const char*,const String&,bool=false){} void setContentLength(int){} void sendContent(const String&){} };
