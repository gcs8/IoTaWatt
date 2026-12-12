#ifdef IOTAWATT_HOST_TEST
#include "host_wifi_deps.h"
#else
#include "IotaWatt.h"
#include "wifiRadio.h"
#endif
#include "monotonic.h"
#include "wifiSwitch.h"

// Seconds from the monotonic clock. Neither an NTP step nor millis() wrap
// should expire a trial or open a setup network.
static constexpr uint32_t portalWait = 30 * 60, portalDuration = 120;
static struct {
  uint32_t offline, attempted, restarted, portalSince, checked, trialSince;
  uint16_t backoff;
  uint8_t misses;
  bool configured, pending, portal, cycling, mdns, llmnr;
} linkState;
uint32_t wifiRestarts;
static DNSServer* portalDNS;
static volatile bool gotIP;
static WiFiEventHandler ipHandler;

void wifiRefreshName(){
  WiFi.hostname(deviceName);
  linkState.mdns = linkState.llmnr = false;
}

static void startStation(uint32_t now){
  auto& s = linkState;
  s.pending = true;
  wifiConnectTime = localIP = 0;
  s.attempted = s.offline = s.restarted = s.portalSince = now;
  s.backoff = 5;
  radioMode(WIFI_STA);
}

void wifiStart(){
  WiFi.persistent(false);
  ipHandler = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP&){ gotIP = true; });
  startStation(monotonicMillis() / 1000);
}

// Both the recovery form and Tools -> Wi-Fi try credentials in RAM. The
// SDK's default config stays the rollback copy, even across a power cut.
static String trialSSID;
bool wifiSwitching(){ return trialSSID.length() != 0; }

bool wifiSwitchStart(const String& ssid, const String& psk){
  if(wifiSwitching() || !(WiFi.getMode() & WIFI_STA)) return false;
  trialSSID = ssid;
  if(trialSSID != ssid){ trialSSID = ""; return false; }
  linkState.trialSince = monotonicMillis() / 1000;
  if(wifiConnectTime) linkState.offline = linkState.portalSince = linkState.trialSince;
  WiFi.disconnect(false, false); // don't mistake the old lease for a successful trial
  wifiConnectTime = localIP = 0;
  gotIP = false;
  WiFi.begin(ssid.c_str(), psk.c_str());
  return true;
}

static bool finishTrial(uint32_t now, bool online){
  auto step = wifiSwitchCheck(now, linkState.trialSince, online && gotIP && WiFi.SSID() == trialSSID);
  if(step == wifiSwitchWaiting) return false;
  trialSSID = "";
  station_config saved{}, current{};
  bool haveSaved = wifi_station_get_config_default(&saved);
  if(step == wifiSwitchDone && haveSaved && wifi_station_get_config(&current)){
    bool same = !strncmp((char*)saved.ssid, (char*)current.ssid, sizeof saved.ssid) &&
                !strncmp((char*)saved.password, (char*)current.password, sizeof saved.password);
    if(same || wifi_station_set_config(&current)){
      linkState.configured = true;
      log("WiFi: network confirmed.");
      return true;
    }
  }
  log("WiFi: trial failed, restoring saved network.");
  WiFi.disconnect(false, false);
  linkState.pending = true;             // reload flash on the next pass
  linkState.backoff = 5;
  return false;
}

void wifiForget(){
  trialSSID = "";
  WiFi.persistent(true);               // explicit Forget Wi-Fi only
  WiFi.disconnect(false, true);
  WiFi.persistent(false);
  startStation(monotonicMillis() / 1000);
}

        // Nearby networks for the Wi-Fi page: one entry per name, the strongest; asynchronous.
