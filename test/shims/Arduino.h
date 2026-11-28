#pragma once
#include <string>
#include <map>
#include <vector>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <algorithm>
#define PROGMEM
extern uint32_t g_ms;
inline uint32_t millis(){ return g_ms; }
inline void delay(uint32_t d){ g_ms+=d; }
// Enough of Arduino's String for the firmware sources to compile and run.
struct String {
  std::string s;
  String() {} String(const char* c):s(c?c:""){} String(const std::string& x):s(x){} String(char c):s(1,c){}
  String(int v){s=std::to_string(v);} String(unsigned v){s=std::to_string(v);} String(long v){s=std::to_string(v);} String(unsigned long v){s=std::to_string(v);}
  String(long long v){s=std::to_string(v);} String(unsigned long long v){s=std::to_string(v);} String(unsigned short v){s=std::to_string(v);} String(unsigned char v){s=std::to_string(v);}
  String(float f,int d=2){char b[48];snprintf(b,48,"%.*f",d,f);s=b;}
  String(double f,int d=2){char b[48];snprintf(b,48,"%.*f",d,f);s=b;}
  size_t length() const {return s.size();}
  const char* c_str() const {return s.c_str();}
  const char* begin() const {return s.data();} const char* end() const {return s.data()+s.size();}
  String substring(int a) const {return a>=(int)s.size()?String():String(s.substr(a));}
  String substring(int a,int b) const {if(b>(int)s.size())b=s.size(); return a>=b?String():String(s.substr(a,b-a));}
  friend String operator+(const String& a,const String& b){return String(a.s+b.s);}
  friend String operator+(const String& a,const char* b){return String(a.s+b);}
  friend String operator+(const char* a,const String& b){return String(std::string(a)+b.s);}
  friend String operator+(const String& a,char c){return String(a.s+c);}
  bool operator==(const String& o) const {return s==o.s;} bool operator==(const char* o) const {return s==o;}
  bool operator!=(const String& o) const {return s!=o.s;} bool operator!=(const char* o) const {return s!=o;}
  bool operator<(const String& o) const {return s<o.s;}
  String& operator+=(const String& o){s+=o.s;return *this;}
  String& operator+=(const char* o){s+=o;return *this;}
  String& operator+=(char c){s+=c;return *this;}
  char operator[](size_t i) const {return i<s.size()?s[i]:0;}
  char& operator[](size_t i){return s[i];}
  int indexOf(char c,unsigned from=0) const {auto p=s.find(c,from);return p==std::string::npos?-1:(int)p;}
  int indexOf(const String& c,unsigned from=0) const {auto p=s.find(c.s,from);return p==std::string::npos?-1:(int)p;}
  int lastIndexOf(char c) const {auto p=s.rfind(c);return p==std::string::npos?-1:(int)p;}
  int lastIndexOf(const String& c) const {auto p=s.rfind(c.s);return p==std::string::npos?-1:(int)p;}
  void replace(const String& a,const String& b){if(a.s.empty())return;size_t p=0;while((p=s.find(a.s,p))!=std::string::npos){s.replace(p,a.s.size(),b.s);p+=b.s.size();}}
  void remove(size_t i){if(i<s.size())s.erase(i);} void remove(size_t i,size_t n){if(i<s.size())s.erase(i,n);}
  bool startsWith(const String& p) const {return s.rfind(p.s,0)==0;}
  bool endsWith(const String& p) const {return s.size()>=p.s.size()&&s.compare(s.size()-p.s.size(),p.s.size(),p.s)==0;}
  bool equalsIgnoreCase(const String& o) const {if(s.size()!=o.s.size())return false;for(size_t i=0;i<s.size();i++)if(tolower(s[i])!=tolower(o.s[i]))return false;return true;}
  void toUpperCase(){for(auto&c:s)c=toupper(c);} void toLowerCase(){for(auto&c:s)c=tolower(c);}
  long toInt() const {return atol(s.c_str());} float toFloat() const {return (float)atof(s.c_str());}
  void trim(){size_t a=s.find_first_not_of(" \r\n\t");size_t b=s.find_last_not_of(" \r\n\t");s=a==std::string::npos?"":s.substr(a,b-a+1);}
  void reserve(size_t n){s.reserve(n);}
  bool concat(const String& o){s+=o.s;return true;}
};
#define F(x) (x)
#define FPSTR(x) (x)
// Serial goes to stdout; set LEAFDASH_QUIET=1 in the environment to silence it.
struct SerialT {
  bool quiet() { static int q = getenv("LEAFDASH_QUIET") ? 1 : 0; return q; }
  void begin(unsigned long) {}
  template<class...A> void printf(const char* f,A...a){ if(!quiet()) ::printf(f,a...); }
  void println(const char* s=""){ if(!quiet()) ::puts(s); } void println(const String& s){ println(s.c_str()); }
  void print(const char* s){ if(!quiet()) ::fputs(s,stdout); } void print(const String& s){ print(s.c_str()); }
};
// ESP-specific bits the sources touch.
struct EspShim { uint64_t getEfuseMac(){return 0x123456789ABCull;} void restart(){ exit(0); } uint32_t getFreeHeap(){return 200000;} };
static EspShim ESP;
inline void configTime(long, int, const char*, const char* = nullptr, const char* = nullptr) {}
inline void yield() {}
static SerialT Serial;
#include <sys/time.h>
extern time_t g_epoch_base; extern bool g_epoch_set;
inline time_t sim_time(time_t* t){ time_t v = g_epoch_set ? g_epoch_base + (time_t)(g_ms/1000) : (time_t)(g_ms/1000); if(t)*t=v; return v; }
inline int sim_settimeofday(const struct timeval* tv, const void*){ g_epoch_base = tv->tv_sec - (time_t)(g_ms/1000); g_epoch_set = true; return 0; }
#define time(x) sim_time(x)
#define settimeofday(a,b) sim_settimeofday(a,b)
