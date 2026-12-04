// Wi-Fi, setup portal and the LeafDash web page.
//
// Wi-Fi only runs while the car is parked, so it never competes with the
// Bluetooth link while driving.
//
//   Home Wi-Fi set up:  joins it, syncs the clock, serves http://leafdash.local
//   Phone hotspot set:  for the first 10 minutes of each power-on, and 5 minutes
//                       after the car starts answering, while the clock isn't
//                       set, keeps trying the hotspot (even while driving)
//   Own network:        only if turned on in settings (setup page)
//   Setup requested:    (long-press the page button) setup network only,
//                       Bluetooth off, until settings are saved
#pragma once
#include <Arduino.h>

struct NetStatus {
  bool apOn = false;      // our own network is up
  bool staOn = false;     // joined home Wi-Fi or the phone hotspot
  bool onHotspot = false; // ...and it's the phone hotspot
  String ip;              // address to type in a browser
  String apName;          // our own network's name
  String result;          // last joining result, shown on the LINK page ("hotspot not seen", ...)
};
extern NetStatus netStatus;

void netBegin(bool forceSetup);
void netService(bool carActive);
bool netSetupMode();
String netHostName();          // web address name: http://<this>.local
bool netPageInUse();           // a web page was used in the last 30 s
bool netJoining();             // busy scanning for / joining a network (radio busy)
void netCarOn();               // the car just started answering: look for the hotspot again
void netRetry();
void netHoldForBluetooth(bool hold);   // true: start no new Wi-Fi attempt (the dongle is being connected)               // MENU -> Wi-Fi connection: try home Wi-Fi / hotspot again now
String netShortText();   // one line for the screen: IP, network name or "off"