String wifiScanJson(){
  int found = WiFi.scanComplete();
  if(found == WIFI_SCAN_RUNNING) return "";
  if(found < 0){
    WiFi.scanNetworks(true, false);
    return "";
  }
  JsonDocument doc;
  JsonArray list = doc.to<JsonArray>();
  for(int i = 0; i < found; i++){
    String ssid = WiFi.SSID(i);
    if( ! ssid.length()) continue;
    bool seen = false;
    for(JsonObject n : list){
      if(ssid.equals(n["ssid"].as<const char*>())){
        seen = true;
        if(WiFi.RSSI(i) > n["rssi"].as<int>()){ n["rssi"] = WiFi.RSSI(i); n["channel"] = WiFi.channel(i); }
      }
    }
    if(seen) continue;
    JsonObject n = list.add<JsonObject>();
    n["ssid"] = ssid;
    n["rssi"] = WiFi.RSSI(i);
    n["channel"] = WiFi.channel(i);
    n["open"] = WiFi.encryptionType(i) == ENC_TYPE_NONE;
  }
  WiFi.scanDelete();
  String out;
  serializeJson(doc, out);
  return out;
}

bool wifiPortalActive(){ return portalDNS != nullptr; }

void wifiPortalPoll(){
  if(portalDNS) portalDNS->processNextRequest();
  else if(linkState.portal && WiFi.getMode() == WIFI_AP_STA){
    String ssid = String(F("iota")) + ESP.getChipId();
    size_t len = strlen(deviceName);
    const char* password = len >= 8 && len <= 63 ? deviceName : DEVICE_NAME;
    if(WiFi.softAP(ssid.c_str(), password)){
      portalDNS = new DNSServer;
      portalDNS->start(53, F("*"), WiFi.softAPIP());
    } else linkState.portal = false;
  }
}

static void closePortal(uint32_t now){
  if(portalDNS){
    portalDNS->stop();
    delete portalDNS;
    portalDNS = nullptr;
  }
  linkState.portal = false;
  linkState.portalSince = now;
  radioMode(WIFI_STA);
}

// Separate OFF and STA by a dispatch. An absent AP is not a reason to
// reboot the logger. The boot supervisor still covers a stuck loop.
static void cycleRadio(uint32_t now){
  radioMode(WIFI_OFF);
  linkState.cycling = true;
  linkState.restarted = now;
  linkState.misses = 0;
}

static void retryStation(uint32_t now){
  auto& s = linkState;
  if(!s.portal && now - s.portalSince >= (s.configured ? portalWait : 60)){
    s.portal = true;
    s.portalSince = now;
    radioMode(WIFI_AP_STA);
    if(s.configured) s.backoff = 30;     // keep trying during the two-minute portal
  }
  if(!s.configured) return;
  wifiRoamDisconnected(now - s.offline);
  // First reset after five minutes, then leave room for capped retries.
  const uint32_t interval = s.restarted > s.offline ? 900 : 300;
  if(!s.portal && (s.misses >= 6 || now - s.restarted >= interval)){
    cycleRadio(now);
    return;
  }
  if(now - s.attempted >= s.backoff){
    WiFi.reconnect();
    s.attempted = now;
    s.backoff = s.backoff < 150 ? 2 * s.backoff : 290; // leave dispatch margin below 5 min
  }
}

