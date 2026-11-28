#pragma once
struct MDNSC { bool begin(const char*){return true;} void end(){} void addService(const char*,const char*,int){} }; static MDNSC MDNS;
