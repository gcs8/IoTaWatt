#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#define F(s) s
#define DEVICE_NAME "IotaWatt"
struct WiFiEventStationModeGotIP {};
using WiFiEventHandler = void (*)(const WiFiEventStationModeGotIP&);
struct DNSServer { uint32_t address = 0; bool start(int,const char*,uint32_t ip){ address = ip; return true; } void stop(){} void processNextRequest(){} };

struct serviceBlock;
static uint32_t wifiConnectTime, localIP, gatewayIP, subnetMask, HTTPlock, HTTPrequestStart[2];
static int HTTPrequestFree, HTTPrequestId[2];
static int HTTPrequestMax = 1;
static const char* deviceName = "IotaWatt";
static uint32_t UTCtime(){ return 1001 + hostMillis / 1000; }
static void purgeAuthSessions(){}
static bool hostListenOK = true;
static bool webSetupNetwork(){ return hostListenOK; }
static void webCloseSetupNetwork(){}
static void webPollSetupNetwork(){}
static void wifiRoamConnected(){}
static void wifiRoamDisconnected(uint32_t){}
#define log(...) ((void)0)
#define trace(...) ((void)0)
static uint8_t* adminH1;
#include "bootLedger.h"
namespace Boot {
  Ledger ledger;
  static int resets;
  void restart(Tag tag, void (*)(bool)){ ledger.intent = tag; resets++; }
}
static struct { int getFreeHeap(){ return 24000; } int getChipId(){ return 42; } } ESP;
static struct Discovery {
  String name;
  int starts = 0, services = 0;
  void end(){ services = 0; }
  bool begin(const char* n){ name = n; starts++; return true; }
  bool addService(const char*, const char*, int){ services++; return true; }
  void update(){}
} MDNS, LLMNR;

enum { WIFI_SCAN_RUNNING = -1, WIFI_OFF = 0, WIFI_STA = 1, WIFI_AP = 2, WIFI_AP_STA = 3,
       WL_CONNECTED, WL_WRONG_PASSWORD, ENC_TYPE_NONE };
static struct FakeStation {
  String saved = "house", ssid = saved, savedKey, key;
  WiFiEventHandler lease = nullptr;
  WiFiEventHandler onStationModeGotIP(WiFiEventHandler cb){ return lease = cb; }
  IPAddress apIP{192,168,4,1};
  uint32_t mask = IPAddress(255,255,255,0);
  bool apConfigured = false, configuredBeforeStart = false;
  IPAddress softAPIP(){ return apIP; }
  bool softAPConfig(IPAddress addr, IPAddress gw, IPAddress netmask){
    apIP = addr;
    return apConfigured = (addr == gw && netmask == IPAddress(255,255,255,0));
  }
  bool persistentMode = true, available = false, gateway = true, stuck = false;
  bool arpCached = false;
  int drops = 0;
  int mode = WIFI_STA, attempts = 0, writes = 0, ip = 0, statusCode = 0;
  int getMode(){ return mode; }
  int status(){ return statusCode; }
  int localIP(){ return ip; }
  uint32_t subnetMask(){ return mask; }
  int gatewayIP(){ return 1; }
  String host;
  void hostname(const char* name){ host = name; }
  const char* getHostname(){ return host.c_str(); }
  int clients = 0;
  int softAPgetStationNum(){ return clients; }
  void setAutoReconnect(bool){}
  bool softAP(const char*, const char*){ configuredBeforeStart = apConfigured; return true; }
  void persistent(bool p){ persistentMode = p; }
  void disconnect(bool, bool erase){
    if(statusCode == WL_CONNECTED) drops++;
    arpCached = false;
    ip = statusCode = 0;
    if(erase && persistentMode){ saved = ssid = ""; writes++; }
  }
  void reconnect(){ disconnect(false,false); begin(); }
  void begin(){
    attempts++;
    if(available){ statusCode = WL_CONNECTED; ip = 10; if(lease) lease({}); }
  }
  void begin(const char* n, const char* p){
    ssid = n; key = p;
    if(persistentMode){ saved = n; writes++; }
    begin();
  }
  String SSID(int = -1){ return ssid; }
  String psk(){ return key; }
  int scanComplete(){ return -2; }
  void scanNetworks(bool, bool){}
  void scanDelete(){}
  int RSSI(int = -1){ return -50; }
  int channel(int = -1){ return 1; }
  int encryptionType(int){ return 0; }
} WiFi;

static bool gatewayReachable(bool request){
  bool cached = WiFi.arpCached && WiFi.gateway;
  WiFi.arpCached = WiFi.gateway && (cached || request); // reply visible next tick
  return cached;
}
static void radioMode(int mode){
  if(WiFi.stuck && mode) return;
  WiFi.mode = mode;
  if(!mode) WiFi.disconnect(false,false);
}
struct station_config { char ssid[32], password[64]; };
static bool wifi_station_get_config_default(station_config* c){
  strncpy(c->ssid, WiFi.saved.c_str(), 32); strncpy(c->password, WiFi.savedKey.c_str(), 64); return true;
}
static bool wifi_station_get_config(station_config* c){
  strncpy(c->ssid, WiFi.ssid.c_str(), 32); strncpy(c->password, WiFi.key.c_str(), 64); return true;
}
static bool wifi_station_set_config(station_config*){
  WiFi.saved = WiFi.ssid; WiFi.savedKey = WiFi.key; WiFi.writes++; return true;
}
static bool wifi_station_set_config_current(station_config*){
  WiFi.ssid = WiFi.saved; WiFi.key = WiFi.savedKey; return true;
}
