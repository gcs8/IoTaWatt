#ifdef IOTAWATT_HOST_TEST
#include "host_wifi_deps.h"
#else
#include "IotaWatt.h"
#include "wifiRadio.h"
#endif
#include "monotonic.h"
#include "wifiSwitch.h"
#include <new>

// Seconds from the monotonic clock. Neither an NTP step nor millis() wrap
// should expire a trial or open a setup network.
static constexpr uint32_t portalWait = 30 * 60, portalDuration = 120, portalCap = 15 * 60;
static struct {
  uint32_t offline, attempted, restarted, portalSince, checked, trialSince;
  uint32_t lastSTA, gatewayDrop, setupUsed, lastIP;
  uint16_t backoff, modeWait;
  uint8_t misses;
  bool configured, pending, portal, cycling, mdns, llmnr;
  bool powerOffer, portalReady, probing, retryPortal;
} linkState;
uint32_t wifiRestarts, wifiReconnects;
static DNSServer* portalDNS;
static volatile bool gotIP;
static WiFiEventHandler ipHandler;

void wifiRefreshName(){
  if(!strcmp(WiFi.getHostname(), deviceName)) return; // hostname() also renews DHCP
  WiFi.hostname(deviceName);
  linkState.mdns = linkState.llmnr = false;
}

static void closePortal(uint32_t now);

static void resetGateway(uint32_t now){
  linkState.checked = now;
  linkState.probing = false;
  linkState.misses = 0;
}

static void startStation(uint32_t now){
  auto& s = linkState;
  if(s.portal || portalDNS) closePortal(now);
  s.retryPortal = false;
  s.pending = true;
  s.modeWait = 10;
  s.lastSTA = now;
  resetGateway(now);
  wifiConnectTime = localIP = 0;
  s.attempted = s.offline = s.restarted = s.portalSince = now;
  s.backoff = 5;
  radioMode(WIFI_STA);
}

void wifiStart(){
  WiFi.persistent(false);
  linkState.powerOffer = Boot::ledger.reason == Boot::PowerOn;
  ipHandler = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP&){ gotIP = true; });
  startStation(monotonicMillis() / 1000);
}

// Both the recovery form and Tools -> Wi-Fi try credentials in RAM. The
// SDK's default config stays the rollback copy, even across a power cut.
static String trialSSID;
static char* queuedKey;                 // owned until launch or cancellation
static uint64_t launchAfter;
bool wifiSwitching(){ return trialSSID.length() != 0; }

bool wifiSwitchStart(const String& ssid, const String& psk){
  if(wifiSwitching() || linkState.cycling || !(WiFi.getMode() & WIFI_STA)) return false;
  trialSSID = ssid;
  if(trialSSID != ssid){ trialSSID = ""; return false; }
  queuedKey = strdup(psk.c_str());
  if(!queuedKey){ trialSSID = ""; return false; }
  launchAfter = 0;
  linkState.pending = false;            // a corrected trial supersedes a queued rollback
  linkState.trialSince = monotonicMillis() / 1000;
  return true;
}

static void launchTrial(){
  resetGateway(linkState.trialSince);
  if(wifiConnectTime){
    linkState.offline = linkState.trialSince;
    if(!linkState.portal) linkState.portalSince = linkState.trialSince;
  }
  WiFi.disconnect(false, false); // don't mistake the old lease for a successful trial
  wifiConnectTime = localIP = 0;
  gotIP = false;
  WiFi.begin(trialSSID.c_str(), queuedKey);
  free(queuedKey);
  queuedKey = nullptr;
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
  free(queuedKey);
  queuedKey = nullptr;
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
      if(ssid.equals(n[F("ssid")].as<const char*>())){
        seen = true;
        if(WiFi.RSSI(i) > n[F("rssi")].as<int>()){ n[F("rssi")] = WiFi.RSSI(i); n[F("channel")] = WiFi.channel(i); }
      }
    }
    if(seen) continue;
    JsonObject n = list.add<JsonObject>();
    n[F("ssid")] = ssid;
    n[F("rssi")] = WiFi.RSSI(i);
    n[F("channel")] = WiFi.channel(i);
    n[F("open")] = WiFi.encryptionType(i) == ENC_TYPE_NONE;
  }
  WiFi.scanDelete();
  String out;
  serializeJson(doc, out);
  return out;
}

bool wifiPortalActive(){ return linkState.portalReady; }

void wifiPortalUsed(){ linkState.setupUsed = monotonicMillis() / 1000 + 1; }

static bool activeSetup(uint32_t now){
  // A remembered phone may associate without ever opening the setup page.
  return linkState.setupUsed && now + 1 - linkState.setupUsed < 60;
}

static void setupFailed(uint32_t now){
  closePortal(now);
  linkState.retryPortal = true;
  linkState.portalSince = now;
}

