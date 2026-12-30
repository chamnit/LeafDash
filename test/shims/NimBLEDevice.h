#pragma once
#include <Arduino.h>
#include <string>
#include <vector>
#include <functional>
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) (void)(x)
#define portEXIT_CRITICAL(x) (void)(x)
struct NimBLEUUID{NimBLEUUID(){} NimBLEUUID(uint16_t){} NimBLEUUID(const std::string&){} bool operator==(const NimBLEUUID&)const{return true;} std::string toString()const{return "";}};
struct NimBLEAddress{NimBLEAddress(){} NimBLEAddress(const std::string&,uint8_t){} std::string toString()const{return "";} uint8_t getType()const{return 0;}};
struct NimBLEAdvertisedDevice{std::string getName()const{return "";} NimBLEAddress getAddress()const{return {};} int getRSSI()const{return 0;} bool isAdvertisingService(const NimBLEUUID&)const{return false;}};
struct NimBLEScanResults{int getCount()const{return 0;} const NimBLEAdvertisedDevice* getDevice(int)const{return nullptr;}};
struct NimBLEScan{void setActiveScan(bool){} void setInterval(int){} void setWindow(int){} bool start(uint32_t,bool,bool){return true;} bool isScanning(){return false;} bool stop(){return true;} NimBLEScanResults getResults(){return {};} void clearResults(){}};
struct NimBLERemoteCharacteristic;
typedef void(*notify_cb)(NimBLERemoteCharacteristic*,uint8_t*,size_t,bool);
struct NimBLERemoteDescriptor{};
struct NimBLERemoteCharacteristic{NimBLERemoteDescriptor* getDescriptor(const NimBLEUUID&){return nullptr;} bool canNotify(){return 1;} bool canIndicate(){return 1;} bool canWrite(){return 1;} bool canWriteNoResponse(){return 1;} NimBLEUUID getUUID(){return {};} bool subscribe(bool,notify_cb){return 1;} bool writeValue(const uint8_t*,size_t,bool){return 1;}};
struct NimBLERemoteService{NimBLEUUID getUUID(){return {};} const std::vector<NimBLERemoteCharacteristic*>& getCharacteristics(bool){static std::vector<NimBLERemoteCharacteristic*> v;return v;}};
struct NimBLEClient{uint16_t getMTU(){return 23;} bool isConnected(){return 1;} bool disconnect(){return 1;} void setConnectTimeout(uint32_t){} void setConnectionParams(uint16_t,uint16_t,uint16_t,uint16_t){} NimBLERemoteService* getService(const NimBLEUUID&){return nullptr;} bool connect(const NimBLEAddress&, bool = true, bool = false, bool = true){return 1;} bool cancelConnect() const {return 1;} const std::vector<NimBLERemoteService*>& getServices(bool){static std::vector<NimBLERemoteService*> v;return v;}};
struct NimBLEDevice{static void init(const char*){} static bool deinit(bool){return true;} static NimBLEScan* getScan(){static NimBLEScan s;return &s;} static NimBLEClient* createClient(){return new NimBLEClient;} static bool deleteClient(NimBLEClient*){return true;}};
