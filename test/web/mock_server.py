"""Mock LeafDash for working on the web pages without the device.

    python3 test/web/mock_server.py live 8801    # car on: live battery data
    python3 test/web/mock_server.py off 8802     # car off: history only

Then open http://127.0.0.1:8801/ (trips page) or /setup. Pages are served
straight from web/, so edits show on reload. The API answers are made up
(64 trips with a winter-to-spring efficiency trend); POSTs are accepted and
kept in memory.
"""
import json, math, random, http.server, socketserver, time, sys
random.seed(4)
now=int(time.time())
trips=[]; odo=32186880; ah=74.6; qc=60; l12=1480
for i in range(64):
    start=now-(64-i)*86400*2+random.randint(-20000,20000)
    out=-6+ i*0.35 + random.uniform(-4,4)          # winter to spring, deg C
    mi=random.choice([3,5,8,12,18,26,41])+random.random()*3
    eff=max(2.3, 3.3+0.045*out+random.uniform(-.35,.35)-(0.25 if mi>30 else 0))
    netk=mi/eff; regen=netk*random.uniform(.1,.22); used=netk+regen
    clim=used*max(0.02,0.24-0.012*(out+6))*random.uniform(.8,1.2); aux=used*0.04
    m=mi*1609.344
    if i%9==4: qc+=1
    if i%2==0: l12+=1
    ah-= random.uniform(0,0.03)
    t=dict(id=i+1,start=start,dur=int(mi*120+random.randint(60,600)),m0=odo,m1=int(odo+m),soc0=80-random.random()*20,soc1=0,whU=int(used*1000),whI=int(regen*1000),
           g0=300,g1=300-int(netk/0.08),tmin=int(out+8),tmax=int(out+11),plo=34.5 if out<0 else 36.0,phi=36.5 if out<0 else 37.5,ah=round(ah,2),hx=round(ah/79*100+1.2,2),soh=round(ah/79*100,2),
           qc=qc,l12=l12,pk=round(random.uniform(35,72),1),pr=round(random.uniform(12,30),1),cd=random.randint(8,22),out=round(out),clim=int(clim*1000),aux=int(aux*1000),
           v12=round(random.uniform(12.1,12.6),2),fw=2,cov=random.choice([100,100,100,99,97,88]),drv=int(mi*100),cl=random.randint(3790,3880),cn=37,pv0=380,pv1=370,pvm=352,flags=5)
    t['soc1']=t['soc0']-netk/0.25
    odo=t['m1']+random.randint(1000,20000)
    trips.append(t)
trips.insert(40,dict(trips[39],id=99,flags=3,whU=50,whI=21000,m0=trips[39]['m1'],m1=trips[39]['m1'],soc0=30,soc1=95))
live = len(sys.argv)>1 and sys.argv[1]=='live'
status={"live":live,"settings":{"tempF":True,"du":"mi","clk24":False,"datef":0,"name":"LeafDash","cols":"","chart":"",
   "defName":"LeafDash-1A2B","ah":79,"appw":False,"carU":2,"distU":0,"cards":255,"chg":True,"gen":0,"odoU":0,"ownNet":False,
   "tires":[0,1,2,3],"tz":"EST5EDT,M3.2.0,M11.1.0","ssid":"HomeNet","hs":"My iPhone","mac":"","mname":"",
   "slots":[1,0,4,5,7,8],"metrics":["Pack energy (kWh)","State of charge","GIDs","Range (estimate)","State of health","Hx","Capacity (Ah)","Pack temperature","Tire pressures","Cell spread","Lowest cell","Pack voltage","12V battery","Power","Trip distance","Trip efficiency","Blank","Trip energy used (kWh)","Trip regen (kWh)","Time","Date","Speed"],
   "morder":[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,17,18,21,19,20,16]},"net":{"host":"leafdash"},
  "time":{"valid":True,"source":"NTP","now":now},"store":{"trips":len(trips),"usedKB":12,"totalKB":5504},"link":"no dongle",
  "diag":{"tpms":"broadcast 385: 00 00 90 92 8B 8C","gear":"broadcast 421: 20","odo":"broadcast 5C5: 40 00 4E 2A 00 00 00 00","err":""},"car":{"genName":"2013-2017 (AZE0)","sohLbc":93.4}}