void wifiPortalPoll(){
  webPollSetupNetwork();
  if(queuedKey){
    // This runs before handleClient(). Start the grace period on the first
    // pass *after* send(202) returns, not when the request was accepted.
    const uint64_t now = monotonicMillis();
    if(!launchAfter) launchAfter = now + 500;
    else if(now >= launchAfter) launchTrial();
  }
  // DHCP can complete between service ticks. Retire a conflicting AP
  // before handleClient() sees the new LAN.
  if(gotIP && wifiPortalActive() && setupOverlap(WiFi.softAPIP(), WiFi.localIP(), WiFi.subnetMask()))
    closePortal(monotonicMillis() / 1000);
  if(portalDNS) portalDNS->processNextRequest();
  else if(linkState.portal && !wifiPortalActive() && WiFi.getMode() == WIFI_AP_STA){
    // A lease can arrive while the asynchronous mode request is pending.
    if(WiFi.status() == WL_CONNECTED && uint32_t(WiFi.localIP())){
      linkState.powerOffer = false;
      return closePortal(monotonicMillis() / 1000);
    }
    String ssid = String(F("iota")) + ESP.getChipId();
    size_t len = strlen(deviceName);
    const char* password = len >= 8 && len <= 63 ? deviceName : DEVICE_NAME;
    const IPAddress ap = wifiSetupAddress(linkState.lastIP, subnetMask);
    if(uint32_t(ap) && WiFi.softAPConfig(ap, ap, IPAddress(255,255,255,0)) &&
       WiFi.softAP(ssid.c_str(), password) && WiFi.softAPIP() == ap && webSetupNetwork()){
      linkState.powerOffer = false; // consume the boot offer only once setup is usable
      linkState.portalReady = true;
      log("WiFi: setup hotspot open at %s.", ap.toString().c_str());
      portalDNS = new (std::nothrow) DNSServer;
      if(!portalDNS || !portalDNS->start(53, F("*"), ap)){
        delete portalDNS;
        portalDNS = nullptr;             // manual access by address still works
        log("WiFi: captive DNS unavailable.");
      }
    } else setupFailed(monotonicMillis() / 1000);
  }
}

static void closePortal(uint32_t now){
  if(portalDNS){
    portalDNS->stop();
    delete portalDNS;
    portalDNS = nullptr;
  }
  webCloseSetupNetwork();
  if(wifiPortalActive()) log("WiFi: setup hotspot closed.");
  linkState.portalReady = linkState.portal = false;
  linkState.setupUsed = 0;
  // The one-time power-on window does not postpone the first admin window.
  linkState.portalSince = now - linkState.offline < portalWait ? linkState.offline : now;
  radioMode(WIFI_STA);
}

// Separate OFF and STA by a dispatch. An absent AP is not a reason to
// reboot the logger. The boot supervisor still covers a stuck loop.
static void cycleRadio(uint32_t now){
  radioMode(WIFI_OFF);
  linkState.cycling = true;
  linkState.restarted = now;
  resetGateway(now);
}

static void retryStation(uint32_t now){
  auto& s = linkState;
  // An outage alone must not expose an unprotected, configured unit.
  bool offer = (s.powerOffer && now - s.offline >= 60) ||
               (adminH1 && (s.retryPortal || now - s.portalSince >= portalWait));
  if(!s.portal && (!s.configured || offer) && (!s.retryPortal || now - s.portalSince >= 30)){
    // Repeated listener failures must not keep postponing STA attempts.
    if(!s.retryPortal){
      s.attempted = now;
      s.backoff = 30;
    }
    s.retryPortal = false;
    s.portal = true;
    s.portalSince = now;
    radioMode(WIFI_AP_STA);
    return;
  }
  if(!s.configured || activeSetup(now)) return;
  wifiRoamDisconnected(now - s.offline);
  // First reset after five minutes, then leave room for capped retries.
  const uint32_t interval = s.restarted > s.offline ? 900 : 300;
  if(!s.portal && now - s.restarted >= interval){
    cycleRadio(now);
    return;
  }
  if(now - s.attempted >= s.backoff){
    WiFi.reconnect();
    s.attempted = now;
    s.backoff = s.backoff < 150 ? 2 * s.backoff : 290; // leave dispatch margin below 5 min
  }
}

// On an empty ARP cache the first lookup only sends the request. Give
// lwIP a dispatch to receive the answer before counting a failed probe.
static bool renewForGateway(uint32_t now){
  auto& s = linkState;
  if(!s.probing && now - s.checked < 30) return false;
  if(gatewayReachable(!s.probing)){
    resetGateway(now);
    return false;
  }
  if(!s.probing){
    s.probing = true;
    s.checked = now;
    return false;
  }
  s.probing = false;
  if(++s.misses < 3) return false;
  resetGateway(now);
  // A router may be down while the local LAN works. At most one
  // reassociation an hour, never a radio cycle on ARP evidence alone.
  if(s.gatewayDrop && now - s.gatewayDrop < 3600) return false;
  s.gatewayDrop = now;
  return true;
}

