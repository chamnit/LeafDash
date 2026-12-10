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
#include "soccurve.h"
#include "metrics.h"
#include <functional>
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

// Energy counting: one trip of n seconds; f(t, kw, g1, g2, mv) sets this
// second's power, whether group 1 / group 2 arrived, and whether in Drive.
// Returns the trip's saved record (as last written: no clean end unless asked).
static TripRec energyTrip(int n, std::function<void(int,double&,bool&,bool&,bool&)> f, double& trueOut, double& trueIn, bool end=true){
  // SOC carries on from the last drive
  trueOut=trueIn=0; if(leaf.socPct<=0) leaf.socPct=80; leaf.packV=370; leaf.accAt=0; leaf.g1=leaf.g2=true; leaf.g1At=leaf.g2At=g_ms;
  for(int t=0;t<n;t++){
    g_ms+=1000; double kw=0; bool g1=true,g2=true,mv=true; f(t,kw,g1,g2,mv);
    if(kw>0) trueOut+=kw*1000/3600; else trueIn+=-kw*1000/3600;
    if(g2) leaf.g2At=g_ms;
    if(g1){ leaf.g1At=g_ms; leaf.currentA=kw*1000/370; }
    failsInRow=0; tripUpdate();
    if(tripWantsOdometer()) tripOdometer(true,30000+t/60,ODO_MI);
    if(tripWantsGear()) tripGear(mv?GEAR_DRIVE:GEAR_PARK);
  }
  if(end){ leaf.g1=false; for(int i=0;i<60;i++){ g_ms+=1000; failsInRow=5; tripUpdate(); } leaf.g1=true; }
  TripRec r; storageReadTrip(storageTripCount()-1,r); return r;
}
static int bad=0;
static void expect(const char* what, double got, double want, double tolPct){
  const bool ok=fabs(got-want)<=want*tolPct/100+1; if(!ok) bad++;
  printf("  %s: %.0f Wh (expected %.0f) %s\n", what, got, want, ok?"ok":"WRONG");
}
int main(){
  LittleFS.begin(true); settings.newPackAh=79; settings.carUnits=ODO_MI;
  clockBegin(); storageBegin(); socCurveBegin(); clockSet(1764100000,"NTP"); tripBegin();
  double o=20000.62;
  puts("city 8 mi with lights:"); o=drive(o,{{120,30},{60,0},{300,35},{45,0},{240,40},{90,0},{200,25},{30,0}},true);
  puts("highway 15 mi:"); o=drive(o+0.3,{{60,30},{780,65},{60,30},{40,0}},true);
  { // efficiency bars: one per 0.25 mi; at 65 mph this model uses 15.06 kW = 4.32 mi/kWh
    float v[SEG_MAX]; int n=tripSegments(v,SEG_MAX); int near=0;
    for(int i=0;i<n;i++){ double e=v[i]/1609.344; if(fabs(e-4.32)<0.25*4.32) near++; }
    printf("  efficiency bars: %d of 0.25 mi (%.0f expected), %d within 25%% of the true 4.3 mi/kWh %s\n", n, 15.0/0.25, near, (n>=55&&n<=62&&near>=n*0.8)?"ok":"WRONG");
  }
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
  puts("--- energy counting ---");
  double to,ti; TripRec r;
  r=energyTrip(600,[](int t,double& kw,bool&,bool& g2,bool&){ kw=20; g2=(t%5==0)&&!(t>200&&t<290); },to,ti);
  expect("20 kW for 10 min, pack voltage missing for 90 s", r.whUsed, to, 2);
  r=energyTrip(600,[](int t,double& kw,bool& g1,bool&,bool&){ kw=15+5*sin(t/30.0); g1=!(t>100&&t<220)||t%12==0; },to,ti);
  expect("readings 12 s apart for 2 min", r.whUsed, to, 2);
  r=energyTrip(600,[](int t,double& kw,bool&,bool&,bool&){ kw=(t%2)?12:-8; },to,ti);
  expect("power swinging out/regen every second: out", r.whUsed, to, 3);
  expect("power swinging out/regen every second: regen", r.whIn, ti, 3);
  puts("switched off in Drive after a stop:");
  r=energyTrip(400,[](int t,double& kw,bool&,bool&,bool& mv){ mv=true; kw = t<300 ? 18 : 0.4; },to,ti,false);
  printf("  last save covers %u s of the 400 s trip (stop began at 300 s) %s\n",(unsigned)r.durationS, r.durationS>=301?"ok":"WRONG");
  if(r.durationS<300) bad++;
  tripEnd();
  puts("efficiency since charge:");
  { // three finished drives: 10 mi at 4 mi/kWh, a charge (SOC up 30%), then 8 mi at 3.5 and 4 mi at 2.5
    auto add=[&](double mi,double kwh,int soc0,int soc1,uint16_t g0,uint16_t g1){ TripRec r; memset(&r,0,sizeof r); r.odoStartM=50000000; r.odoEndM=r.odoStartM+(uint32_t)(mi*1609.344);
      r.whUsed=(uint32_t)(kwh*1100); r.whIn=(uint32_t)(kwh*100); r.socStart=soc0*100; r.socEnd=soc1*100; r.gidStart=g0; r.gidEnd=g1; r.flags=TRIP_COMPLETE; r.durationS=600; uint32_t i=storageNewTrip(r); storageWriteTrip(i,r); };
    add(10,10/4.0,60,52,200,170); add(8,8/3.5,82,75,290,262); add(4,4/2.5,75,70,262,244);
    float e,m; bool ok=chargeEfficiency(e,m); double want=12/(8/3.5+4/2.5);
    printf("  %.2f mi/kWh over %.1f mi (expected %.2f over 12.0) %s\n", ok?e/1609.344:0, ok?m/1609.344:0, want, ok&&fabs(e/1609.344-want)<0.02&&fabs(m/1609.344-12)<0.05?"ok":"WRONG");
    if(!(ok&&fabs(e/1609.344-want)<0.02)) bad++;
  }
  puts("saving while driving (no battery: power can go at any moment):");
  { double to2,ti2; TripRec r;
    // 4 min of steady driving, never stopping, power cut without Park: the last backup is at most a minute old
    r=energyTrip(240,[](int,double& kw,bool&,bool&,bool& mv){ mv=true; kw=15; },to2,ti2,false);
    printf("  power cut after 240 s of driving: saved up to %u s %s\n",(unsigned)r.durationS, r.durationS>=175?"ok":"WRONG");
    if(r.durationS<175) bad++;
    tripEnd();
    // 100 s of driving, then the dongle link drops: saved at that moment
    r=energyTrip(100,[](int,double& kw,bool&,bool&,bool& mv){ mv=true; kw=15; },to2,ti2,false);
    g_ms+=1000; failsInRow=5; tripUpdate(); failsInRow=0;
    storageReadTrip(storageTripCount()-1,r);
    printf("  link lost after 100 s: saved up to %u s %s\n",(unsigned)r.durationS, r.durationS>=99?"ok":"WRONG");
    if(r.durationS<99) bad++;
    leaf.g1=false; for(int i=0;i<60;i++){ g_ms+=1000; failsInRow=5; tripUpdate(); } leaf.g1=true; failsInRow=0;
  }
  puts("measured SOC curve (true Wh per 1% = 300 - 1.5 x SOC: less near full; 22.5 kWh in all):");
  { double to4,ti4; socCurveReset(); leaf.ah=60;
    auto e=[](double soc){ return 300-1.5*soc; };
    leaf.socPct=98;
    for(int trip=0;trip<40 && leaf.socPct>22;trip++){            // drive it down from 98% to about 20%, a commute at a time
      energyTrip(600,[&](int,double& kw,bool&,bool&,bool& mv){ mv=true; kw=15; leaf.socPct -= (15000.0/3600)/e(leaf.socPct); },to4,ti4);
    }
    float w,a,c; socCurveStep(90,w,a,c); const double w90=e(90.5);
    printf("  90-91%%: %.0f Wh per 1%% (true %.0f) %s\n", w, w90, fabs(w-w90)<0.05*w90?"ok":"WRONG");
    if(fabs(w-w90)>=0.05*w90) bad++;
    socCurveStep(30,w,a,c); const double w30=e(30.5);
    printf("  30-31%%: %.0f Wh per 1%% (true %.0f) %s\n", w, w30, fabs(w-w30)<0.05*w30?"ok":"WRONG");
    if(fabs(w-w30)>=0.05*w30) bad++;
    // Below the measured range (under 21%), each 1% counts as the car's own
    // average: live capacity if the car answers, else the last trip's. The
    // true curve keeps rising down there, so the totals come out a little low.
    double meas=0; for(int k=21;k<100;k++) meas+=e(k+0.5);
    double below=0; for(int k=0;k<21;k++) below+=e(k+0.5);
    for (float carAhNow : {0.0f, 60.8f}) {
      leaf.ah=carAhNow;
      const double perPct=(carAhNow>0?carAhNow:60.0)/100*370;        // car off: the trips saved 60 Ah
      float kwh,ah; const bool ok=socCurveCapacity(kwh,ah);
      const double want=(meas+21*perPct)/1000;
      printf("  capacity, car %s: %.2f kWh from %d of 100 steps (expected %.2f; true 22.50) %s\n", carAhNow>0?"on (60.8 Ah)":"off (last trip 60 Ah)",
             ok?kwh:0, socCurveCoverage(), want, ok&&fabs(kwh-want)<0.02*want?"ok":"WRONG");
      if(!(ok&&fabs(kwh-want)<0.02*want)) bad++;
    }
    float left; socCurveKwhLeft(50,left); double tl=0; for(int k=21;k<50;k++) tl+=e(k+0.5);
    const double wantLeft=(tl+21*0.608*370)/1000, trueLeft=(tl+below)/1000;
    printf("  energy left at 50%%: %.2f kWh (expected %.2f; true %.2f; the SOC x capacity would say %.2f) %s\n", left, wantLeft, trueLeft, 0.5*22.5,
           fabs(left-wantLeft)<0.03*wantLeft?"ok":"WRONG");
    if(fabs(left-wantLeft)>=0.03*wantLeft) bad++;
    leaf.ah=0;
    // The same drives, seen only as trip records (one total per drive): the first fit per 10% band
    socCurveFitFromTrips(); float f9=0,f3=0; socCurveFitted(95,f9); socCurveFitted(35,f3);
    printf("  fit from %d trip records: 90-100%% %.0f Wh per 1%% (true %.0f), 30-40%% %.0f (true %.0f) %s\n", socCurveFitDrives(), f9, e(95), f3, e(35),
           fabs(f9-e(95))<0.08*e(95)&&fabs(f3-e(35))<0.08*e(35)?"ok":"WRONG");
    if(!(fabs(f9-e(95))<0.08*e(95)&&fabs(f3-e(35))<0.08*e(35))) bad++;
    socCurveReset();
  }
  puts("pack voltage sag (V = 380 - 0.1 x current), voltage read every 5 s:");
  { // stop-and-go: 10 s at 150 A, 10 s at 40 A, 5 s regen at -60 A, 5 s stopped at 5 A
    leaf.socPct=80; leaf.accAt=0; leaf.g1=leaf.g2=true; leaf.g1At=leaf.g2At=g_ms;
    double tOut=0,tIn=0,nOut=0,nIn=0,vLast=380;
    for(int t=0;t<1800;t++){
      g_ms+=1000; const int c=t%30; const double I = c<10?150: c<20?40: c<25?-60: 5; const double V=380-0.1*I;
      const double p=V*I/3600; if(p>0) tOut+=p; else tIn+=-p;
      if(t%5==2){ leaf.packV=V; leaf.g2At=g_ms; vLast=V; }
      const double pn=vLast*I/3600; if(pn>0) nOut+=pn; else nIn+=-pn;     // what using the last reading as-is gives
      leaf.currentA=I; leaf.g1At=g_ms; failsInRow=0; tripUpdate();
      if(tripWantsOdometer()) tripOdometer(true,40000+t/90,ODO_MI);
      if(tripWantsGear()) tripGear(GEAR_DRIVE);
    }
    leaf.g1=false; for(int i=0;i<60;i++){ g_ms+=1000; failsInRow=5; tripUpdate(); } leaf.g1=true;
    TripRec r; storageReadTrip(storageTripCount()-1,r);
    const double eNet=(double)r.whUsed-r.whIn, tNet=tOut-tIn, nNet=nOut-nIn;
    printf("  learned resistance %.3f ohm (true 0.100)\n", tripPackResistance());
    printf("  net energy: true %.0f Wh, LeafDash %.0f Wh (%+.1f%%), last reading as-is %.0f Wh (%+.1f%%) %s\n",
           tNet, eNet, 100*(eNet-tNet)/tNet, nNet, 100*(nNet-tNet)/tNet, fabs(eNet-tNet)<0.3*fabs(nNet-tNet)+0.005*tNet?"ok":"WRONG");
    if(!(fabs(eNet-tNet)<0.3*fabs(nNet-tNet)+0.005*tNet)) bad++;
  }
  puts("dropping a blip trip:");
  { const uint32_t before=storageTripCount(); const size_t bytes=g_fs.files["/trips.bin"].size();
    TripRec r; memset(&r,0,sizeof r); r.odoStartM=r.odoEndM=ODO_NONE; r.flags=0; uint32_t i=storageNewTrip(r);
    const bool added = storageTripCount()==before+1;
    storageDropLastTrip(i+1);
    const bool okDrop = added && storageTripCount()==before && g_fs.files["/trips.bin"].size()==bytes && !g_fs.files.count("/trips.tmp");
    printf("  count %u -> %u -> %u, file back to %zu bytes %s\n",(unsigned)before,(unsigned)(before+1),(unsigned)storageTripCount(),g_fs.files["/trips.bin"].size(),okDrop?"ok":"WRONG");
    if(!okDrop) bad++; }
  if(bad){ printf("%d energy check(s) failed\n",bad); return 1; }
}
