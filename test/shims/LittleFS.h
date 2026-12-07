#pragma once
#include "Arduino.h"
#include <memory>
struct MemFS { std::map<std::string,std::vector<uint8_t>> files; int writes=0; };
extern MemFS g_fs;
class File {
public:
  std::string path; size_t pos=0; bool valid=false; bool isDir=false; std::vector<std::string> list; size_t li=0; std::string nm;
  explicit operator bool() const {return valid;}
  size_t size(){return g_fs.files[path].size();}
  bool seek(size_t p){ if(p>size()) return false; pos=p; return true;}
  size_t read(uint8_t* b,size_t n){auto&v=g_fs.files[path]; size_t k=std::min(n,v.size()-std::min(pos,v.size())); memcpy(b,v.data()+pos,k); pos+=k; return k;}
  size_t write(const uint8_t* b,size_t n){ if(path=="/trips.bin") g_fs.writes++;auto&v=g_fs.files[path]; if(pos+n>v.size()) v.resize(pos+n); memcpy(v.data()+pos,b,n); pos+=n; return n;}
  size_t print(const String& t){return write((const uint8_t*)t.c_str(),t.length());}
  size_t print(const char* t){return write((const uint8_t*)t,strlen(t));}
  String readString(){auto&v=g_fs.files[path]; std::string r(v.begin()+std::min(pos,v.size()),v.end()); pos=v.size(); return String(r);}
  int available(){return (int)(size()-std::min(pos,size()));} int read(){uint8_t c; return read(&c,1)==1?c:-1;}
  void close(){}
  const char* name(){return nm.c_str();}
  File openNextFile(){File f; if(li<list.size()){f.valid=true; f.path=list[li]; f.nm=list[li].substr(list[li].rfind('/')+1); li++;} return f;}
};
struct LittleFSClass {
  bool begin(bool){return true;}
  bool exists(const char* p){return g_fs.files.count(p) || std::string(p)=="/d";}
  bool mkdir(const char*){return true;}
  File open(const String& p,const char* mode="r"){return open(p.c_str(),mode);}
  File open(const char* p,const char* mode="r"){File f; f.path=p;
    if(std::string(p)=="/d"){f.valid=true;f.isDir=true;for(auto&kv:g_fs.files) if(kv.first.rfind("/d/",0)==0) f.list.push_back(kv.first);return f;}
    std::string m(mode); bool ex=g_fs.files.count(p);
    if(m=="r"||m=="r+"){ if(!ex) return f; } else if(m=="a"){ if(!ex) g_fs.files[p]; f.pos=g_fs.files[p].size(); } else g_fs.files[p].clear();
    f.valid=true; return f;}
  bool remove(const String& p){return g_fs.files.erase(p.s)>0;}
  bool rename(const char* a,const char* b){g_fs.files[b]=g_fs.files[a];g_fs.files.erase(a);return true;}
  bool remove(const char* p){return g_fs.files.erase(p)>0;}
  size_t usedBytes(){size_t t=0;for(auto&kv:g_fs.files)t+=kv.second.size();return t;}
  size_t totalBytes(){return 5500*1024;}
};
static LittleFSClass LittleFS;