static void pollStation(uint32_t now){
  auto& s = linkState;
  if(queuedKey) return;                 // keep the old link during the reply grace period
  if(s.cycling){
    wifiRestarts++;                    // count a restart attempt even if the SDK ignored OFF
    radioMode(WIFI_STA);
    s.cycling = false;
    s.pending = true;
    return;
  }
  if(s.portal && WiFi.getMode() == WIFI_STA && now - s.portalSince >= 10){
    // The asynchronous AP mode request may have been ignored.
    if(s.portalReady) closePortal(now);
    else setupFailed(now);
  }
  if(s.portal && s.configured && now - s.portalSince >= portalDuration &&
     (now - s.portalSince >= portalCap || (!wifiSwitching() && !activeSetup(now) && !WiFi.softAPgetStationNum())))
    closePortal(now);
  if(!(WiFi.getMode() & WIFI_STA)){
    // Failure to enter station mode is an SDK fault, unlike an absent AP.
    const uint32_t step = Boot::ledger.wifiBackoff;
    const uint32_t hours = step >= 5 ? 24 : 1U << step;
    if(now - s.lastSTA >= hours * 3600){
      log("WiFi: station mode unavailable for %u h, restarting.", hours);
      Boot::restart(Boot::Wifi);
    } else if(now - s.restarted >= s.modeWait){
      log("WiFi: station mode timeout, cycling radio.");
      if(s.portal) closePortal(now);
      cycleRadio(now);
      s.modeWait = s.modeWait == 10 ? 60 : 300;
    }
    return;
  }
  s.lastSTA = now;
  s.modeWait = 10;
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
    if(s.configured && !activeSetup(now)) WiFi.begin();
    s.attempted = now;
  }

  const uint32_t ip = WiFi.localIP();
  bool online = WiFi.status() == WL_CONNECTED && ip != 0;
  const bool trial = wifiSwitching();
  if(trial && !finishTrial(now, online)) return;
  if(!online || !wifiConnectTime || gotIP || ip != localIP) resetGateway(now);
  else if(renewForGateway(now)){
    log("WiFi: gateway not responding, renewing connection.");
    WiFi.disconnect(false, false);
    online = false;
  }
  if(!online){
    trace(T_WiFi,2);
    if(wifiConnectTime){
      log("WiFi disconnected.");
      wifiConnectTime = localIP = 0;
      s.attempted = s.offline = now;
      if(!s.portal) s.portalSince = now; // preserve the cap while a client is on the AP
      s.backoff = 5;
    }
    retryStation(now);
    return;
  }

  trace(T_WiFi,1);
  // A lease acquired after setup started may reveal an unknown network.
  if(s.portal && (trial || !activeSetup(now) || setupOverlap(WiFi.softAPIP(), ip, WiFi.subnetMask())))
    closePortal(now);
  s.powerOffer = s.retryPortal = false;
  if(!wifiConnectTime || ip != localIP || gotIP){
    gotIP = false;
    if(!wifiConnectTime || ip != localIP) s.mdns = s.llmnr = false;
    if(!wifiConnectTime){
      if(s.lastIP) ++wifiReconnects; // first association is not a reconnect
      wifiConnectTime = UTCtime();
      log("WiFi connected. SSID=%s, IP=%s, channel=%d, RSSI %ddb", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.RSSI());
    }
    s.lastIP = localIP = ip;           // keep the last network for offline setup
    gatewayIP = WiFi.gatewayIP();
    subnetMask = WiFi.subnetMask();
  }
  s.restarted = now;
  if(!s.mdns){
    MDNS.end();                         // also removes the old HTTP registration
    s.mdns = MDNS.begin(deviceName) && MDNS.addService("http", "tcp", 80);
  } else MDNS.update();
  if(!s.llmnr) s.llmnr = LLMNR.begin(deviceName); // core 3 replaces the prior listener
  if(!s.portal) wifiRoamConnected();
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
  for(int i=0; i<HTTPrequestMax; i++){
    trace(T_WiFi,101,i);
    if(HTTPrequestStart[i] == 0){
      HTTPrequestFree--;
      // Token 0 means "busy/unreserved"; use UINT32_MAX at millis()==0 so
      // (millis() - token) is 1 ms (never wraps backward to 0xFFFFFFFF and
      // trips the 15-min timeout in WiFiService).
      uint32_t token = millis();
      if(token == 0) token = UINT32_MAX;
      HTTPrequestStart[i] = token;
      HTTPrequestId[i] = id;
      if(lock){
        HTTPlock = token;
      }
      return token;
    }
  }
  return 0;
}

void HTTPrelease(uint32_t HTTPtoken){
  trace(T_WiFi,110);
  if(HTTPtoken == 0) return;
  for(int i=0; i<HTTPrequestMax; i++){
    trace(T_WiFi,110,i);
    if(HTTPrequestStart[i] == HTTPtoken){
      HTTPrequestStart[i] = 0;
      HTTPrequestFree++;
      if(HTTPtoken == HTTPlock){
        HTTPlock = 0;
      }
      break;
    }
  }
}