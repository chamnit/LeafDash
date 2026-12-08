// Layout test for the e-paper UI: draws every screen (cards, menus, setup,
// status, picker, tire positions) with worst-case values and checks that no
// two text boxes overlap and nothing runs off the 250x122 panel.
// Build and run: make -C test ui   (needs the Adafruit GFX library: see Makefile)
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
uint32_t storageUsedKB(){return 4500;} uint32_t storageTotalKB(){return 5504;}
bool clockValid(){return CLK;} const char* clockSource(){return "phone hotspot";} uint32_t clockNow(){return 1764340000;} void settingsRequestSetup(){} void settingsSave(){}
LeafData leaf; LinkState linkState=LINK_RUN; uint8_t failsInRow=0; uint32_t lastReplyAt=0; String dongleName="OBDII-VEEPEAK-12", dongleAddr="aa", lastError;
SeenDevice seenDevices[MAX_SEEN]; uint8_t seenCount=0; uint32_t scanCount=0; bool pickerActive=false; void chooseDongle(const String&,const String&){}
static float SEGS[40]; static int nS=0;
int tripSegments(float* out, int max){ int n=std::min(nS,max); for(int i=0;i<n;i++) out[i]=SEGS[nS-n+i]; return n; }
uint32_t tripSegmentCount(){ return nS; } float tripSegmentMetres(){ return 402.336f; }
void settingsSwapTires(uint8_t a, uint8_t b){ std::swap(settings.tireMap[a],settings.tireMap[b]); }
void settingsResetTires(){ for(int i=0;i<4;i++) settings.tireMap[i]=i; }
static float GIDKWH=11.2f; bool netJoining(){return false;} void netRetry(){} void settingsApplyTimezone(){} void tripNew(){} void tripEnd(const char*){}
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
  settings.dongleName="OBDII-VEEPEAK-12"; settings.name="My Very Long Leaf Name1";
  for(int i=0;i<4;i++) settings.tireMap[i]=(i+1)%4;
  netStatus.apName="My Very Long Leaf Name1"; netStatus.staOn=false;
  auto live=[&](float kw){ leaf.g1=leaf.g2=leaf.g4=true; leaf.g1At=leaf.g2At=leaf.g4At=millis(); linkState=LINK_RUN; failsInRow=0;
    leaf.socPct=100.0; leaf.sohPct=100.0; leaf.hxPct=105.27; leaf.ah=115.33; leaf.v12=14.62; leaf.packV=398.6; leaf.currentA=kw*1000/398.6;
    leaf.tMin=-12; leaf.tMax=41; leaf.cellMin=3871; leaf.cellMax=4188; for(int i=0;i<96;i++) leaf.cells[i]=4100+i%9;
    leaf.gids=388; leaf.gidsAt=millis(); leaf.psi[0]=44.25; leaf.psi[1]=46.5; leaf.psi[2]=29.75; leaf.psi[3]=45; leaf.tpms=true; leaf.tpmsAt=millis();
    leaf.outsideC=-18; leaf.outsideAt=millis(); leaf.climateW=5500; leaf.auxW=1200; leaf.accAt=millis(); };
  for(int i=0;i<12;i++){TripRec& r=T[i]; memset(&r,0,sizeof r); r.magic=TRIP_MAGIC; r.id=i+1; r.startEpoch=1764340000-(11-i)*86400*3; r.odoStartM=100000000+i*500000; r.odoEndM=r.odoStartM+(i%3==0?160770:12000); r.whUsed=9900+i*100; r.whIn=300; r.ah100=11533; r.hx100=10527; r.flags=(i==10)?TRIP_CHARGE:TRIP_COMPLETE; if(i==10) r.whIn=45000;}
  for(int i=0;i<40;i++) SEGS[nS++]=(i%7==0)?SEG_REGEN:(2.1f+i%5)*1609.3f;
  tripLive.active=true; tripLive.moving=true; tripLive.distanceKnown=true; tripLive.distanceM=188.4*1609.3f; tripLive.whUsed=48500; tripLive.whIn=2500; tripLive.climateWh=9900; tripLive.auxWh=300; tripLive.accKnown=true; tripLive.startMs=0; tripLive.socStart=100;
  chargeLive.active=true; chargeLive.kw=46.8; chargeLive.whAdded=27800; chargeLive.socStart=12;
  // ---- data pages, several power values and status-icon combos
  float kws[3]={-45,120,8}; int iconCombos[3][2]={{0,1},{1,0},{1,1}};
  for(float kw:kws) for(auto ic:iconCombos){ live(kw); CLK=!ic[0]; netStatus.staOn=ic[1]; NETTXT=ic[1]?"hotspot 172.20.10.13":"off";
    for(int p=0;p<PAGE_COUNT;p++){ page=(Page)p; char nm[64]; snprintf(nm,64,"page %d kw %.0f",p,kw); check(nm,MODE_DATA); } }
  for(int c24=0;c24<2;c24++) for(int df=0;df<3;df++){ settings.clock24=c24; settings.dateFmt=df; live(120); CLK=true;
    for(int slot=0;slot<6;slot++) for(int m: {M_TIME,M_DATE,M_TRIPKWH,M_TRIPREGEN}){ uint8_t a[6]={M_KWH,M_SOC,M_SOH,M_HX,M_TEMP,M_TIRES}; a[slot]=m; memcpy(settings.slots,a,6); page=PAGE_MAIN;
      char nm[64]; snprintf(nm,64,"main slot %d = %s (24h %d, date %d)",slot,metricName(m),c24,df); check(nm,MODE_DATA); } }
  settings.clock24=false; settings.dateFmt=0;
  // ---- main screen, every metric in every slot
  live(120);
  for(int slot=0;slot<6;slot++) for(int m=0;m<M_COUNT;m++){ uint8_t a[6]={M_KWH,M_SOC,M_SOH,M_HX,M_TEMP,M_TIRES}; a[slot]=m; memcpy(settings.slots,a,6); page=PAGE_MAIN;
    char nm[64]; snprintf(nm,64,"main slot %d = %s",slot,metricName(m)); check(nm,MODE_DATA); }
  uint8_t d6[6]={M_KWH,M_SOC,M_SOH,M_HX,M_TEMP,M_TIRES}; memcpy(settings.slots,d6,6);
  // ---- not live: no-data pages, every link state
  LinkState ls[4]={LINK_SCAN,LINK_CONNECT,LINK_INIT,LINK_RUN};
  for(auto l:ls){ leaf.g1=false; linkState=l; lastError=(l==LINK_SCAN)?"not found":""; tripLive.active=false; tripLive.moving=false;
    for(int p=0;p<PAGE_COUNT;p++){ page=(Page)p; char nm[64]; snprintf(nm,64,"no-data page %d link %d",p,l); check(nm,MODE_DATA); }
    char nm[48]; snprintf(nm,48,"status link %d",l); for(int s=0;s<3;s++){ scanCount=s; check(nm,MODE_STATUS);} }
  live(30); tripLive.active=true;
  check("saved",MODE_SAVED); check("charge",MODE_CHARGE);
  // ---- picker with long names
  seenCount=6; const char* nmz[6]={"OBDII","VEEPEAK OBDCheck BLE+","IOS-Vlink","Android-Vlink-Long-Name","LELink2","OBDLink CX"};
  for(int i=0;i<6;i++){ seenDevices[i].name=nmz[i]; seenDevices[i].addr="aa"; seenDevices[i].rssi=-100; seenDevices[i].obd=true; }
  pickerActive=true; for(pickSel=0;pickSel<7;pickSel++) check("picker",MODE_PICKER); pickerActive=false;
  // ---- menus, every row selected, edit states
  MenuLevel lv[5]={MENU_MAIN,MENU_PAGES,MENU_SLOTS,MENU_TIRES,MENU_TREND};
  for(int y=0;y<3;y++) for(int x=0;x<3;x++){ setTrend(y,x); for(int i=0;i<3;i++){ menu=MENU_TREND; menuSel=i; check("menu trend",MODE_MENU);} menu=MENU_NONE; live(10); page=PAGE_TREND; char nm[48]; snprintf(nm,48,"trend y%d x%d",y,x); check(nm,MODE_DATA); }
  settings.chart="";
  for(auto L:lv){ menu=L; int n=menuCount(); for(int i=0;i<n;i++){ menuSel=i; slotEdit=false; char nm[48]; snprintf(nm,48,"menu %d row %d",L,i); check(nm,MODE_MENU);
      if(L==MENU_SLOTS && i<SLOT_COUNT){ slotEdit=true; for(int m=0;m<M_COUNT;m++){ settings.slots[i]=m; char n2[64]; snprintf(n2,64,"menu slots edit row %d = %s",i,metricMenu(m)); check(n2,MODE_MENU);} memcpy(settings.slots,d6,6); slotEdit=false; } } }
  menu=MENU_NONE;
  // distance setting variants in the main menu
  menu=MENU_MAIN; for(int du=0;du<3;du++){ settings.distUnits=du; for(int i=0;i<menuCount();i++){ menuSel=i; check("menu main dist",MODE_MENU);} } menu=MENU_NONE;
  // setup screen
  check("setup",MODE_SETUP);
  menu=MENU_SETUP; tripLive.active=true; check("setup confirm, trip",MODE_MENU); tripLive.active=false; check("setup confirm",MODE_MENU); tripLive.active=true; menu=MENU_NONE;
  menu=MENU_ABOUT; check("about",MODE_MENU); snap("about.pbm");
  menu=MENU_SPLIT; check("split confirm",MODE_MENU); snap("split.pbm"); menu=MENU_SETUP; render(MODE_MENU); snap("phone_setup.pbm"); menu=MENU_MAIN; menuSel=ITEM_SPLIT; render(MODE_MENU); snap("menu_end.pbm"); menuSel=ITEM_TZ; settings.tz=TZ_CHOICES[0].posix; render(MODE_MENU); snap("menu_tz.pbm"); menu=MENU_SPLIT; tripLive.distanceKnown=false; check("split confirm, no distance",MODE_MENU); tripLive.distanceKnown=true;
  menu=MENU_MAIN; menuSel=ITEM_WIFI; note("Connecting..."); check("menu note",MODE_MENU); note("No trip running"); check("menu note 2",MODE_MENU); note("Already connected"); check("menu note 3",MODE_MENU);
  for(int z=0;z<TZ_COUNT;z++){ settings.tz=TZ_CHOICES[z].posix; menuSel=ITEM_TZ; check("menu tz",MODE_MENU);} settings.tz="XYZ"; check("menu tz custom",MODE_MENU); menuNote=""; menu=MENU_NONE;
  live(10); leaf.psi[0]=36.5; leaf.psi[1]=44.75; leaf.psi[2]=0; leaf.psi[3]=36;
  menu=MENU_TIRES;
  for(int c=0;c<5;c++) for(int p=-1;p<4;p++) for(int nt=0;nt<3;nt++){ tireCur=c; tirePick=p; tireNote= nt==0?"": nt==1?"Swapped":"Reset done";
    char nm[64]; snprintf(nm,64,"tires cur %d pick %d note %d",c,p,nt); check(nm,MODE_MENU); }
  tireCur=2; tirePick=-1; tireNote=""; render(MODE_MENU); snap("v6.pbm");
  tirePick=0; render(MODE_MENU); snap("v7.pbm");
  tireKey(KEY_OK); render(MODE_MENU); snap("v8.pbm");
  printf("after swap: FL %.1f RR %.1f, map %d%d%d%d\n",leaf.psi[0],leaf.psi[2],settings.tireMap[0],settings.tireMap[1],settings.tireMap[2],settings.tireMap[3]);
  tireCur=4; render(MODE_MENU); snap("v9.pbm");
  menu=MENU_NONE;
  // snapshots: header with each link state
  tripLive.active=false; CLK=false; netStatus.staOn=true; page=PAGE_TRIPS;
  leaf.g1=false; linkState=LINK_SCAN; lastError="not found"; render(MODE_DATA); snap("v0.pbm");
  lastError=""; linkState=LINK_CONNECT; render(MODE_DATA); snap("v1.pbm");
  linkState=LINK_RUN; failsInRow=5; page=PAGE_TREND; CLK=true; netStatus.staOn=false; render(MODE_DATA); snap("v2.pbm");
  live(25); page=PAGE_MAIN; render(MODE_DATA); snap("v3.pbm");
  live(10); CLK=true; { uint8_t a[6]={M_TIME,M_DATE,M_TRIPKWH,M_TRIPREGEN,M_TEMP,M_TIRES}; memcpy(settings.slots,a,6);} page=PAGE_MAIN; render(MODE_DATA); snap("main_new.pbm");
  { uint8_t a[6]={M_KWH,M_SOC,M_TIME,M_DATE,M_TRIPKWH,M_TRIPREGEN}; memcpy(settings.slots,a,6);} render(MODE_DATA); snap("main_new2.pbm");
  printf("%d problems\n",problems);
}