static void pollStation(uint32_t now){
  auto& s = linkState;
  if(s.cycling){
    if(WiFi.getMode() == WIFI_OFF) wifiRestarts++;
    radioMode(WIFI_STA);
    s.cycling = false;
    s.pending = true;
    return;
  }
  if(s.portal && now - s.portalSince >= portalDuration) closePortal(now);
  if(!(WiFi.getMode() & WIFI_STA)){
    radioMode(WIFI_STA);
    s.pending = true;
    return;
  }
  if(!s.portal && (WiFi.getMode() & WIFI_AP)) radioMode(WIFI_STA);
  if(s.pending){
    WiFi.setAutoReconnect(false);      // the service owns the retry cadence
    wifiRefreshName();
    station_config saved{};
    if(!wifi_station_get_config_default(&saved) ||
       (saved.ssid[0] && !wifi_station_set_config_current(&saved))){
      // Don't treat an SDK read error as permission to open the AP or
      // retry a failed trial. Reset the radio if config remains unavailable.
      if(!s.portal && now - s.restarted >= 300) cycleRadio(now);
      return;
    }
    s.pending = false;
    s.configured = saved.ssid[0];
    if(s.configured) WiFi.begin();
    else if(!s.portal) s.portalSince = now - 60;
    s.attempted = now;
  }

  const uint32_t ip = WiFi.localIP();
  bool online = WiFi.status() == WL_CONNECTED && ip != 0;
  if(wifiSwitching() && !finishTrial(now, online)) return;
  if(online && now - s.checked >= 30){
    s.checked = now;
    s.misses = gatewayReachable() ? 0 : s.misses + 1;
    if(s.misses >= 3){
      log("WiFi: gateway not responding, renewing connection.");
      WiFi.disconnect(false, false);
      online = false;
    }
  }
  if(!online){
    trace(T_WiFi,2);
    if(wifiConnectTime){
      log("WiFi disconnected.");
      wifiConnectTime = localIP = 0;
      s.attempted = s.offline = s.portalSince = now;
      s.backoff = 5;
    }
    retryStation(now);
    return;
  }

  trace(T_WiFi,1);
  if(s.portal) closePortal(now);
  if(!wifiConnectTime || ip != localIP || gotIP){
    gotIP = false;
    wifiConnectTime = UTCtime();
    localIP = ip;
    gatewayIP = WiFi.gatewayIP();
    subnetMask = WiFi.subnetMask();
    s.mdns = s.llmnr = false;          // hostname() here would renew DHCP again
    log("WiFi connected. SSID=%s, IP=%s, channel=%d, RSSI %ddb", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.RSSI());
  }
  if(!s.misses) s.restarted = now;
  if(!s.mdns){
    MDNS.end();                         // also removes the old HTTP registration
    s.mdns = MDNS.begin(deviceName) && MDNS.addService("http", "tcp", 80);
  } else MDNS.update();
  if(!s.llmnr) s.llmnr = LLMNR.begin(deviceName); // core 3 replaces the prior listener
  wifiRoamConnected();
}

uint32_t WiFiService(struct serviceBlock*) {
  trace(T_WiFi,0);
  pollStation(monotonicMillis() / 1000);

    // Check for degraded heap.

  trace(T_WiFi,10);
  if(ESP.getFreeHeap() < 7000){
    trace(T_WiFi,10);
    log("Heap memory has degraded below safe minimum, restarting.");
    Boot::restart(Boot::Heap);
  }

      // Check for expired HTTP request.

  trace(T_WiFi,20);
  for(int i=0; i<HTTPrequestMax; i++){
    trace(T_WiFi,21,i);
    if(HTTPrequestStart[i] && (millis() - HTTPrequestStart[i]) > 900000UL){
      trace(T_WiFi,22,i);
      log("Incomplete HTTP request detected, id %d, restarting.", HTTPrequestId[i]);
      Boot::restart(Boot::Http);
    }
  }    

      // Purge any timed out authorization sessions.

  trace(T_WiFi,30);
  purgeAuthSessions();
 
  trace(T_WiFi,99);
  return 1000;
}

uint32_t HTTPreserve(uint16_t id, bool lock){
  trace(T_WiFi,100,id);
  if(HTTPrequestFree == 0 || HTTPlock) return 0;
  HTTPrequestFree--;
  for(int i=0; i<HTTPrequestMax; i++){
    trace(T_WiFi,101,i);
    if(HTTPrequestStart[i] == 0){
      HTTPrequestStart[i] = millis();
      HTTPrequestId[i] = id;
      if(lock){
        HTTPlock = HTTPrequestStart[i];
      }
      return HTTPrequestStart[i];
    }
  }
  return 0;
}

void HTTPrelease(uint32_t HTTPtoken){
  trace(T_WiFi,110);
  for(int i=0; i<HTTPrequestMax; i++){
    trace(T_WiFi,110,i);
    if(HTTPrequestStart[i] == HTTPtoken){
      HTTPrequestStart[i] = 0;
      HTTPrequestFree++;
      if(HTTPtoken == HTTPlock){
        HTTPlock = 0;
      }
    }
  }
}