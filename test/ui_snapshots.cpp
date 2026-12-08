// Renders the e-paper screens with realistic values for the README
// (docs/images/screen_*.png). Build and run: make -C test snapshots
#define BOARD_CROWPANEL_213 1
#include "Arduino.h"
#define UI_TEST 1
#include "ui_epd.cpp"
#include "trip.h"
#include "net.h"
#include "storage.h"
#include "clock.h"
#include "units.h"
#include <set>
std::vector<Box> g_boxes;
Settings settings; TripLive tripLive; ChargeLive chargeLive; NetStatus netStatus;
static bool CLK=true; static String NETTXT="joining...";
bool netSetupMode(){return false;} String netShortText(){return NETTXT;}
static TripRec T[12]; static uint32_t nT=12;
uint32_t storageTripCount(){return nT;} bool storageReadTrip(uint32_t i, TripRec& r){ if(i>=nT) return false; r=T[i]; return true;} uint32_t storageReadRange(uint32_t f, TripRec* o, uint32_t n){ uint32_t g=0; while(g<n && f+g<nT){ o[g]=T[f+g]; g++; } return g; }
uint32_t storageUsedKB(){return 96;} uint32_t storageTotalKB(){return 5504;}
bool clockValid(){return CLK;} const char* clockSource(){return "phone hotspot";} uint32_t clockNow(){return 1764340000;} void settingsRequestSetup(){} void settingsSave(){}
LeafData leaf; LinkState linkState=LINK_RUN; uint8_t failsInRow=0; uint32_t lastReplyAt=0; String dongleName="OBDII", dongleAddr="aa", lastError;
SeenDevice seenDevices[MAX_SEEN]; uint8_t seenCount=0; uint32_t scanCount=0; bool pickerActive=false; void chooseDongle(const String&,const String&){}
static float SEGS[80]; static int nS=0;
int tripSegments(float* out, int max){ int n=std::min(nS,max); for(int i=0;i<n;i++) out[i]=SEGS[nS-n+i]; return n; }
uint32_t tripSegmentCount(){ return nS; } float tripSegmentMetres(){ return 402.336f; }
void settingsSwapTires(uint8_t a, uint8_t b){ std::swap(settings.tireMap[a],settings.tireMap[b]); }
void settingsResetTires(){ for(int i=0;i<4;i++) settings.tireMap[i]=i; }
static float GIDKWH=3.4f; bool netJoining(){return false;} void netRetry(){} void settingsApplyTimezone(){} void tripNew(){} void tripEnd(const char*){}
bool tripGidKwh(float& k){ k=GIDKWH; return GIDKWH>0; }
bool tripDrivingKwh(float& k){ if(!tripLive.accKnown) return false; k=(tripLive.whUsed-tripLive.whIn-tripLive.climateWh-tripLive.auxWh)/1000; return true; } float tripPackResistance(){ return 0.1f; }
bool socCurveKwhLeft(float s, float& k){ k=s*0.24f; return true; }

