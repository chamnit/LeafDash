// Trip distance simulation: drives made-up trips (city with lights, highway,
// short errands, random mixes) through the real trip.cpp, feeding it odometer
// readings every 3 s, battery power and (in the second half) a wheel-speed
// signal with an unknown scale, and compares the logged distance with the truth.
// Build and run: make -C test sim
#define BOARD_CROWPANEL_213 1
#include "Arduino.h"
uint32_t g_ms = 1000; time_t g_epoch_base=0; bool g_epoch_set=false;
#include "LittleFS.h"
MemFS g_fs;
#include "shared.h"
#include "settings.h"
#include "storage.h"
#include "trip.h"
#include "clock.h"
#include "units.h"
#include "evlog.h"
void evlog(const char*,...){}
void settingsSave(){}
LeafData leaf; LinkState linkState = LINK_RUN; uint8_t failsInRow = 0; uint32_t lastReplyAt = 0;
String dongleName, dongleAddr, lastError; Settings settings;
// One drive: list of (seconds, mph). mph 0 = stopped at a light in Drive. Heater 1.5 kW throughout.
struct Leg{int s; double mph;};
static bool quiet=false; static bool SPD=false; static int lossPct=0; static double lastErr,lastOdoErr;
static double drive(double odo0, std::vector<Leg> legs, bool accOn){
  double odo=odo0, truth=0; leaf.socPct=80;
  auto step=[&](bool mv,double mph){
    g_ms+=1000; leaf.g1=leaf.g2=leaf.g4=true; leaf.g1At=leaf.g2At=leaf.g4At=g_ms; leaf.packV=370;
    double kw = 1.5 + (mph>0 ? 3+mph*mph/400.0 : 0);
    if(accOn){ leaf.climateW=1500; leaf.auxW=0; leaf.accAt=g_ms; }
    leaf.currentA=kw*1000/370; double d=mv?mph/3600:0; odo+=d; truth+=d; failsInRow=0; tripUpdate();
    if(tripWantsOdometer()) tripOdometer(true,(uint32_t)odo,ODO_MI);
    if(tripWantsGear()) tripGear(mv?GEAR_DRIVE:GEAR_PARK);
    if(SPD && tripWantsSpeed()){ bool ok=rand()%100>=lossPct; tripSpeed(ok, (float)(mv? mph*1.609344*92*(1+((rand()%100)-50)/5000.0):0)); }
  };
  for(int i=0;i<3;i++) step(false,0);
  for(auto& l:legs) for(int i=0;i<l.s;i++) step(true,l.mph);
  for(int i=0;i<8;i++) step(false,0);   // Park, final odometer
  // end trip: car silent
  leaf.g1=false; for(int i=0;i<60;i++){ g_ms+=1000; failsInRow=5; tripUpdate(); }
  TripRec r; storageReadTrip(storageTripCount()-1,r); uint32_t m=0; tripMetres(r,m);
  if(!quiet)printf("  true %.2f mi, odometer alone %d mi, estimate %.2f mi (error %+.2f)\n", truth,(int)odo-(int)odo0, m/1609.344, m/1609.344-truth);
  lastErr=m/1609.344-truth; lastOdoErr=((int)odo-(int)odo0)-truth;
  return odo;
}
int main(){
  LittleFS.begin(true); settings.newPackAh=79; settings.carUnits=ODO_MI;
  clockBegin(); storageBegin(); clockSet(1764100000,"NTP"); tripBegin();
  double o=20000.62;
  puts("city 8 mi with lights:"); o=drive(o,{{120,30},{60,0},{300,35},{45,0},{240,40},{90,0},{200,25},{30,0}},true);
  puts("highway 15 mi:"); o=drive(o+0.3,{{60,30},{780,65},{60,30},{40,0}},true);
  puts("another city trip, 5 mi:"); o=drive(o+0.5,{{90,28},{40,0},{400,38},{60,0},{100,25}},true);
  puts("short 0.7 mi:"); o=drive(o+0.45,{{40,30},{30,0},{40,30}},true);
  puts("1.6 mi errand:"); o=drive(o+0.1,{{100,30},{60,0},{100,28}},true);
  srand(7); quiet=true; double se=0,so=0,mx=0; int N=60;
  for(int k=0;k<N;k++){ std::vector<Leg> L; int legs=1+rand()%7; for(int j=0;j<legs;j++){ L.push_back({20+rand()%400, (double)(rand()%3==0?0:20+rand()%50)}); }
    if(L.back().mph==0) L.push_back({30,25});
    o=drive(o+(rand()%100)/100.0,L,true); se+=lastErr*lastErr; so+=lastOdoErr*lastOdoErr; if(fabs(lastErr)>mx)mx=fabs(lastErr);}
  printf("60 random trips: typical error %.2f mi (odometer alone %.2f), worst %.2f\n",sqrt(se/N),sqrt(so/N),mx); quiet=false;
  puts("--- with wheel speed (0x284) ---"); SPD=true;
  puts("calibration drive:"); o=drive(o+0.3,{{60,30},{600,55},{60,0},{100,30}},true);
  printf("  learned scale %.3g\n", settings.speedK);
  puts("short 0.7 mi:"); o=drive(o+0.45,{{40,30},{30,0},{40,30}},true);
  puts("1.6 mi errand:"); o=drive(o+0.1,{{100,30},{60,0},{100,28}},true);
  puts("city 8 mi with lights:"); o=drive(o+0.2,{{120,30},{60,0},{300,35},{45,0},{240,40},{90,0},{200,25},{30,0}},true);
  srand(9); quiet=true; se=0;so=0;mx=0;
  for(int k=0;k<N;k++){ std::vector<Leg> L; int legs=1+rand()%7; for(int j=0;j<legs;j++){ L.push_back({20+rand()%400, (double)(rand()%3==0?0:20+rand()%50)}); }
    if(L.back().mph==0) L.push_back({30,25});
    o=drive(o+(rand()%100)/100.0,L,true); se+=lastErr*lastErr; so+=lastOdoErr*lastOdoErr; if(fabs(lastErr)>mx)mx=fabs(lastErr);}
  printf("60 random trips with wheel speed: typical error %.3f mi (odometer alone %.2f), worst %.2f\n",sqrt(se/N),sqrt(so/N),mx);
  lossPct=30; se=0;so=0;mx=0;
  for(int k=0;k<N;k++){ std::vector<Leg> L; int legs=1+rand()%7; for(int j=0;j<legs;j++){ L.push_back({20+rand()%400, (double)(rand()%3==0?0:20+rand()%50)}); }
    if(L.back().mph==0) L.push_back({30,25});
    o=drive(o+(rand()%100)/100.0,L,true); se+=lastErr*lastErr; so+=lastOdoErr*lastOdoErr; if(fabs(lastErr)>mx)mx=fabs(lastErr);}
  printf("same, 30%% of speed readings missed: typical %.3f mi, worst %.2f\n",sqrt(se/N),mx); quiet=false; lossPct=0; SPD=false;
  puts("city, no accessory readings (stops count as rolling):"); o=drive(o+0.77,{{120,30},{60,0},{300,35},{45,0},{240,40},{90,0},{200,25},{30,0}},false);
}
