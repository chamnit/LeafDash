#pragma once
#include <string>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <algorithm>
typedef bool boolean;
#define PROGMEM
#define pgm_read_byte(a) (*(const uint8_t*)(a))
#define pgm_read_word(a) (*(const uint16_t*)(a))
#define pgm_read_dword(a) (*(const uint32_t*)(a))
#define pgm_read_pointer(a) (*(void* const*)(a))
#define HIGH 1
#define LOW 0
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define MSBFIRST 1
#define SPI_MODE0 0
#define F(x) x
class __FlashStringHelper;
inline uint32_t millis(){ static uint32_t t=100000; return t+=10; }
inline void delay(uint32_t){}
inline void pinMode(int,int){}
inline void digitalWrite(int,int){}
inline int digitalRead(int){return HIGH;}
struct String {
  std::string s;
  String() {} String(const char* c):s(c){} String(const std::string& x):s(x){}
  String(int v){s=std::to_string(v);} String(unsigned v){s=std::to_string(v);} String(long v){s=std::to_string(v);} String(unsigned long v){s=std::to_string(v);}
  String(float f,int d){char b[32];snprintf(b,32,"%.*f",d,f);s=b;}
  size_t length() const {return s.size();}
  String substring(int a,int b) const {return String(s.substr(a,b-a));}
  const char* c_str() const {return s.c_str();}
  bool operator!=(const char* o) const {return s!=o;}
  void trim(){while(!s.empty()&&isspace((unsigned char)s.back()))s.pop_back();while(!s.empty()&&isspace((unsigned char)s[0]))s.erase(0,1);}
  char operator[](size_t i) const { return s[i]; }
  void remove(size_t i){ if(i<s.size()) s.erase(i); }
  float toFloat() const {return (float)atof(s.c_str());}
  int indexOf(char c) const {auto p=s.find(c);return p==std::string::npos?-1:(int)p;}
  void toUpperCase(){for(auto& c:s)c=toupper(c);}
  bool startsWith(const char* p) const {return s.rfind(p,0)==0;}
  bool operator==(const char* o) const {return s==o;}
  int indexOf(const char* c) const {auto p=s.find(c);return p==std::string::npos?-1:(int)p;}
  String& operator+=(const String& o){s+=o.s;return *this;}
  bool equalsIgnoreCase(const String& o) const {if(o.s.size()!=s.size())return false;for(size_t i=0;i<s.size();i++)if(tolower(s[i])!=tolower(o.s[i]))return false;return true;}
  friend String operator+(const String& a,const String& b){return String(a.s+b.s);}
  friend String operator+(const String& a,const char* b){return String(a.s+b);}
  friend String operator+(const char* a,const String& b){return String(std::string(a)+b.s);}
};
class Print { public:
  virtual size_t write(uint8_t)=0;
  virtual size_t write(const uint8_t* b,size_t n){size_t r=0;while(n--)r+=write(*b++);return r;}
  size_t write(const char* s){return write((const uint8_t*)s,strlen(s));}
  size_t print(const char* s){return write(s);} size_t print(const String& s){return write(s.c_str());}
  size_t print(char c){return write((uint8_t)c);}
  virtual ~Print(){}
};
struct SerialT { template<class...A> void printf(const char* f,A...a){::printf(f,a...);} } ;
static SerialT Serial;
#define radians(d) ((d)*0.017453292519943295f)
struct EspShim { void restart(){} uint32_t getFreeHeap(){return 214000;} }; static EspShim ESP;