static int problems=0; static int shot=0;
static void snap(const char* f){ FILE*o=fopen(f,"w"); fprintf(o,"P1\n%d %d\n",W,H); for(int y=0;y<H;y++){for(int x=0;x<W;x++) fprintf(o,"%d ",cv.getPixel(x,y)?1:0); fprintf(o,"\n");} fclose(o);} static std::set<std::string> seenMsg;
static bool inside(const Box& a,const Box& c){ return a.x>=c.x && a.y>=c.y && a.x+a.w<=c.x+c.w && a.y+a.h<=c.y+c.h; }
static bool isFrame(const Box& b){ return b.s.size()>4 && b.s.compare(b.s.size()-4,4,"box]")==0; }
static bool hit(const Box& a,const Box& b){ if((isFrame(b)&&inside(a,b))||(isFrame(a)&&inside(b,a))) return false; return a.x < b.x+b.w && b.x < a.x+a.w && a.y < b.y+b.h && b.y < a.y+a.h; }
static void check(const std::string& name, Mode m){
  g_boxes.clear(); render(m);
  for(size_t i=0;i<g_boxes.size();i++){
    const Box& a=g_boxes[i];
    if(a.x<0||a.y<0||a.x+a.w>W||a.y+a.h>H){ std::string k=name+" OFF-SCREEN '"+a.s+"'"; if(seenMsg.insert(k).second){printf("%s  (x %d..%d, y %d..%d)\n",k.c_str(),a.x,a.x+a.w,a.y,a.y+a.h);problems++;} }
    for(size_t j=i+1;j<g_boxes.size();j++){ const Box& b=g_boxes[j];
      if(hit(a,b) && !(a.s=="[bar]" && (b.s=="[bar]"||b.s=="[chart base]")) && !(b.s=="[bar]" && a.s=="[chart base]")){ std::string k=name+" OVERLAP '"+a.s+"' x '"+b.s+"'"; if(seenMsg.insert(k).second){printf("%s\n",k.c_str());problems++;} } } }
}
int main(){
  settings.tempF=true; settings.cards=CARDS_ALL; settings.carUnits=ODO_MI; settings.newPackAh=79; settings.chargeScreen=true;
  settings.dongleName="OBDII"; settings.name="Sonny's Leaf"; for(int i=0;i<4;i++) settings.tireMap[i]=i;
  netStatus.apName="Sonny's Leaf"; netStatus.staOn=false; NETTXT="hotspot 172.20.10.3"; CLK=true;
  setenv("TZ","EST5EDT",1); tzset();
  auto live=[&](float kw){ leaf.g1=leaf.g2=leaf.g4=true; leaf.g1At=leaf.g2At=leaf.g4At=millis(); linkState=LINK_RUN; failsInRow=0;
    leaf.socPct=72.4; leaf.sohPct=93.4; leaf.sohLbc=93.4; leaf.hxPct=95.1; leaf.ah=73.6; leaf.v12=14.4; leaf.packV=378.2; leaf.currentA=kw*1000/378.2;
    leaf.tMin=13; leaf.tMax=15; leaf.cellMin=3905; leaf.cellMax=3930; for(int i=0;i<96;i++) leaf.cells[i]=3918+(int)(8*sin(i/5.0))-(i==36?13:0);
    leaf.gids=224; leaf.gidsAt=millis(); leaf.psi[0]=36.25; leaf.psi[1]=36.5; leaf.psi[2]=37.5; leaf.psi[3]=37.0; leaf.tpms=true; leaf.tpmsAt=millis();
    leaf.outsideC=4; leaf.outsideAt=millis(); leaf.climateW=1500; leaf.auxW=300; leaf.accAt=millis(); };
  const float dist[12]={8.4,7.2,19.4,0,28.4,6.9,4.5,19.2,28.2,28.6,0,14.7};
  for(int i=0;i<12;i++){TripRec& r=T[i]; memset(&r,0,sizeof r); r.magic=TRIP_MAGIC; r.id=40+i; r.startEpoch=1764340000-(11-i)*86400*2+i*3100;
    r.odoStartM=33000000+i*60000; r.odoEndM=r.odoStartM+(uint32_t)(dist[11-i]*1609.344f); float kwh=dist[11-i]/3.8f+0.2f;
    r.whUsed=(uint32_t)(kwh*1150); r.whIn=(uint32_t)(kwh*150); r.ah100=7360+(11-i)*3; r.hx100=9510; r.sohLbc100=9340;
    r.flags=TRIP_COMPLETE; if(dist[11-i]==0){ r.flags=TRIP_CHARGE; r.odoEndM=r.odoStartM; r.whUsed=50; r.whIn=21000; } }
  for(int i=0;i<50;i++) SEGS[nS++]=(i==31)?SEG_REGEN:(i==40)?300*1609.3f:(3.6f+0.6f*sin(i*0.45f)+0.3f*sin(i*1.7f))*1609.3f;   // bar 40: a coasting stretch, off the scale
  tripLive.active=true; tripLive.moving=true; tripLive.distanceKnown=true; tripLive.distanceM=12.4*1609.344f; tripLive.whUsed=3900; tripLive.whIn=650;
  tripLive.climateWh=420; tripLive.auxWh=300; tripLive.accKnown=true; tripLive.startMs=0; tripLive.socStart=84.1; tripLive.speedKmh=56; tripLive.speedAt=millis();
  for(long i=0;i<144000;i++) millis();   // the screen clock: about 24 minutes into the drive
  lastReplyAt=millis();
  live(18.2);
  uint8_t d6[6]={M_KWH,M_SOC,M_SOH,M_HX,M_TEMP,M_TIRES}; memcpy(settings.slots,d6,6);
  struct { Page p; const char* f; } pages[]={{PAGE_MAIN,"main"},{PAGE_TRIP,"trip"},{PAGE_EFF,"efficiency"},{PAGE_DETAIL,"battery"},{PAGE_CELLS,"cells"},{PAGE_TIRES,"tires"},{PAGE_TRIPS,"recent"},{PAGE_TREND,"trend"},{PAGE_LINK,"link"}};
  for(auto& pg:pages){ live(18.2); page=pg.p; render(MODE_DATA); char f[64]; snprintf(f,64,"screen_%s.pbm",pg.f); snap(f); }
  { uint8_t a[6]={M_KWH,M_TRIPDIST,M_TIME,M_DATE,M_TRIPKWH,M_SPEED}; memcpy(settings.slots,a,6); live(18.2); page=PAGE_MAIN; render(MODE_DATA); snap("screen_main_trip.pbm"); memcpy(settings.slots,d6,6); }
  tripLive.moving=false; tripLive.savedInPark=true; live(0.4); render(MODE_SAVED); snap("screen_saved.pbm");
  chargeLive.active=true; chargeLive.kw=6.4; chargeLive.whAdded=8200; chargeLive.socStart=41; live(-6.4); render(MODE_CHARGE); snap("screen_charging.pbm");
  menu=MENU_MAIN; menuSel=1; render(MODE_MENU); snap("screen_menu.pbm"); menu=MENU_NONE;
  printf("snapshots written\n");
}