if live:
    status.update({"soc":72.4,"kwh":17.9,"soh":93.4,"hx":95.1,"ah":73.6,"v12":14.4,"kw":18.2,"tMax":14,"out":4,"psiLo":36.25,"psiHi":37.5,"link":"live",
       "cells":[3920+int(8*math.sin(i/5))+random.randint(-3,3)-(19 if i==36 else 0) for i in range(96)],"trip":{"active":True}})
import os
WEB = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'web')
class H(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k): super().__init__(*a, directory=WEB, **k)
    def log_message(self,*a): pass
    def do_GET(self):
        p=self.path.split('?')[0]
        if p=='/api/status': return self.j(status)
        if p=='/api/trips': return self.j(trips)
        if p=='/api/soccurve':   # measured Wh per 1% SOC: less near full, like the test car's pack; measured 25-97%
            fit={4:209,5:283,6:203,7:156,8:156,9:148}
            st=[([round(300-1.5*i,1),round((300-1.5*i)/370,4),3.0] if 62<=i<=97 else [None,None,0.0])+[fit.get(i//10)] for i in range(100)]
            return self.j({'steps':st,'measured':36,'fitted':60,'fitDrives':11,'kwh':22.3,'ah':60.4,'kwhLeft':12.9,'soc':72.0,'bmsAh':52.17,'bmsKwhFull':19.4})
        if p=='/backup.bin':
            b=b'LDBK mock'; self.send_response(200); self.send_header('Content-Disposition','attachment; filename=leafdash_backup.bin'); self.send_header('Content-Length',str(len(b))); self.end_headers(); self.wfile.write(b); return
        if p=='/api/time': return self.j({})
        if p=='/api/ble': return self.j([{"name":"OBDII","addr":"aa:bb:cc:dd:ee:ff","rssi":-60,"obd":True}])
        if p=='/api/scan': return self.j([{"ssid":"HomeNet","rssi":-55},{"ssid":"My iPhone","rssi":-48}])
        if p=='/events.txt':
            b=("This power-on (minutes:seconds since power-on):\n0:00  power on, firmware 2\n0:01  Wi-Fi: looking for home Wi-Fi\n0:04  Bluetooth: saved dongle not found (search 1)\n0:09  Bluetooth: found OBDII\n0:10  Bluetooth: connected\n0:11  dongle ready, asking the car\n0:12  car answering (2013-2017 (AZE0))\n0:20  Wi-Fi: joined hotspot, 172.20.10.3\n0:21  clock set from NTP\n\nPrevious power-on:\n(none saved)\n").encode()
            self.send_response(200); self.send_header('Content-Type','text/plain; charset=utf-8'); self.send_header('Content-Length',str(len(b))); self.end_headers(); self.wfile.write(b); return
        if p=='/': self.path='/index.html'
        elif p=='/setup': self.path='/setup.html'
        return super().do_GET()
    def do_POST(self):
        n=int(self.headers.get('Content-Length',0)); raw=self.rfile.read(n)
        if self.path=='/api/import':     # counts CSV rows; anything else is refused
            rows=raw.count(b'\n')-6 if b'Date,Time,odo' in raw else 0
            return self.j({'ok':rows>0,'leafSpy':True,'error':'' if rows>0 else "This isn't a LeafDash backup or a Leaf Spy trip log.",'found':rows,'added':rows,'already':0,'unreadable':0})
        if self.path=='/api/erase':
            ok=raw==b'confirm=ERASE'
            if ok: trips.clear(); status['store']['trips']=0
            b=b'erased' if ok else b'Not confirmed. Nothing was erased.'; self.send_response(200 if ok else 400); self.send_header('Content-Length',str(len(b))); self.end_headers(); self.wfile.write(b); return
        body=raw.decode()
        if self.path in('/api/cols','/api/chart'):
            import urllib.parse; v=urllib.parse.parse_qs(body).get('v',[''])[0]; status['settings'][self.path[5:]]=v; print(self.path,v,flush=True)
            b=b'saved'; self.send_response(200); self.send_header('Content-Length','5'); self.end_headers(); self.wfile.write(b); return
        self.send_response(404); self.end_headers()
    def j(self,o):
        b=json.dumps(o).encode(); self.send_response(200); self.send_header('Content-Type','application/json'); self.send_header('Content-Length',str(len(b))); self.end_headers(); self.wfile.write(b)
socketserver.TCPServer.allow_reuse_address=True
socketserver.TCPServer(("127.0.0.1", int(sys.argv[2]) if len(sys.argv)>2 else 8801), H).serve_forever()
