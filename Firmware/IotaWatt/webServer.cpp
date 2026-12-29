#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
#include "webServer.h"
#include "webui.h"
#else
#include "IotaWatt.h"
#include "uploaders/Uploader_Registry.h"
#include <lwip/tcp.h>
#include <include/ClientContext.h>
#endif
#include "webGuard.h"
#include "httpInput.h"
#include "unixSeconds.h"
#include "liveLogs.h"
#include "monotonic.h"
#include "health.h"
#include "logRotation.h"
#include "logHold.h"
#include "wifiSwitch.h"
#include "sdPath.h"
#include "editStage.h"
#include "configFile.h"
#include "theme.h"
#include "sdDelete.h"
#include "updateImage.h"
#include "webStream.h"
#ifdef IOTAWATT_LAB
#include "labDns.h"
#endif


/*
  This WebServer code is incorporated with very little modification.
  Very simple yet powerful.

  A few new handlers were added at the end, and appropriate server.on
  declarations define them in the Setup code.

  The server supports reading and writing files to/from the SDcard.
  It also serves up HTML files to a browser.  The configuration utility is
  index.htm in the root directory of the SD card.
  The server also came with a great editor utility which, if placed on the SD,
  can be used to edit the web pages or any other text file on the SDcard.
  
  Small parts of the code are imbedded elsewhere as needed in the preamble and Setup sections.
  and "handleClient()" is invoked as often as practical in Loop to keep it running.
  
  The author's copyright and license info follows:

  --------------------------------------------------------------------------------------------------
 
  SDWebServer - Example WebServer with SD Card backend for esp8266

  Copyright (c) 2015  . All rights reserved.
  This file is part of the ESP8266WebServer library for Arduino environment.

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 2.1 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

  Have a FAT Formatted SD Card connected to the SPI port of the ESP8266
  The web root is the SD Card root folder
  File extensions with more than 3 charecters are not supported by the SD Library
  File Names longer than 8 charecters will be truncated by the SD library, so keep filenames shorter
  index.htm is the default index (works on subfolders as well)

  upload the contents of SdRoot to the root of the SDcard and access the editor by going to http://esp8266sd.local/edit

  ----------------------------------------------------------------------------------------------------------------
*/

const char txtPlain_P[] PROGMEM = "text/plain";
const char appJson_P[]  PROGMEM = "application/json";
const char txtJson_P[]  PROGMEM = "text/json";

bool authenticate(authLevel level){
  if(auth(level)){
    return true;
  } 
  requestAuth();
  return false;
}

    /* handleRequest - basic gatekeeper to administrate authorization */

        // Refuse a request with 503 when the guard says so; log the refusals at most once a minute.

static void webGuardLog(){
  log("webServer: busy, refused %u request(s) for low memory (heap %u) and %u for coming too fast",
      webGuard.refusedHeap, ESP.getFreeHeap(), webGuard.refusedFast);
  webGuard.refusedHeap = webGuard.refusedFast = 0;
  webGuard.lastLogMs = millis();
  webGuard.logged = true;
}

static void webBusy(webGuardReason reason, bool report){
  if(reason == webGuardLowHeap) webGuard.refusedHeap++;
  else webGuard.refusedFast++;
  // Leave diagnostic refusals for a later log flush. Avoid SD work and
  // message formatting when even the small reply would be unsafe.
  if(report && (!webGuard.logged || millis() - webGuard.lastLogMs >= 60000UL)) webGuardLog();
  server.sendHeader(F("Retry-After"), String(webGuardRetryAfter(reason)));
  server.send(503, txtPlain_P, F("Busy, try again shortly\r\n"));
}

static bool webGuardRefuse(webGuardCost cost, bool charge){
  webGuardReason reason = webGuardCheck(webGuard, cost, ESP.getFreeHeap(), millis(),
                                        (uint32_t)server.client().remoteIP(), charge, ESP.getMaxFreeBlockSize());
  bool due = millis() - webGuard.lastLogMs >= 60000UL;
  if(reason == webGuardOK){
    if(cost != webDiagnostic && due && (webGuard.refusedHeap || webGuard.refusedFast)) webGuardLog();
    return false;
  }
  webBusy(reason, cost != webDiagnostic);
  return true;
}

static bool webGuardRefuse(const String& uri, bool charge = true){
  bool deviceOnly = uri == F("/status") && server.args() == 1 && server.hasArg(F("device"));
  return webGuardRefuse(webRequestCost(uri.c_str(), !hasSD || server.hasArg(F("stats"))), charge && !deviceOnly);
}

/*****************************************************************************************************
 * Requests that change something, sent by a browser from another web site, are refused (S28). The web
 * pages send X-IotaWatt-Request with every request (iotanav.js). Another site can't: a custom header
 * needs a CORS preflight, which this server never grants. Without it the request must not name another
 * site. Browsers send Origin with every POST ("null" if they hide the site) and usually Referer with a
 * GET. Sec-Fetch-Site says it best, but only HTTPS and localhost get it (#140), so it helps only behind
 * a proxy. Scripts and curl send none of these and work as before, with or without passwords. A typed
 * address doesn't either, but nothing tells it from a link on a page that hides its address, as every
 * HTTPS page does by default. So a browser's GET gets a page with a button instead, see confirmPage.
 * Covered: GETs and POSTs that change state. Read-only requests (Home Assistant's polling of /status
 * and /query among them) and PUT/DELETE (already preflighted) are unchanged.
 ****************************************************************************************************/

// hasArg takes a String: long keys would allocate even on unrelated HA polls.
static bool hasFlashArg(PGM_P key){
  for(int i = 0; i < server.args(); ++i) if(!strcmp_P(server.argName(i).c_str(), key)) return true;
  return false;
}

bool requestChangesState(const String& uri){
  if(server.method() == HTTP_POST){
    return uri == F("/auth") || uri == F("/edit") || uri == F("/wifi");
  }
  if(server.method() == HTTP_GET){
    if(uri == F("/command")){
#ifdef IOTAWATT_LAB
      if(hasFlashArg(PSTR("lab"))) return true;
#endif
      return server.hasArg(F("restart")) || server.hasArg(F("disconnect")) ||
             server.hasArg(F("deletelog")) || server.hasArg(F("rotatelogs")) || server.hasArg(F("safemode")) ||
             hasFlashArg(PSTR("resetintegration"));
    }
  }
  return false;
}

// Never answer 403. Some intrusion protection takes one for an attack and cuts the
// computer that gets it off from the meter for minutes (#195). 428 means that our
// header or a confirmation is missing, 423 a protected file or an action that needs
// an admin password. Neither may be cached or makes a browser ask for a login.

// What this request's head had (webEarlyCheck): 1 an Origin or Referer, 2 a browser's User-Agent.
static uint8_t webSender = 0;

// The answer to a browser that asks for a change with a plain GET: nothing done,
// and a button that sends the same request with our header. 428, so that a script
// with a browser's User-Agent notices. The address is only shown as text. The
// button waits after every change of windows: a page on top could catch the first
// half of a double click. fetch() refuses an address with a login in it, hence
// origin. tools/theme-dev/cross_site.mjs (main) tries this text.
static const char confirmPage[] PROGMEM = R"page(<!doctype html><html lang=en><meta name=viewport content=width=device-width><title>Confirm</title><link rel=icon href=data:,><style>*{color-scheme:dark light;font:1.2rem system-ui;overflow-wrap:anywhere}</style><h1>Send this?</h1><p id=q><p id=r role=status>Nothing done. No JavaScript: use the meter's pages. Scripts: send X-IotaWatt-Request: 1<p><button id=b hidden>Send</button><script>
var t,u=location.search,s=x=>r.textContent=x
q.append(u);s("Nothing done yet. A link on another site can open this page.")
b.hidden=0;(onfocus=()=>{b.disabled=1;clearTimeout(t);t=setTimeout(()=>b.disabled=0,700)})()
b.onclick=async()=>{onfocus=null;b.disabled=1;s("Sending")
try{let a=await fetch(location.origin+"/command"+u,{headers:{"X-IotaWatt-Request":1}}),x=await a.text();s((a.ok?"Done":"Failed")+(x&&": "+x));b.disabled=a.ok}catch{s("No answer. Check the meter first.")}}
</script>)page";

// Is url http(s)://<Host>, port included? A Referer goes on with a path.
static bool webOwnSite(const String& url, bool path){
  const char* p = url.c_str();
  if(strncmp_P(p, PSTR("http"), 4)) return false;
  p += p[4] == 's' ? 5 : 4;
  const String& host = server.header(F("Host"));   // hostHeader() is an earlier request's on /edit
  if(strncmp_P(p, PSTR("://"), 3) || !host.length() || strncasecmp(p+3, host.c_str(), host.length())) return false;
  p += 3 + host.length();
  return !*p || (path && (*p == '/' || *p == '?' || *p == '#'));
}

bool requestConfirmed(){
  if(server.hasHeader(F("X-IotaWatt-Request"))) return true;
  const String& origin = server.header(F("Origin"));
  const String& referer = server.header(F("Referer"));
  const String& site = server.header(F("Sec-Fetch-Site"));
  // A long Referer can be lost for want of memory. That is not a request without one.
  bool own = origin.length() ? webOwnSite(origin, false) : referer.length() ? webOwnSite(referer, true) : !(webSender & 1);
  if(own && !site.equals(F("cross-site")) && !site.equals(F("same-site"))){
    if(server.method() != HTTP_GET || !(webSender & 2)) return true;
    server.sendHeader(F("X-Frame-Options"), F("DENY"));
    server.keepAlive(false);  // a browser repeats a GET by itself if a connection it used before dies
    server.send_P(428, PSTR("text/html"), confirmPage, sizeof confirmPage - 1);
    return false;
  }
  server.send(428, txtPlain_P, F("Refused: a change requested by another web site. Use the IoTaWatt's own pages."));
  return false;
}

/*****************************************************************************************************
 * S37: the routes and the login level each needs, in one table. The router dispatches from it, and the
 * server's request hook (below) reads the same levels to refuse a request before any work is done, so
 * a route's level is stated once. Data plane (readings, status) = authUser; everything else (control
 * plane) = authAdmin (Docs/api.rst). A route with no handler is served by its own server.on() (uploads)
 * and is listed for its level. Paths not in the table are SD files: sdLevel().
 ****************************************************************************************************/

typedef void (*webHandler)();
struct webRoute { const char* uri; HTTPMethod method; authLevel level; webHandler fn; };
#ifdef IOTAWATT_EMBED_WEBUI
static void handleInfo();
static const char rInfo[]     PROGMEM = "/api/v1/info";
#endif
static void handleMetrics();
static const char rMetrics[]  PROGMEM = "/metrics";
static const char rStatus[]   PROGMEM = "/status";
static const char rVcal[]     PROGMEM = "/vcal";
static const char rCommand[]  PROGMEM = "/command";
static const char rList[]     PROGMEM = "/list";
static const char rEdit[]     PROGMEM = "/edit";
// The same deletion as DELETE /edit. Some intrusion protection cuts a computer
// off after any HTTP DELETE. Older firmware has nothing here and answers 404.
static const char rRemove[]   PROGMEM = "/api/v1/remove";
static void handleRemove();
static const char rFeedList[] PROGMEM = "/feed/list.json";
static const char rFeedData[] PROGMEM = "/feed/data.json";
static const char rAuth[]     PROGMEM = "/auth";
static const char rNullreq[]  PROGMEM = "/nullreq";
static const char rQuery[]    PROGMEM = "/query";
static const char rDSTtest[]  PROGMEM = "/DSTtest";
static const char rWifi[]     PROGMEM = "/wifi";
static const char rWifiScan[] PROGMEM = "/wifi/scan";
static const char rUpdUpload[] PROGMEM = "/update/upload";
static const char rUpdMode[]  PROGMEM = "/update/mode";
static const char rUpdSD[]    PROGMEM = "/update/sd";

static const webRoute webRoutes[] PROGMEM = {
  {rStatus,   HTTP_GET,    authUser,  handleStatus},
#ifdef IOTAWATT_EMBED_WEBUI
  {rInfo,     HTTP_GET,    authUser,  handleInfo},
#endif
  {rMetrics,  HTTP_GET,    authMetrics, handleMetrics},
  {rVcal,     HTTP_GET,    authAdmin, handleVcal},
  {rCommand,  HTTP_GET,    authAdmin, handleCommand},
  {rList,     HTTP_GET,    authAdmin, printDirectory},        // control plane (Files): see Docs/api.rst
  {rEdit,     HTTP_DELETE, authAdmin, handleDelete},
  {rRemove,   HTTP_POST,   authAdmin, handleRemove},
  {rEdit,     HTTP_PUT,    authAdmin, handleCreate},
  {rEdit,     HTTP_POST,   authAdmin, nullptr},               // SD upload: server.on() (Setup.cpp)
  {rFeedList, HTTP_GET,    authUser,  handleGetFeedList},
  {rFeedData, HTTP_GET,    authUser,  handleGetFeedData},
  {rAuth,     HTTP_POST,   authAdmin, handlePasswords},
  {rNullreq,  HTTP_GET,    authUser,  returnOK},
  {rQuery,    HTTP_GET,    authUser,  handleQuery},
  {rDSTtest,  HTTP_GET,    authAdmin, handleDSTtest},         // a diagnostic, not data
  {rWifi,     HTTP_POST,   authAdmin, handleWifiChange},      // control plane (wifiSwitch.h)
  {rWifiScan, HTTP_GET,    authAdmin, handleWifiScan},
  {rUpdUpload, HTTP_POST,  authAdmin, nullptr},               // local firmware update: server.on() (Setup.cpp)
  {rUpdMode,  HTTP_POST,   authAdmin, handleUpdateMode},
  {rUpdSD,    HTTP_POST,   authAdmin, handleUpdateSD},
};

static bool webRouteFind(const char* uri, HTTPMethod method, webRoute& found){
  for(size_t i = 0; i < sizeof(webRoutes) / sizeof(webRoutes[0]); i++){
    webRoute r;
    memcpy_P(&r, &webRoutes[i], sizeof r);
    if(r.method == method && strcmp_P(uri, r.uri) == 0){
      found = r;
      return true;
    }
  }
  return false;
}

        // The level an SD (or ESP) file needs, from its path. The SD card (FAT) ignores case, so do the
        // checks (S3). Root files, /user/ and /themes/ are user-readable; /config* and every other
        // folder need the admin login, as do the ESP's files (/esp_spiffs/: settings, S25). A folder
        // serves its index.htm: loadFromSdCard() asks again with that path.

authLevel sdLevel(const String& path){
  // Without a copy: one that failed for lack of memory would look like a root file.
  const char* name = path.c_str();
  if(*name == '/') ++name;
  if(!strncasecmp_P(name, PSTR("config"), 6)) return authAdmin;
  if(!strncasecmp_P(name, PSTR("user/"), 5) || !strncasecmp_P(name, PSTR("themes/"), 7)) return authUser;
  return strchr(name, '/') ? authAdmin : authUser;
}

#ifdef IOTAWATT_EMBED_WEBUI
// Names that belong to the firmware, with their .gz and .src forms and all that
// is below any of these. A file on the card never answers there. FAT ignores
// case. On a match, rest is what follows the name.
enum Reserved : uint8_t { notReserved, recoveryPage, loginStep, themeClient };
static Reserved reserved(const char* path, const char*& rest){
  static const char names[][21] PROGMEM = {"/recovery", "/login", "/steadfast-api.v1.js"};
  for(uint8_t i = 0; i < sizeof names / sizeof names[0]; ++i){
    const size_t n = strlen_P(names[i]);
    if(strncasecmp_P(path, names[i], n)) continue;
    const char* end = rest = path + n;
    for(;;){
      if(!strncasecmp_P(end, PSTR(".gz"), 3)) end += 3;
      else if(!strncasecmp_P(end, PSTR(".src"), 4)) end += 4;
      else break;
    }
    if(!*end || *end == '/') return Reserved(i + 1);
  }
  return notReserved;
}

// The name itself, also written as a folder.
static bool itself(const char* rest){
  return !*rest || !strcmp_P(rest, PSTR("/")) || !strcasecmp_P(rest, PSTR("/index.htm"));
}
#endif

authLevel webLevel(const String& uri, HTTPMethod method){
  webRoute r;
  if(webRouteFind(uri.c_str(), method, r)){
    if(r.fn == handleMetrics && hasSD && metricsAccess() == MetricsAccess::Open) return authOpenMetrics;
    return r.level;
  }
#ifdef IOTAWATT_EMBED_WEBUI
  const char* rest;
  if(const Reserved owner = reserved(uri.c_str(), rest))
    return (owner == recoveryPage && itself(rest)) || (owner == themeClient && !*rest) ? authUser : authAdmin;
#endif
  return sdLevel(uri);
}

static void unavailable(){
  server.sendHeader(F("Retry-After"), F("60"));
  server.send(503, txtPlain_P, F("Unavailable during recovery"));
}

// A routed station peer can have the same address as a setup client, and
// DHCP can hand the station the AP's old address. Bind *listeners* so lwIP
// filters ingress and routes replies (including SYN-ACK) on the right netif.
// Accepted sockets inherit this binding even after their listener closes.
static uint32_t setupIP;
#ifndef IOTAWATT_HOST_TEST
// Core 3.1.2 exposes the server and client, but not their PCBs. Form typed
// pointers to protected base members, without downcasting the core objects.
struct WebListener : WiFiServer {
  using WiFiServer::WiFiServer;
  static tcp_pcb*& pcb(WiFiServer& s){ return s.*&WebListener::_listen_pcb; }
};
struct WebConnection : WiFiClient {
  static tcp_pcb* pcb(WiFiClient& c){
    auto ctx = c.*&WebConnection::_client;
    return ctx ? ctx->getPCB() : nullptr;
  }
  static uint8_t index(WiFiClient& c){
    auto p = pcb(c);
    return p ? p->netif_idx : NETIF_NO_INDEX;
  }
};
static tcp_pcb* setupListener;

void webStartStation(){
  server.begin();
  // The station may still be coming up. lwIP 2 netif_get_index = num + 1;
  // the ESP8266 glue uses STATION_IF and SOFTAP_IF as its netif numbers.
  if(auto pcb = WebListener::pcb(server.getServer())) pcb->netif_idx = STATION_IF + 1;
}

void webCloseSetupNetwork(){
  if(setupListener) tcp_close(setupListener);
  setupListener = nullptr;
  setupIP = 0;
}

bool webSetupNetwork(){
  IPAddress ap = WiFi.softAPIP();
  auto& http = server.getServer();
  if(!uint32_t(ap) || !WebListener::pcb(http)) return false;
  WebListener setup(ap, http.port());
  setup.begin(http.port(), 2);
  auto& pcb = WebListener::pcb(setup);
  if(!pcb) return false;
  pcb->netif_idx = SOFTAP_IF + 1;
  // Keep WiFiServer's accept callback but enqueue on the same HTTP server.
  // No yield between begin() and transfer; no reference to the temporary.
  tcp_arg(pcb, &http);
  setupListener = pcb;
  pcb = nullptr;
  setupIP = ap;
  return true;
}
#else
bool webSetupNetwork(){ setupIP = WiFi.softAPIP(); return setupIP != 0; }
void webCloseSetupNetwork(){ setupIP = 0; }
#endif

void webPollSetupNetwork(){
  // Poll recovery between requests too: HA may only ask every 30 s.
  static uint32_t sampled;
  uint32_t now = millis();
  if((webGuard.heavy.shed || webGuard.poll.shed) && now - sampled >= 250){
    sampled = now;
    webGuard.sample(ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), now);
  }
  OTA::expire();
}

// Keep credential entry on the AP's own origin, never a captive probe URL.
static void setupPage(){
  const String host = IPAddress(setupIP).toString();
  if(!host.length() || server.hostHeader() != host || server.uri() != F("/")){
    server.sendHeader(F("Location"), String(F("http://")) + host + '/');
    server.send(302, txtPlain_P, "");
    return;
  }
  if(!hasSD) return unavailable();
  if(!authenticate(authAdmin)) return;
  wifiPortalUsed();
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.sendHeader(F("X-Frame-Options"), F("DENY"));
  // Serve the notice and form from flash without allocating a page-sized String.
  static const char page[] PROGMEM =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>" IOTAWATT_PRODUCT " Wi-Fi</title><style>body{font:1rem system-ui;margin:2rem auto;"
    "max-width:22rem;padding:1rem}input,button{display:block;margin:.4rem 0 1rem;"
    "padding:.6rem;font:inherit;width:100%;box-sizing:border-box}</style>"
    "<h1>" IOTAWATT_PRODUCT " Wi-Fi</h1><p>Connect to a 2.4 GHz network. Settings are saved only after a successful connection.</p>"
    "<form method=post action=/wifi><label>Network name<input name=ssid maxlength=32 required autocapitalize=none></label>"
    "<label>Password (blank for open networks)<input name=psk type=password maxlength=64 autocomplete=off></label>"
    "<button>Connect</button></form>"
    "<footer>"
    "© 2017–2021 IoTaWatt, Inc. · Steadfast changes © 2026 gcs8 · "
    "<a href=\"https://github.com/gcs8/IoTaWatt/blob/main/LICENSE\" target=\"_blank\" rel=\"noopener noreferrer\">GPL-3.0</a>, "
    "no warranty · Not affiliated with IoTaWatt, Inc."
    "<details><summary>License summary</summary>"
    "You may copy, modify and redistribute Steadfast under the GNU General Public License version 3.</details>"
    "</footer></html>";
  server.send_P(200, PSTR("text/html"), page, sizeof(page) - 1);
}

#ifdef IOTAWATT_EMBED_WEBUI
namespace Theme { static bool dispatch(const String& uri); static bool gone(const char* path); }
#endif

void handleRequest(){
        // B142: only the heap is checked before the login. A 401 challenge reaches no handler, so it
        // costs the caller nothing: Home Assistant authenticates every request, and the guard used to
        // spend its burst twice over that way. The bucket is charged once a handler is about to run.
        // S37: then the login, before any other work: a request that needs one and hasn't got it gets
        // its 401 here (or earlier, in the request hook), whatever it asks for.
  String uri = server.uri();
  HTTPMethod method = server.method();
  // The PCB can disappear while the core reads headers after the hook.
  const uint8_t ingress = WebConnection::index(server.client());
  // Never substitute a partial reply for HA's wifi, inputs or datalogs.
  // Check the same budget and login before consulting the restart cap.
  if(ingress == STATION_IF + 1 && method == HTTP_GET && uri == F("/status") &&
     (!server.args() || (server.args() == 1 && server.hasArg(F("stats"))))){
    webGuard.sample(ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), millis());
    if((server.args() || !hasSD) ? webGuard.heavy.shed : webGuard.poll.shed){
      if(webGuardRefuse(webDiagnostic, false) || !authenticate(webLevel(uri, method))) return;
      const uint8_t degraded = Boot::ledger.pressureDegraded();
      if(!degraded) return webBusy(webGuardLowHeap, true);
      if(webGuardRefuse(webDiagnostic, true)) return;
      static const char body[][36] PROGMEM = {
        R"({"stats":{"pressure_degraded":1}})",
        R"({"stats":{"pressure_degraded":2}})",
        R"({"stats":{"pressure_degraded":3}})"
      };
      static const char noFlash[][56] PROGMEM = {
        R"({"stats":{"pressure_degraded":1,"flash_unusable":true}})",
        R"({"stats":{"pressure_degraded":2,"flash_unusable":true}})",
        R"({"stats":{"pressure_degraded":3,"flash_unusable":true}})"
      };
      const char* reply = spiffsUnavailable() ? noFlash[degraded - 1] : body[degraded - 1];
      return server.send_P(200, appJson_P, reply, strlen_P(reply));
    }
  }
  if(webGuardRefuse(uri, false)) return;                            // B142: heap only
  if(ingress == SOFTAP_IF + 1){
    if(!wifiPortalActive()) return server.client().stop();
    if(method == HTTP_GET) return setupPage();
    const String host = IPAddress(setupIP).toString();
    const String origin = server.header(F("Origin"));
    if(method != HTTP_POST || uri != F("/wifi") || !host.length() || server.hostHeader() != host ||
       !origin.startsWith(F("http://")) || origin.length() != 7 + host.length() || !origin.endsWith(host)){
      server.send(428, txtPlain_P, F("Use the setup page."));
      return;
    }
  } else if(ingress != STATION_IF + 1) return server.client().stop();
  if( ! authenticate(webLevel(uri, method))) return;                // S37: the login, before anything else
#ifdef IOTAWATT_EMBED_WEBUI
  if(Theme::dispatch(uri)) return;
#endif
  if(!hasSD){
    // A flash login can use RAM diagnostics. SD-dependent work still
    // returns 503; in particular never accept a cardless password edit.
    if(method == HTTP_GET && uri == F("/status")){
      if(!webGuardRefuse(uri)) handleStatus();
    }
#ifdef IOTAWATT_EMBED_WEBUI
    else if(method == HTTP_GET && !strcmp_P(uri.c_str(), rInfo)){
      if(!webGuardRefuse(uri)) handleInfo();
    }
#endif
    else if(method == HTTP_GET && uri == F("/metrics") &&
            (authOptions.token || authOptions.mode == ReadMode::Open)){
      if(!webGuardRefuse(uri)) handleMetrics();
    }
    else if(method != HTTP_GET || !loadFromSdCard(uri)) unavailable();
    return;
  }
  if(requestChangesState(uri) && ! requestConfirmed()) return;      // S28
  if((Boot::ledger.tier == Boot::Restricted || logFailed) &&
     (uri == F("/feed") || uri.startsWith(F("/feed/")))){
    unavailable();
    return;
  }
  webRoute route;
  if(webRouteFind(uri.c_str(), method, route) && route.fn){
    if(webGuardRefuse(uri)) return;                                 // B142: this handler takes the token
    route.fn();
    return;
  }

  if(loadFromSdCard(uri)){
    return;
  }
  
  trace(T_WEB,12); 
#ifdef IOTAWATT_EMBED_WEBUI
  if(method == HTTP_GET && Theme::gone(uri.c_str())) return;
#endif
  String message = F("Not found: ");
  message += (server.method() == HTTP_GET) ? F("GET") : F("POST");
  message += F(", URI: ");
  message += server.uri();
  server.send(404, txtPlain_P, message);
}

/*****************************************************************************************************
 * S37: refuse a request before the library reads its body. The library reads a POST's whole body into
 * memory before any handler runs, and keeps reading an upload's body after its handler refused it;
 * meanwhile the main loop doesn't sample or log, and after 300 s the datalog WDT restarts the device.
 * So the server's request hook (core 3, set in Setup.cpp) calls webEarlyCheck() right after the
 * request line, with the complete buffered head. The login is
 * decided from it (authDecide: reused by every later check of the request), and a request with a body
 * that may not proceed is answered and closed at once. A request without a body is left to the router,
 * which answers it in the usual way (the connection stays open for the client's retry).
 *
 * Preserve the existing body limits for non-streamed POSTs.
 ****************************************************************************************************/

#define WEB_MAX_POST_BODY (3UL * 8192UL + 64UL)   // admin, including URL encoding
#define WEB_MAX_USER_BODY 1024UL                   // user level: no page posts there at all

        // The header block the hook can see: the bytes after the request line. A
        // request with no headers starts with the blank line itself. Only the values used are copied.

static void webTrimRange(const char* block, size_t& v, size_t& vEnd){
  while(v < vEnd && (block[v] == ' ' || block[v] == '\t')) v++;
  while(vEnd > v && (block[vEnd-1] == ' ' || block[vEnd-1] == '\t')) vEnd--;
}

static String webHeaderValue(const char* block, size_t v, size_t vEnd){
  webTrimRange(block, v, vEnd);
  String value;
  value.concat(block + v, vEnd - v);                     // one copy, no per-byte growth
  return value;
}

webHeaders webPeekHeaders(const char* block, size_t len){
  webHeaders h;
  if( ! block) return h;
  if(len >= 2 && block[0] == '\r' && block[1] == '\n'){   // no headers: the blank line right away
    h.complete = true;
    h.length = 2;
    return h;
  }
  size_t end = 0;
  for(size_t i = 0; i + 3 < len; i++){
    if(block[i] == '\r' && block[i+1] == '\n' && block[i+2] == '\r' && block[i+3] == '\n'){ end = i + 4; break; }
  }
  if( ! end) return h;                                  // not all here yet
  h.complete = true;
  h.length = end;
  size_t line = 0;
  bool seenContentLength = false, seenType = false;
#ifdef IOTAWATT_XFER
  bool seenConfirmation = false;
#endif
  while(line + 2 < end){
    size_t eol = line;
    while(eol + 1 < end && ! (block[eol] == '\r' && block[eol+1] == '\n')) eol++;
    size_t colon = line;
    while(colon < eol && block[colon] != ':') colon++;
    if(colon < eol){
      size_t nameLen = colon - line;
      const char* name = block + line;
      if(nameLen == 13 && strncasecmp_P(name, PSTR("Authorization"), 13) == 0) h.authorization = webHeaderValue(block, colon + 1, eol);
      else if(nameLen == 14 && strncasecmp_P(name, PSTR("Content-Length"), 14) == 0){
        size_t v = colon + 1, vEnd = eol;
        webTrimRange(block, v, vEnd);
        uint32_t parsed = 0;
        for(size_t k = v; k < vEnd; ++k){
          char c = block[k];
          if(c < '0' || c > '9'){
            parsed = UINT32_MAX;
            break;
          }
          uint32_t d = uint32_t(c - '0');
          if(parsed > (UINT32_MAX - d) / 10u){
            parsed = UINT32_MAX;
            break;
          }
          parsed = parsed * 10u + d;
        }
#ifdef IOTAWATT_XFER
        if(seenContentLength || v == vEnd) h.ambiguous = true;
#endif
        if(seenContentLength || v == vEnd || parsed > INT32_MAX) h.badLength = true;
        if(seenContentLength && parsed != h.contentLength) h.contentLength = UINT32_MAX;
        else h.contentLength = parsed;
        seenContentLength = true;
      }
      else if((nameLen == 6 && !strncasecmp_P(name, PSTR("Origin"), 6)) ||
              (nameLen == 7 && !strncasecmp_P(name, PSTR("Referer"), 7))) h.sender |= 1;
      // Every browser's starts like this, for pages, images and fetch() alike. A page can't change it
      // without a preflight. Accept wouldn't do: only a page's own load asks for text/html.
      else if(nameLen == 10 && !strncasecmp_P(name, PSTR("User-Agent"), 10)){
        size_t v = colon + 1, vEnd = eol;
        webTrimRange(block, v, vEnd);
        if(vEnd - v >= 8 && !memcmp_P(block + v, PSTR("Mozilla/"), 8)) h.sender |= 2;
      }
      else if(nameLen == 12 && strncasecmp_P(name, PSTR("Content-Type"), 12) == 0){
        size_t v = colon + 1, vEnd = eol;
        webTrimRange(block, v, vEnd);
        if(seenType) h.badLength = true; // never grant the stream exemption on an ambiguous type
        seenType = true;
        h.multipart |= vEnd-v >= 10 && !memcmp_P(block+v,PSTR("multipart/"),10);
        h.encoded |= vEnd-v >= 33 && !strncasecmp_P(block+v,PSTR("application/x-www-form-urlencoded"),33);
      }
      else if(nameLen == 17 && strncasecmp_P(name, PSTR("Transfer-Encoding"), 17) == 0){
        size_t v = colon + 1, vEnd = eol;
        webTrimRange(block, v, vEnd);
        h.badLength = h.chunked = true; // supersedes Content-Length, and the core decodes none
#ifdef IOTAWATT_XFER
        h.ambiguous = true;
      }
      else if(nameLen == 18 && !strncasecmp_P(name, PSTR("X-IotaWatt-Request"), 18)){
        if(seenConfirmation) h.ambiguous = true;
        seenConfirmation = true;
        h.confirmed = webHeaderValue(block, colon + 1, eol) == F("1");
      }
      else if(nameLen == 17 && !strncasecmp_P(name, PSTR("X-IotaWatt-SHA256"), 17)){
        if(h.expected.length()) h.ambiguous = true;
        h.expected = webHeaderValue(block, colon + 1, eol);
        if(h.expected.length() != 64) h.ambiguous = true;
        for(unsigned i=0; i<h.expected.length(); ++i){
          char c = h.expected[i];
          if(!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) h.ambiguous = true;
        }
#endif
      }
    }
    line = eol + 2;
  }
  return h;
}

        // A refused request's connection is closed. First what has already arrived is read and dropped:
        // closing with unread data makes TCP answer with a reset, which can make the client lose the 401
        // it was just sent (a browser then shows "connection reset" instead of asking for the password).
        // Only what is already here: nothing more of the body is waited for.

static void drainReceived(WiFiClient& client){
  uint8_t drop[128];
  for(int i = 0; i < 64 && client.available() > 0; i++){  // at most 8 KB: a few packets
    if(client.read(drop, sizeof drop) <= 0) break;
  }
}

void webCloseRefused(WiFiClient& client){
  drainReceived(client);
  client.stop();
}

static void uploadEnded(){
  log("Updater: firmware upload ended without installation; logging continues.");
}

static HTTPMethod webMethod(const char* name){
  if(strcmp_P(name, PSTR("POST")) == 0) return HTTP_POST;
  if(strcmp_P(name, PSTR("PUT")) == 0) return HTTP_PUT;
  if(strcmp_P(name, PSTR("DELETE")) == 0) return HTTP_DELETE;
  if(strcmp_P(name, PSTR("PATCH")) == 0) return HTTP_PATCH;
  if(strcmp_P(name, PSTR("HEAD")) == 0) return HTTP_HEAD;
  if(strcmp_P(name, PSTR("OPTIONS")) == 0) return HTTP_OPTIONS;
  return HTTP_GET;
}

webEarlyAction webEarlyCheck(const char* method, const String& path, const char* block, size_t len,
                             uint32_t remoteIP, size_t& headerLength){
  webHeaders h = webPeekHeaders(block, len);
  headerLength = h.length;
  webSender = h.complete ? h.sender : 3;                // HttpInput waits for the whole head. If not: assume the worst
  if( ! h.complete) return webEarlyContinue;            // the router decides, as before
  authDecide(method, path, h.authorization, remoteIP);
  HTTPMethod m = webMethod(method);
  if((m == HTTP_POST || m == HTTP_PUT || m == HTTP_PATCH || m == HTTP_DELETE) &&
     ((h.multipart && !h.contentLength) || ((h.multipart || h.encoded) && h.badLength))){
    // A bodyless Digest probe still needs a challenge, never a body read.
    return auth(webLevel(path,m)) ? webEarlyBadForm : webEarlyRefuse;
  }
  if( ! h.contentLength && ! h.chunked) return webEarlyContinue;   // no body: the router answers
  authLevel level = webLevel(path, m);
  if( ! auth(level)) return webEarlyRefuse;
  if(!strcmp_P(path.c_str(), rRemove)) return webEarlyBadForm;     // takes no body
  webRoute route;
  bool upload = webRouteFind(path.c_str(), m, route) && ! route.fn && h.multipart;   // streamed to the SD card
  if(upload){
    // The handler refuses these too, but only after a wait for the file part.
    if(!strcmp_P(path.c_str(), rUpdUpload)){
      if(!adminH1) return webEarlyNoPassword;
      if(h.contentLength > OTA::MaxBytes + 4096) return webEarlyTooLarge;
    }
    return webEarlyContinue;
  }
  uint32_t limit = level == authAdmin ? WEB_MAX_POST_BODY : WEB_MAX_USER_BODY;      // a body held in memory
  if(h.chunked || h.contentLength > limit) return webEarlyTooLarge;
  return webEarlyContinue;
}

#ifdef IOTAWATT_XFER
#include "xfer.h"
#endif
#ifdef CORE_3_0
static ESP8266WebServer::ClientFuture editRequest(WiFiClient& client);
ESP8266WebServer::ClientFuture webRequestHook(const String& method, const String& url, WiFiClient* client,
                                              ESP8266WebServer::ContentTypeFunction){
  authRequestReset();                                   // a new request: nothing of the last one carries over
  webSender = 0;
  // Upload handlers bypass handleRequest(). Do not expose them (or other
  // maintenance routes) on the setup network, even during mode changes.
  const uint8_t ingress = WebConnection::index(*client);
  if(ingress == SOFTAP_IF + 1){
    if(!wifiPortalActive() || !(method == F("GET") || (method == F("POST") && url == F("/wifi"))))
      return ESP8266WebServer::CLIENT_MUST_STOP;
  } else if(ingress != STATION_IF + 1 || !WiFi.isConnected() ||
            !uint32_t(client->localIP()) || client->localIP() != WiFi.localIP()){
    return ESP8266WebServer::CLIENT_MUST_STOP;
  }
#ifdef IOTAWATT_XFER
  if(url.startsWith(F("/xfer/"))){
    int code = ingress == STATION_IF + 1 ? Xfer::take(method,url,*client) : 404;
    if(!code) return ESP8266WebServer::CLIENT_IS_GIVEN;
    Xfer::reply(*client,code);
    return ESP8266WebServer::CLIENT_MUST_STOP;
  }
#endif
  if(method == F("POST") && url == F("/edit")){
    return editRequest(*client);
  }
  size_t headerLength = 0;
  webEarlyAction action = webEarlyCheck(method.c_str(), url, HttpInput::data(*client), HttpInput::size(*client),
                                        (uint32_t)client->remoteIP(), headerLength);
  if(action == webEarlyContinue) return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
  String reply;
  if(action == webEarlyBadForm){
    HttpInput::refuse(*client,400);
    return ESP8266WebServer::CLIENT_MUST_STOP;
  }
  if(action == webEarlyRefuse){
    reply = F("HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: ");
    reply += authChallenge();
    reply += F("\r\nContent-Type: text/html\r\nContent-Length: 14\r\nConnection: close\r\n\r\nIoTaWatt-Login");
  }
  else if(action == webEarlyNoPassword){
    reply = F("HTTP/1.1 423 Locked\r\nContent-Type: text/plain\r\nContent-Length: 49\r\nConnection: close\r\n\r\n"
              "Set an admin password before using local updates.");
  }
  else {
    reply = F("HTTP/1.1 413 Payload Too Large\r\nContent-Type: text/plain\r\nContent-Length: 24\r\nConnection: close\r\n\r\nRequest body too large\r\n");
  }
  if(!HttpInput::head.available()) client->peekConsume(headerLength);
  client->write(reply.c_str(), reply.length());
  webCloseRefused(*client);                             // drop what arrived of the body, then close
  return ESP8266WebServer::CLIENT_MUST_STOP;            // the library reads nothing more
}
#endif

void returnOK() {
  server.send(200, txtPlain_P, "");
}

void returnFail(String msg, int HTTPcode) {
  server.send(HTTPcode, txtPlain_P, msg + "\r\n");
}

        // Content type from the file name's extension; fallback when it isn't one of these.
        // The table is in flash (PROGMEM): on the ESP8266 plain string constants take RAM.

static const struct { char ext[13]; char type[26]; } contentTypes[] PROGMEM = {
  {".htm", "text/html"}, {".css", "text/css"}, {".js", "application/javascript"},
  {".png", "image/png"}, {".gif", "image/gif"}, {".jpg", "image/jpeg"}, {".ico", "image/x-icon"},
  {".xml", "text/xml"}, {".pdf", "application/pdf"}, {".zip", "application/zip"},
  {".svg", "image/svg+xml"}, {".json", "application/json"}, {".mjs", "text/javascript"},
  {".woff2", "font/woff2"}, {".webp", "image/webp"}, {".txt", "text/plain; charset=utf-8"},
  {".webmanifest", "application/manifest+json"}
};

static PGM_P contentType(const String& path){
  const char* ext = strrchr(path.c_str(), '.');
  if(ext) for(auto& t : contentTypes){
    if(!strcasecmp_P(ext, t.ext)) return t.type;
  }
  return txtPlain_P;
}

// Match a coding, not a substring. An explicit gzip weight must be positive.
static bool acceptsGzip(const String& header){
  const char* p = header.c_str();
  while(*p){
    while(*p == ' ' || *p == '\t') ++p;
    if(!strncasecmp_P(p, PSTR("gzip"), 4)){
      p += 4;
      while(*p == ' ' || *p == '\t') ++p;
      if(!*p || *p == ',') return true;
      if(*p == ';'){
        ++p;
        while(*p == ' ' || *p == '\t') ++p;
        if(!strncasecmp_P(p, PSTR("q="), 2)){
          p += 2;
          if(*p == '1') return true;
          if(*p == '0' && p[1] == '.'){
            p += 2;
            while(*p == '0') ++p;
            if(*p >= '1' && *p <= '9') return true;
          }
        }
      }
    }
    while(*p && *p != ',') ++p;
    if(*p) ++p;
  }
  return false;
}

#ifdef IOTAWATT_EMBED_WEBUI
// A browser that gets a broken gzip page shows its own error, without a way
// out. Two short reads find an overwritten, cut or zeroed file: the signature,
// and the unpacked length in the last four bytes. That must be possible for
// the stored size: deflate packs at most 1032:1 and hardly ever grows a file.
// A theme file has at most 256 KiB as stored (Docs/themes.rst). Not a
// checksum: Recovery's Verify reads it all.
static __attribute__((noinline)) bool gzipIntact(SdMedia::Stream& file){
  uint8_t b[4];
  const uint32_t size = file.size();
  if(size < 20 || size > 262144 || file.read(b, 3) != 3 || b[0] != 0x1f || b[1] != 0x8b || b[2] != 8 ||
     !file.seek(size - 4) || file.read(b, 4) != 4) return false;
  const uint32_t length = b[0] | b[1] << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
  return length && length <= size*1032 && length + length/64 + 1024 >= size && file.seek(0);
}

namespace Theme {
static void cookieId(const String& header, char* out){
  const char* p = header.c_str();
  const char* end = p + header.length();
  while(p < end){
    while(p < end && (*p == ' ' || *p == '\t')) ++p;
    const char* stop = (const char*)memchr(p, ';', end - p);
    if(!stop) stop = end;
    if(stop - p >= 9 && !strncmp_P(p, PSTR("sf_theme="), 9)){
      p += 9;
      const size_t n = stop - p;
      if(valid(p, n)){
        memcpy(out, p, n);
        out[n] = 0;
      }
      return;
    }
    if(stop == end) break;
    p = stop + 1;
  }
}

static bool installed(const char* id){
  char path[sizeof("/themes//index.htm.gz") + sizeof device - 1];
  const auto generation = SdMedia::generation;
  int pos = snprintf_P(path, sizeof path, PSTR("/themes/%s/"), id);
  strcpy_P(path + pos, PSTR("theme.json"));
  auto file = SdMedia::open(path);
  if(!file || file.isDirectory() || !file.size() || !file.close()) return false;
  strcpy_P(path + pos, PSTR("index.htm"));
  file = SdMedia::open(path);
  if(file && file.isDirectory()) return false;
  // Match T-F1 negotiation: a gz-only entry needs a gzip-capable client.
  if(acceptsGzip(server.header(F("Accept-Encoding")))){
    strcpy_P(path + pos, PSTR("index.htm.gz"));
    auto gz = SdMedia::open(path);
    if(gz && !gz.isDirectory()){
      if(!gzipIntact(gz)) return false;
      file = gz;
    }
  }
  return file && file.size() && file.close() && SdMedia::current(generation);
}

// Resolve an ordinary entry for this request. Never remember one browser's
// cookie or fallback for another. sd points into cookie or device.
struct Choice {
  char cookie[sizeof device]{};
  const char* sd = nullptr;
  bool missing = false;
  bool legacy = false;
};

static PGM_P resolve(Choice& choice){
  cookieId(server.header(F("Cookie")), choice.cookie);
  if(Boot::ledger.tier != Boot::Normal) return PSTR("boot_tier");
  if(!hasSD || !SdMedia::ready()) return PSTR("no_sd");
  for(const char* id : {choice.cookie, device}){
    if(!*id || (choice.missing && !strcmp(id, choice.cookie))) continue;
    if(!strcmp_P(id, BUILTIN_DEFAULT)) break;
    if(installed(id)){
      choice.sd = id;
      break;
    }
    choice.missing = true;
  }
  // Preserve the B75 root handler, including sdwebui, for classic.
  choice.legacy = webuiFromSD || (!*choice.cookie && !*device);
  return choice.missing ? PSTR("missing") : PSTR("ok");
}

static bool redirect(const String& target){
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.sendHeader(F("Location"), target);
  server.send(302, txtPlain_P);
  return true;
}

static bool classic(){
  // Never consult the SD root for rescue.
  char path[sizeof("/index.htm")];
  strcpy_P(path, PSTR("/index.htm"));
  return webuiServe(path, PSTR("text/html"));
}

// The router has already asked for the admin login. Only go back to a page of
// this device: no other host, header injection or command with arguments.
// Chromium volunteers a Digest login only below the folder that asked for it.
// After /recovery/login alone, /api/v1/info would still see a viewer. So go on
// to /login, where the browser answers silently, then to the page.
static bool login(bool root){
  const String& to = server.arg(F("to"));
  bool ok = to.length() && to.length() <= 128 && to[0] == '/' && to[1] != '/';
  for(unsigned i = 0; ok && i < to.length(); ++i)
    ok = to[i] > ' ' && to[i] < 0x7f && to[i] != '\\' && to[i] != '?';
  if(root) return redirect(ok ? to : String(F("/recovery")));
  String next(F("/login?to="));
  for(unsigned i = 0; ok && i < to.length(); ++i){
    char c = to[i], hex[4];
    if(isalnum((unsigned char)c) || c == '/' || c == '-') next += c;
    else {
      snprintf_P(hex, sizeof hex, PSTR("%%%02x"), unsigned(c));
      next += hex;
    }
  }
  return redirect(next);
}

// A bookmark of a deleted theme. Its missing assets keep the plain 404.
static bool gone(const char* path){
  if(strncasecmp_P(path, PSTR("/themes/"), 8)) return false;
  const char* rest = strchr(path + 8, '/');
  if(rest && rest[1] && strcasecmp_P(rest, PSTR("/index.htm"))) return false;
  static const char page[] PROGMEM =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<meta name=color-scheme content='light dark'><title>Theme not found</title>"
    "<h1>Theme not found</h1><p>It was deleted, or its files are incomplete or damaged."
    "<p><a href=/>Open the current theme</a><p><a href=/recovery>Recovery</a></html>";
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send_P(404, PSTR("text/html"), page, sizeof(page) - 1);
  return true;
}

static __attribute__((noinline)) bool dispatch(const String& uri){
  // From flash for every method and spelling. A file on the card, sdwebui and
  // the boot tier have no say. FAT ignores case, so do these.
  const char* path = uri.c_str();
  const char* rest;
  const Reserved owner = reserved(path, rest);
  if(owner == recoveryPage && itself(rest)){
    char name[sizeof("/recovery")];
    strcpy_P(name, PSTR("/recovery"));
    return webuiServe(name, PSTR("text/html"));
  }
  if(owner == themeClient && !*rest) return webuiServe(path, PSTR("application/javascript"));
  if(owner == recoveryPage && !strncasecmp_P(rest, PSTR("/login"), 6) && itself(rest + 6)) return login(false);
  if(owner == loginStep && itself(rest)) return login(!*rest); // as a folder it is no better than /recovery/login
  if(server.method() != HTTP_GET) return false; // HEAD must not set preferences
  if(uri != F("/") && uri != F("/index.htm")) return false;
  if(server.hasArg(F("download")) || server.hasArg(F("textpos"))) return false;
  const String& ui = server.arg(F("ui"));
  if(ui == F("classic")) return classic();
  if(ui == F("embedded")) return redirect(F("/recovery?fallback=forced_recovery"));
  if(server.hasArg(F("theme"))){
    const String& id = server.arg(F("theme"));
    if(id == F("recovery")) return redirect(F("/recovery?fallback=forced_recovery"));
    if(id.length() && !valid(id.c_str(), id.length())){
      server.send(400, txtPlain_P, F("Invalid theme"));
      return true;
    }
    char value[sizeof("sf_theme=; Path=/; SameSite=Lax; Max-Age=31536000") + sizeof device - 1];
    snprintf_P(value, sizeof value, PSTR("sf_theme=%s; Path=/; SameSite=Lax; Max-Age=%u"),
               id.c_str(), id.length() ? 31536000U : 0U);
    server.sendHeader(F("Set-Cookie"), value);
    return redirect(F("/"));
  }
  Choice choice;
  resolve(choice);
  if(!choice.sd && (choice.legacy || !choice.missing)) return choice.legacy ? false : classic();
  char target[sizeof("/themes//?fallback=missing:") + 2 * (sizeof device - 1)];
  // The built-in UI says which theme it stands in for.
  if(!choice.sd) snprintf_P(target, sizeof target, PSTR("/?ui=classic&fallback=missing:%s"), *choice.cookie ? choice.cookie : device);
  else snprintf_P(target, sizeof target, choice.missing ? PSTR("/themes/%s/?fallback=missing:%s") :
                                                    PSTR("/themes/%s/"), choice.sd, choice.cookie);
  return redirect(target);
}
}
#endif

static bool hashedAsset(const char* name){
  while((name = strchr(name, '-'))){
    ++name;
    unsigned n = 0;
    while((name[n] >= '0' && name[n] <= '9') || (name[n] >= 'a' && name[n] <= 'f')) ++n;
    if(n == 8 && name[n] == '.') return true;
  }
  return false;
}

bool webNotModified(const char* tag, const char* type, size_t length){
  server.sendHeader(F("ETag"), tag);
  if((server.method() != HTTP_GET && server.method() != HTTP_HEAD) ||
     server.header(F("If-None-Match")) != tag) return false;
  // The core always sends Content-Length. A 304 advertises the 200 length but sends no body.
  server.setContentLength(length);
  server.send(304, type);
  return true;
}

static bool protectedSettings(const String& lower){
#ifdef IOTAWATT_LAB
  if(lower == F(LAB_DIR) || lower.startsWith(F(LAB_DIR "/"))) return true;
#endif
#ifdef IOTAWATT_XFER
  if(lower == F(IMPORT_DIR) || lower.startsWith(F(IMPORT_DIR "/"))) return true;
#endif
  return lower.startsWith(F("/iotawatt/auth.")) || lower.startsWith(F("/iotawatt/config.")) ||
         lower.startsWith(F("/iotawatt/trust.")) || lower.startsWith(F("/iotawatt/update."));
}

static void transferLimit(int code){
  server.send(code, txtPlain_P, F("Transfer limit. Use /xfer/ on the xfer build for bulk imports."));
}

// Keep Content-Length (including Safari's partial message tail) so a cut
// connection is detectable even on HTTP/1.0. No chunk terminator or forced
// close on success. Scanning to the next newline spends the same budget.
static void streamFile(SdMedia::Stream& file, const char* type, int32_t relPos = 0){
  WebStream out(millis(), 10000);
  uint32_t size = file.size();
  uint32_t pos = relPos < 0 ? size - MIN(size, 0U - uint32_t(relPos)) : MIN(size, uint32_t(relPos));
  if(file.position() != pos && !file.seek(pos)) return unavailable();
  if(pos){
    while(pos < size){
      if(out.expired()) return transferLimit(503);
      int ch = file.read();
      if(ch < 0) return unavailable();
      ++pos;
      if(ch == '\n') break;
      if(!(pos % 512)) yield();
    }
  }
  if(out.expired()) return transferLimit(503);
  if(!out.begin(type, true, size-pos) || server.method() == HTTP_HEAD) return;
  while(pos < size){
    if(out.expired()){ out.abort(true); return; }
    size_t n = MIN(out.payloadCap(), size-pos);
    if(file.read(out.payloadBuf(), n) != int(n)){ out.abort(); return; }
    if(!out.sendPayload(n)) return;
    pos += n;
    yield();
  }
}

void sendMsgFile(SdMedia::Stream file, int32_t relPos){
  streamFile(file, txtPlain_P, relPos);
}

// Set policy before negotiating a .gz sibling; tail reads and non-GET
// requests must not expose the same active document without its policy.
static __attribute__((noinline)) void themeHeaders(const String& lower){
  if(!lower.startsWith(F("/themes/"))) return;
  server.sendHeader(F("X-Content-Type-Options"), F("nosniff"));
  if(lower.endsWith(F(".htm"))){
    server.sendHeader(F("Content-Security-Policy"),
      F("default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
        "img-src 'self' data:; font-src 'self'; connect-src 'self'; frame-ancestors 'none'; "
        "base-uri 'self'; form-action 'self'"));
  } else if(lower.endsWith(F(".svg")) || lower.endsWith(F(".xml"))){
    server.sendHeader(F("Content-Security-Policy"),
      F("default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'; "
        "base-uri 'none'; form-action 'none'"));
  }
}

// Keep the sibling handle and tag buffer off the config export's stack frame.
// Never negotiate a partial response, source view or explicit download.
static __attribute__((noinline)) bool serveStaticSd(const String& path, String& lower, SdMedia::Stream& file,
                          const char* type, bool gzipOK, bool userFile){
  const bool theme = lower.startsWith(F("/themes/"));
  const bool stored = lower.endsWith(F(".gz"));
  bool encoded = false;
  if(!stored && (gzipOK || !file)){
    if(!lower.concat(F(".gz"))){ unavailable(); return true; }
    if(!protectedSettings(lower)){
      auto gz = SdMedia::open(lower.c_str());
      if(gz && !gz.isDirectory()){
        if(!gzipOK){
          server.sendHeader(F("Vary"), F("Accept-Encoding"));
          if(server.method() == HTTP_HEAD){
            server.setContentLength(sizeof("gzip required") - 1);
            server.send(406, txtPlain_P);
          } else server.send(406, txtPlain_P, F("gzip required"));
          return true;
        }
#ifdef IOTAWATT_EMBED_WEBUI
        if(theme && lower.endsWith(F("/index.htm.gz")) && !gzipIntact(gz)) return false; // Theme::gone() answers
#endif
        file = gz;
        encoded = true;
      }
    }
  }
  if(!file || file.isDirectory()) return false;
  uint32_t modified, cluster;
  if(!file.fileStamp(modified, cluster)){ unavailable(); return true; }
  // Direct theme .gz reads verify the stored bytes during installation.
  if(theme && stored) type = PSTR("application/octet-stream");
  if(encoded || (!theme && path.endsWith(F(".gz")))) server.sendHeader(F("Content-Encoding"), F("gzip"));
  server.sendHeader(F("Vary"), F("Accept-Encoding"));
  const char* name = strrchr(path.c_str(), '/') + 1;
  server.sendHeader(F("Cache-Control"), theme && userFile && hashedAsset(name) ?
      F("private, max-age=31536000, immutable") : F("no-cache"));
  // SDFS time can repeat across boots and clusters can be reused on replacement.
  static uint32_t bootNonce;
  if(!bootNonce) ESP.random(reinterpret_cast<uint8_t*>(&bootNonce), sizeof bootNonce);
  char tag[46]; // three decimal uint32s and one hex uint32
  snprintf_P(tag, sizeof tag, PSTR("W/\"%u-%u-%u-%x\""), unsigned(file.size()), unsigned(modified),
             unsigned(cluster), unsigned(bootNonce));
  if(!webNotModified(tag, type, file.size())){
    if(server.method() == HTTP_HEAD){
      server.setContentLength(file.size());
      server.send(200, type);
    } else streamFile(file, type);
  }
  file.close();
  return true;
}

// Keep the config buffer off the CSV download path through handleQuery().
static __attribute__((noinline)) void serveConfig(){
  ConfigFile config;
  bool repair = !validConfig && !getNewConfig;
  if(!config.open(configSource())){
    if(!repair || configSource() != Legacy || SdMedia::exists(F(IOTA_CONFIG_PATH))){
      returnFail(F("Config unavailable"), 503);
      return;
    }
    // A blank card has no file to hash. Export a zero-length document
    // with its real digest so the same conditional upload can create it.
    SHA256 empty;
    empty.reset();
    empty.finalize(config.hash, sizeof config.hash);
  }
  if(repair) memcpy(configSHA256, config.hash, sizeof config.hash);
  else if(memcmp(config.hash, configSHA256, sizeof config.hash)){
    returnFail(F("Config not current"), 409);
    return;
  }
  server.sendHeader(F("X-configSHA256"), base64encode(config.hash, 32));
  server.setContentLength(config.size());
  server.send(200, server.arg(F("download")) == F("true") ? PSTR("application/octet-stream") : txtPlain_P, "");
  uint8_t buf[512];
  for(size_t left=config.size(); left; ){
    size_t n = MIN(left, sizeof buf);
    if(!config.read(buf,n)){ server.client().stop(); break; }
    server.sendContent((const char*)buf,n);
    left -= n;
  }
}

// The core decodes arguments, not the address. A plus sign is only a space in arguments.
static void decodePath(String& path){
  unsigned to = 0;
  for(unsigned from = 0; from < path.length(); ++from){
    char c = path[from];
    if(c == '%' && from + 2 < path.length() && isxdigit((unsigned char)path[from+1]) && isxdigit((unsigned char)path[from+2])){
      const char hex[] = {path[from+1], path[from+2], 0};
      c = strtol(hex, nullptr, 16);
      from += 2;
    }
    path[to++] = c;
  }
  path.remove(to);
}

#ifdef CORE_3_0
class Download : public WebStream {
  const uint32_t start = millis(), credentials = authRevision;
  uint32_t progress = start;
  uint8_t turn = 0;
  bool expiredBody() const { return millis()-progress >= budget || millis()-start >= 120000; }
public:
  SdMedia::Fat file;
  ~Download(){ file.close(); }
  bool header(const char* type){
    limitDuration(5);
    return begin(type,true,file.fileSize(),true);
  }
  bool more(){
    auto& client = server.client();
    const auto& critical = webGuard.critical;
    if(webGuard.heavy.shed || webGuard.poll.shed || (critical.low && millis()-critical.since >= 10000)) return abort();
    if(!file || !hasSD || credentials != authRevision || !client.connected() ||
       WebConnection::index(client) != STATION_IF+1 || !WiFi.isConnected() ||
       !uint32_t(client.localIP()) || client.localIP()!=WiFi.localIP() ||
       IotaLog::ownsSector(file.firstSector(),nullptr) || expiredBody()) return abort();
    // A single read can spend the whole service slot at 60 Hz. Leave it untouched.
    if(++turn % 4 == 0) return true;
    const uint32_t began = micros(), slice = 17000;
    for(unsigned frames=0; frames<16; ++frames){
      uint32_t tick = micros();
      // Read ahead during the ACK. Keep this buffer across visits if necessary.
      if(!used){
        used = MIN(file.fileSize()-file.curPosition(),payloadCap());
        if(file.read(payloadBuf(),used) != int(used) || !file) return abort();
        if(micros()-tick >= 5000) return true;
      }
      // lwIP also refuses a ninth queued piece. Leave an MSS free even for 256-byte writes.
      for(int tries=0; client.availableForWrite() < MAX(int(used),1460); ++tries){
        if(tries == (frames ? 9 : 3) || micros()-began >= slice) return true;
        yield();
      }
      if(expiredBody()) return abort();
      client.setTimeout(5);
      size_t sent = client.write(payloadBuf(),used);
      if(!client.connected()) return abort();
      if(!sent) return true; // transient backpressure: keep this frame until the idle deadline
      if(sent != used) return abort();
      used = 0;
      yield();
      progress = millis();
      if(file.curPosition() == file.fileSize()){ server.endDownload(); return false; }
      uint32_t now = micros();
      if(now-began + (now-tick) > slice) return true;
    }
    return true;
  }
};
static std::unique_ptr<Download> downloadBody;

// Test the chain we will read, not the spelling of a short name or a torn rename.
static __attribute__((noinline)) bool startDownload(const String& path, const String& lower, const char* type){
  if(lower.startsWith(F("/themes/")) || lower.endsWith(F(".gz")) ||
     lower == F(IOTA_CURRENT_LOG_PATH) || lower == F(IOTA_HISTORY_LOG_PATH) || lower == F(IOTA_MESSAGE_LOG_PATH) ||
     lower == F("/iotawatt/iotamsgs.alt") || lower == F("/iotawatt/iotamsgs.old") ||
     (lower.startsWith(F(IOTA_INTEGRATIONS_DIR)) && lower.endsWith(F(".log")))) return false;
  if(webGuardRefuse(webHeavy,false)) return true;
  std::unique_ptr<Download> body(new(std::nothrow) Download);
  uint32_t sector = body && body->file.open(path.c_str(),O_RDONLY) ? body->file.firstSector() : 0;
  if(!sector){ unavailable(); return true; }
  if(sector == MessageFile::checkedSector || IotaLog::ownsSector(sector,nullptr)) return false;
  // Only a clean lookup in the parent distinguishes a missing log from a read error.
  SdMedia::Fat root, dir, other;
  if(!root.open("/",O_RDONLY)){ unavailable(); return true; }
  bool found = dir.open(&root,"iotawatt",O_RDONLY);
  if(root.getError() || !root.close() || (found && !dir.isDir())){ unavailable(); return true; }
  if(found){
    bool same = false;
    for(auto name : {"iotamsgs.txt","iotamsgs.alt","iotamsgs.old"}){
      if(!other.open(&dir,name,O_RDONLY)){
        if(dir.getError()){ unavailable(); return true; }
        continue;
      }
      same = other.firstSector() == sector;
      if(!other.close()){ unavailable(); return true; }
      if(same) break;
    }
    if(!dir.close()){ unavailable(); return true; }
    if(same) return false;
  }
  // A failed identity check can invalidate the original handle too. Never advertise a stale size of zero.
  if(!body->file || body->file.isDir() || !body->file.fileSize()) unavailable();
  else if(body->header(type)) downloadBody = std::move(body);
  return true;
}

bool webPollDownload(){
  if(!downloadBody) return false;
  if(!downloadBody->more()) downloadBody.reset();
  return true;
}
#endif

bool loadFromSdCard(String path){
  trace(T_WEB,13);
  decodePath(path);                     // before every check below
  if( ! path.startsWith("/")) path = '/' + path;
  if(path.endsWith("/")) path += F("index.htm");
  if(path.equals(F("/edit"))){
    path += F(".htm");
  }
  
  bool source = path.endsWith(F(".src"));
  if(source) path.remove(path.length() - 4);
  const char* dataType = source ? txtPlain_P : contentType(path);
  if( ! sdPathSafe(path)){                  // S20: what the checks below see is what SdFat opens
    returnFail(F("BAD PATH"), 400);
    return true;
  }
  if(!authenticate(sdLevel(path))) return true; // the router asked for the name before it was decoded

#ifdef IOTAWATT_EMBED_WEBUI
  // dispatch() has served the right names. The rest isn't there, not even in
  // flash. Check here as well: .src is gone and the path starts with a slash.
  const char* rest;
  if(reserved(path.c_str(), rest)) return false;
#endif
  if(!hasSD){
#ifdef IOTAWATT_EMBED_WEBUI
    return webuiServe(path.c_str(), dataType);
#else
    return false;
#endif
  }
  if(path.startsWith(F("/esp_spiffs/"))){
    if( ! authenticate(sdLevel(path))) return true; // S25: settings (the burden file): control plane, admin
    return loadFromSpiffs(path.substring(11), FPSTR(dataType));
  }

  String lowerPath = path;              // S3: the SD card (FAT) ignores case, so must these checks
  if(!lowerPath.length()){ unavailable(); return true; }
  lowerPath.toLowerCase();
  // Upgrades leave old files on FAT. Reserve both graph namespaces and the
  // shipped assets before opening anything, even with sdwebui or .src.
  if(lowerPath == F("/graph") || lowerPath.startsWith(F("/graph/")) ||
     lowerPath == F("/graphs") || lowerPath.startsWith(F("/graphs/")) ||
     lowerPath == F("/graph.htm") || lowerPath == F("/graph.js") ||
     lowerPath == F("/graph2") || lowerPath == F("/graph2.htm") || lowerPath == F("/graph2.js") ||
     lowerPath == F("/uplot.min.js") || lowerPath == F("/uplot.min.css")) return false;
  if(protectedSettings(lowerPath)){
    returnFail(F("Protected"), 423);
    return true;                          // B107: answered (false made the caller add a 404)
  }

  if(lowerPath == F(IOTA_CONFIG_PATH)){
    if(!authenticate(authAdmin)) return true;
    serveConfig();
    return true;
  }

  // The tail viewer should follow the writer after a torn log rename.
  // Leave explicit file downloads alone for recovery.
  if(lowerPath == F(IOTA_MESSAGE_LOG_PATH) && server.hasArg(F("textpos")) &&
     SdMedia::exists(F("/iotawatt/iotamsgs.alt")) && !sdUnique(path))
    path = F("/iotawatt/iotamsgs.alt");
  SdMedia::Stream dataFile = SdMedia::open(path.c_str());
  if(dataFile.isDirectory()){
    if(!path.concat(F("/index.htm")) || !lowerPath.concat(F("/index.htm"))){ unavailable(); return true; }
    dataType = PSTR("text/html");
    dataFile = SdMedia::open(path.c_str());
  }

  authLevel level = sdLevel(path);
  if(!authenticate(level)) return true;  // S37: recheck the resolved index.htm
  bool gzipOK = acceptsGzip(server.header(F("Accept-Encoding")));
  bool download = server.arg(F("download")) == F("true");
  if(download) dataType = PSTR("application/octet-stream");
#ifdef IOTAWATT_EMBED_WEBUI
  // B75: clients that don't accept gzip get the plain SD copy if available.
  bool sdCopy = dataFile && !dataFile.isDirectory();
  if(webuiUseEmbedded(path.c_str(), sdCopy, Boot::ledger.tier != Boot::Normal || server.arg(F("ui")) == F("embedded")) &&
     (gzipOK || !sdCopy || Boot::ledger.tier != Boot::Normal)){
    return webuiServe(path.c_str(), dataType);
  }
#endif

  if(server.arg(F("download")) == F("yes") && server.method() != HTTP_HEAD){
    if(!webGuardRefuse(F("/query"))) handleQuery();
    return true;
  }
  bool tail = server.hasArg(F("textpos"));
  themeHeaders(lowerPath);
  if((server.method() == HTTP_GET || server.method() == HTTP_HEAD) && !source && !download && !tail)
    return serveStaticSd(path, lowerPath, dataFile, dataType, gzipOK, level == authUser);
  if(!dataFile) return false;
#ifdef CORE_3_0
  if(download && !tail && server.method() == HTTP_GET && dataFile.size() > 1460 &&
     startDownload(path, lowerPath, dataType)) return true;
#endif
  if(tail) sendMsgFile(dataFile, server.arg(F("textpos")).toInt());
  else streamFile(dataFile, dataType);
  dataFile.close();
  return true;
}

bool loadFromSpiffs(String path, String dataType){
  if( ! spiffsFileExists(path.c_str())){
    server.send(404, txtPlain_P, F("Not Found"));
    return false;
  }
  String contents = spiffsRead(path.c_str());
  server.send(200, dataType, contents);
  return true;
}

        // B106: an upload is answered once. A START that refuses (or can't create the file) answers
        // then; handleUploadDone(), the route's final handler, answers only an upload that was accepted:
        // 200, or 500 if a write fell short. The file is written as <name>.part and renamed over the
        // old one at the END, so a broken-off upload leaves the old file as it was.

        // Put the finished .part file in place. The original core's SD wrapper has no rename; the SDFS
        // underneath it has.

static bool uploadPutInPlace(const char* part, const char* path){
  return SdMedia::rename(part, path);
}

        // Closing reports no error, and a failed one can leave the directory entry empty. Read it back.
static bool uploadStored(const String& path, uint32_t size){
  SdMedia::Fat file;
  return file.open(path.c_str(), O_RDONLY) && file.fileSize() == size && file.close();
}

static bool uploadAccepted = false;       // this upload's START accepted it; handleUploadDone() answers
static bool uploadFailed = false;         // a write fell short
static bool uploadStarted = false;        // a START was seen for this request

void handleUploadDone(){
  if(uploadAccepted){
    if(uploadFailed) server.send(500, txtPlain_P, F("Upload failed: the file couldn't be written."));
    else returnOK();
  }
  else if( ! uploadStarted){
          // B146: no file part. A client using Digest (curl --digest) first sends the POST without a body
          // to get the challenge; answering "No file" gave it no nonce, so it gave up. The login is
          // checked first, as for any other request; only a logged-in POST without a file gets 400.
    if(authenticate(authAdmin)) returnFail(F("No file"), 400);
  }
  uploadAccepted = uploadFailed = uploadStarted = false;
}

static bool flashUpload(const String& filename){
  return filename.startsWith(F("/esp_spiffs/"));
}

#ifdef CORE_3_0
// The core keeps _currentClient on CLIENT_REQUEST_IS_HANDLED. While
// an edit owns it, loop() polls here INSTEAD of calling handleClient()
// again. That also preserves collected headers and the single Digest
// decision through START. No parser or upload allocation on idle units.
class EditRequest {
  static constexpr uint32_t maxBytes = 1024*1024;
  static constexpr size_t block = 3*512;
  enum Phase { Boundary, Disposition, PartHeaders, Data, Publish } phase = Boundary;
  // The head's own clock: its wait (httpInput.h) is part of this budget.
  const uint32_t start = HttpInput::head.start, owner = SdMedia::generation, credentials = authRevision;
  uint32_t length = 0, left = 0; // Content-Length, and what remains of it
  int headCode = 0;
  bool haveLength = false, badBoundary = false, sdTarget = false;
  String text, marker;

  // Keep the original budget until a file makes progress. A slow card or
  // network can use up to 20 s, including 300 ms for the reply and close.
  bool yieldService = false;
  uint32_t progress = start;
  bool expired() const {
    uint32_t now = millis();
    return uint32_t(now-start) >= 20000-300 || uint32_t(now-progress) >= 10000-300;
  }

  // 0: continue. Positive: error to send. Negative: done
  // or already answered (including a Digest challenge or path refusal).
  int header(){
    if(!text.length()){
      if(!authenticate(authAdmin) || !requestConfirmed()) return -1;
#ifdef IOTAWATT_XFER
      if(Xfer::busy()) return 409;
#endif
      if(badBoundary) return 400;
      if(length > maxBytes+4096) return 413;
      if(!length || marker.length() <= 4) return 400;
      left = length;
      return 0;
    }
    int colon = text.indexOf(':');
    if(colon <= 0) return 400;
    String name = text.substring(0,colon), value = text.substring(colon+1);
    if(name.length()+value.length()+1 != text.length()) return 503;
    value.trim();
    if(!server.editHeader(name,value)) return 503;
    if(name.equalsIgnoreCase(F("Transfer-Encoding"))) return 400;
    if(name.equalsIgnoreCase(F("Content-Length"))){
      if(haveLength || !value.length()) return 400;
      haveLength = true;
      for(unsigned i=0; i<value.length(); ++i){
        char c = value[i];
        if(c<'0' || c>'9') return 400;
        if(length <= maxBytes+4096) length = length*10 + c-'0';
      }
    } else if(name.equalsIgnoreCase(F("Content-Type"))){
      int at = value.indexOf(F("boundary="));
      if(at >= 0 && value.startsWith(F("multipart/form-data;"))){
        String boundary = value.substring(at+9);
        if(boundary.length() >= 2 && boundary[0]=='"' && boundary[boundary.length()-1]=='"')
          boundary = boundary.substring(1,boundary.length()-1);
        if(boundary.length() > 70){
          badBoundary = true; // finish collecting credentials before refusing
          return 0;
        }
        marker = String(F("\r\n--")) + boundary;
        if(marker.length()!=boundary.length()+4) return 503;
      }
    }
    return 0;
  }

  int line(){
    if(length-left > 4096) return 400;
    if(phase == Boundary){
      if(text != marker.c_str()+2) return 400;
      phase = Disposition;
    } else if(phase == Disposition){
      if(strncasecmp_P(text.c_str(), PSTR("Content-Disposition:"),20)) return 400;
      int at = text.indexOf(F("filename=\""));
      if(at < 0 || !text.endsWith(F("\"")) || unsigned(at)+11 >= text.length()) return 400;
      if(webGuardRefuse(webHeavy,false)) return -1;
      if(!server.allocateUpload()) return 503;
      auto& u = server.upload();
      u.filename = text.substring(at+10,text.length()-1);
      if(u.filename.length()+at+11 != text.length()) return 503;
      if(u.filename.indexOf('"') != -1) return 400;
      sdTarget = !flashUpload(u.filename);
      phase = PartHeaders;
    } else if(!text.length()){
      if(left < marker.length()+2) return 400;
      if(left > maxBytes+marker.length()+4) return 413;
      text = String(); // release any long header line before opening the file
      server.upload().status = UPLOAD_FILE_START;
      handleFileUpload();
      if(!uploadAccepted){ handleUploadDone(); return -1; }
      phase = Data;
      if(uploadFailed) return 500;
    }
    return 0;
  }

  // At most one contiguous TCP span and one aligned block per call.
  // Carry enough bytes to recognize a split delimiter, with or without
  // the optional trailing CRLF. Never consume the next request.
  int receive(WiFiClient& client, size_t& n){
    HTTPUpload& u = server.upload();
    const size_t keep = marker.length()+4;
    static_assert(block+78 <= sizeof u.buf, "upload buffer must hold boundary carry");
    n = MIN(n, block+keep-u.currentSize);
    memcpy(u.buf+u.currentSize, client.peekBuffer(), n);
    client.peekConsume(n);
    left -= n;
    u.currentSize += n;
    if(left && u.currentSize < block+keep) return 0;
    size_t bytes = u.currentSize;
    if(!left){
      if(bytes >= 2 && u.buf[bytes-2]=='\r' && u.buf[bytes-1]=='\n') bytes -= 2;
      if(bytes < keep-2 || u.buf[bytes-1]!='-' || u.buf[bytes-2]!='-') return 400;
      bytes -= keep-2;
      if(memcmp(u.buf+bytes, marker.c_str(), marker.length())) return 400;
    } else bytes -= keep;
    for(size_t i=0; i<bytes; ++i){
      if(u.buf[i]=='\r' && !memcmp(u.buf+i, marker.c_str(), marker.length())) return 400;
    }
    if(bytes > maxBytes-u.totalSize) return 413;
    if(expired()) return 503;
    u.status = UPLOAD_FILE_WRITE;
    u.currentSize = bytes;
    handleFileUpload();
    if(!uploadAccepted) return -1;
    if(uploadFailed) return 500;
    progress = millis(); // a stored block, not just a byte from a trickling client
    u.totalSize += bytes;
    if(left) memmove(u.buf, u.buf+bytes, keep);
    else phase = Publish; // recheck cancellation *after* the last write
    u.currentSize = left ? keep : 0;
    return 0;
  }

  int readLine(WiFiClient& client, size_t& n){
    n = MIN(n,1024u);
    const char* p = client.peekBuffer();
    auto end = static_cast<const char*>(memchr(p, '\n', n));
    if(end) n = end-p+1;
    if(text.length()+n > 1024 || memchr(p, 0, n)) return 400;
    if(!text.concat(p,n)) return 503;
    client.peekConsume(n);
    left -= n;
    if(!end) return 0;
    if(text.length()<2 || text[text.length()-2]!='\r') return 400;
    text.remove(text.length()-2);
    if(expired()) return 503;
    int code = line();
    text.remove(0);
    return code;
  }

  int step(WiFiClient& client){
    // Drain a full receive window, not just one line or pbuf per sample.
    // Even with a continuously readable peer, yield after 6 KiB, at the
    // sampler guard, or after the final write (publish on a fresh visit).
    size_t budget = 4*block;
    do {
      if(!client.connected() || WebConnection::index(client) != STATION_IF+1 ||
         !WiFi.isConnected() || !uint32_t(client.localIP()) || client.localIP()!=WiFi.localIP()) return -1;
      if(headCode) return headCode; // negative: answered already, whatever the clock says
      if(expired() || credentials != authRevision) return 503;
      // The destination is unknown until Content-Disposition. Keep the
      // original generation for SD, including changes before that line.
      if(sdTarget && (!hasSD || !SdMedia::current(owner) || !SdMedia::canWrite())) return 503;
      if(int32_t(bingoTime-micros()) <= 1500) return 0;
      if(phase == Publish){
        // No network read or dispatch between cancellation checks and END.
        server.upload().status = UPLOAD_FILE_END;
        handleFileUpload();
        handleUploadDone();
        return -1;
      }
      if(!left) return 400;
      size_t n = client.peekAvailable();
      if(!n) return 0; // never wait for a packet inside loop()
      n = MIN(n,MIN(left,budget));
      int code = phase == Data ? receive(client,n) : readLine(client,n);
      if(code) return code;
      budget -= n; // both readers return the number actually consumed in n
    } while(budget && phase != Publish);
    return 0;
  }

public:
  // The hook runs with a complete head. Read all of it there: its buffer goes
  // back before any of the body is read. The next visit sends any refusal.
  void takeHead(){
    do headCode = HttpInput::head.readLine(text) ? header() : 503;
    while(!headCode && text.length());
    text = String(); // a refusal can leave a 9 KB line behind
  }
  bool poll(){
    auto& client = server.client();
    // If a card write took the whole service slice, leave the next one free.
    if(yieldService){ yieldService = false; return false; }
    int code = step(client);
    if(!code){
      yieldService = int32_t(bingoTime-micros()) <= 0;
      return false;
    }
    if(phase >= Data && uploadStarted){
      server.upload().status = UPLOAD_FILE_ABORTED;
      handleFileUpload();
    }
    if(code == 503 && !expired()) returnFail(F("Upload unavailable"), 503);
    else if(code == 503 || code == 413) transferLimit(code);
#ifdef IOTAWATT_XFER
    else if(code == 409) returnFail(F("Transfer in progress"), 409);
#endif
    else if(code == 500) returnFail(F("Upload write failed"));
    else if(code == 400) returnFail(F("Expected one multipart file"), 400);
    drainReceived(client);
    client.stop(100);
    server.endEdit();
    authRequestReset();
    return true;
  }
};

static std::unique_ptr<EditRequest> edit;
static ESP8266WebServer::ClientFuture editRequest(WiFiClient& client){
  client.setTimeout(100);
  server.beginEdit();
  edit.reset(new(std::nothrow) EditRequest);
  if(edit){
    edit->takeHead();
    return ESP8266WebServer::CLIENT_REQUEST_IS_HANDLED;
  }
  unavailable();
  drainReceived(client);
  client.stop(100);
  return ESP8266WebServer::CLIENT_MUST_STOP;
}

bool webPollEdit(){
  if(!edit) return false;
  if(edit->poll()) edit.reset();
  return true;
}
#endif

static void finishConfigUpload(Settings::Slots& slots){
  ConfigFile parsed;
  if(slots.length() && (!slots.finish() || !parsed.open(slots.staging(),slots.length()))){
    uploadFailed = true;
    return;
  }
  RemoteLog::Target syslog;
  if(!slots.length() || !parsed.parse() || !parsed.readSyslog(syslog) ||
     parsed.readMetrics() == MetricsAccess::Invalid){
    uploadAccepted = false;
    return returnFail(F("Invalid settings file"), 400);
  }
  // B145: a different device name would change the Digest realm.
  JsonArray device = parsed.top[F("device")];
  if(adminH1 && deviceName && !device.isNull()){
    JsonDocument doc;
    const char* text = parsed.take(device);
    bool invalid = !text || deserializeJson(doc,text);
    String name = jStr(doc[F("name")]);
    if(invalid || (name.length() && !name.equals(deviceName))){
      log("Restore refused: passwords bind the device name.");
      uploadAccepted = false;
      return returnFail(F("Remove passwords before changing the device name."), 409);
    }
  }
  parsed.close();
  if(!slots.publish()){
    uploadFailed = true;
    return;
  }
  configSource() = slots.newest();
  memcpy(configSHA256,parsed.hash,sizeof parsed.hash);
  server.sendHeader(F("X-configSHA256"), base64encode(configSHA256, 32));
  getNewConfig = true;
}

// Shared between handleFileUpload() and handleUpdateUpload(); ESP8266WebServer
// services one request at a time, and both close any open handle at UPLOAD_FILE_START.
static SdMedia::Stream uploadFile;
static std::unique_ptr<Settings::Slots> pendingConfig;

void handleFileUpload(){
  trace(T_WEB, 11);
  HTTPUpload& upload = server.upload();
  String& partPath = upload.name; // unused form field name, owned for this file
  trace(T_WEB, 11, upload.status);
  if(upload.status == UPLOAD_FILE_START){
    if(pendingConfig) pendingConfig->abandon();
    pendingConfig.reset();
    uploadFile.close();
    uploadStarted = true;                 // uploadFailed stays: a failed earlier file of this POST counts
    uploadAccepted = false;
    if(webGuardRefuse(webHeavy, false)) return webCloseRefused(server.client());
  }
  if(flashUpload(upload.filename)){
    handleSpiffsUpload();
    if(upload.status == UPLOAD_FILE_ABORTED) uploadAccepted = uploadFailed = uploadStarted = false;
    return;
  }
  
  if(upload.status == UPLOAD_FILE_START){
    if(server.uri() != F("/edit")) return;
    if( ! authenticate(authAdmin)){                   // S37: refused: answer now and stop reading. The
      { auto&& refused = server.client(); webCloseRefused(refused); }               // request hook already refuses an upload without
      return;                                         // a login on core 3; this is the fallback
    }
    if( ! requestConfirmed()) return;                 // S28: an upload changes the SD card
    upload.filename.toLowerCase();
    if(!upload.filename.startsWith("/")){
      upload.filename = "/" + upload.filename;
    }
    if( ! sdPathSafe(upload.filename)){      // S20
      returnFail(F("BAD PATH"), 400);
      return;
    }
    if(upload.filename.startsWith(F(IOTA_CONFIG_PATH)) ||
       upload.filename.startsWith(F(IOTA_CONFIG_NEW_PATH ".")) ||
       upload.filename.startsWith(F(IOTA_SYSTEM_DIR))){
      returnFail(F("Protected"), 423);
      return;
    }
    if(upload.filename.equals(F(IOTA_CONFIG_NEW_PATH))){
      if( ! server.hasHeader(F("X-configSHA256")) ||                       // B129: the header is what proves
          server.header(F("X-configSHA256")) != base64encode(configSHA256, 32)){   // the sender saw the current
        server.send(409, txtPlain_P, F("Config not current"));            // configuration; without it a stale
        return;                                                           // copy could be put in place
      }
      // config+1.txt is the wire name only. Never create a FAT staging
      // file: deleting it later could free a chain reused by the datalog.
      pendingConfig.reset(new(std::nothrow) Settings::Slots(Settings::Config));
      uploadAccepted = true;
      if(!pendingConfig || !pendingConfig->begin(configSource())) uploadFailed = true;
      return;
    }
    partPath = upload.filename + F(".part");
    if(partPath.length() != upload.filename.length()+5) return unavailable();
    if(!sdRemove(partPath)) return returnFail(F("Unsafe SD delete"), 409);
    uploadFile = SdMedia::open(partPath.c_str(), FILE_WRITE);
    if(!uploadFile || uploadFile.size()){             // appends to an old .part whose lookup failed
      uploadFile.close();
      server.send(500, txtPlain_P, F("Couldn't create the file."));
      return;
    }
    uploadAccepted = true;
  }

  else if(upload.status == UPLOAD_FILE_WRITE){
    if(pendingConfig){
      if(!uploadFailed && upload.currentSize > Settings::ConfigMax - pendingConfig->length()){
        uploadFailed = true;
        uploadAccepted = false;
        return returnFail(F("Config exceeds the 16 KiB limit."), 413);
      }
      if(!uploadFailed && !pendingConfig->append(upload.buf, upload.currentSize)) uploadFailed = true;
    } else if(uploadAccepted && !uploadFile) uploadFailed = true;
    else if(uploadFile) {
      if(uploadFile.write(upload.buf, upload.currentSize) != upload.currentSize) uploadFailed = true;
    }
  }

  else if(upload.status == UPLOAD_FILE_END && pendingConfig){
    if(!uploadFailed) finishConfigUpload(*pendingConfig);
    pendingConfig->abandon();
    pendingConfig.reset();
  }
  else if(upload.status == UPLOAD_FILE_END){
    if(uploadAccepted && !uploadFile) uploadFailed = true;
    if(uploadFile){
      const uint32_t size = uploadFile.size();
      if(!uploadFile.close() || !uploadStored(partPath, size)) uploadFailed = true;
      if(uploadFailed){
        sdRemove(partPath.c_str());
        return;
      }
      if(SdMedia::exists(upload.filename.c_str())){
        SdMedia::Stream old = SdMedia::open(upload.filename.c_str());
        bool directory = old && old.isDirectory();
        if(old) old.close();
        if(directory){                    // a directory of that name: refuse, keep everything as it was
          sdRemove(partPath.c_str());
          uploadFailed = true;
          return;
        }
        if(!sdRemove(upload.filename)){
          sdRemove(partPath);
          uploadAccepted = false;
          return returnFail(F("Unsafe SD delete"), 409);
        }
      }
      if( ! uploadPutInPlace(partPath.c_str(), upload.filename.c_str())){
        uploadAccepted = false;           // the old file is gone, so this is the only copy
        log("Upload: can't rename, the new file is %s", partPath.c_str());
        return returnFail(String(F("Can't rename. The new file is complete: ")) + partPath);
      }
    }
  } else if(upload.status == UPLOAD_FILE_ABORTED){
    if(pendingConfig) pendingConfig->abandon();
    pendingConfig.reset();
    // Always release a stale Stream (suppresses its implicit sync), but
    // never resolve the old path or log its name on a new generation.
    const bool staged = bool(uploadFile);
    bool current = uploadFile.close();
    if(staged && current) sdRemove(partPath);
    uploadAccepted = uploadFailed = uploadStarted = false;
    if(current && staged) log("WebServer: Upload aborted: %s", upload.filename.c_str());
  }
}

void handleSpiffsUpload(){
  static bool authorized = false;       // the START chunk's authentication covers the rest of this upload
  trace(T_WEB,11);
  HTTPUpload& upload = server.upload();
  if(upload.status != UPLOAD_FILE_START && ! authorized) return;   // S2: later chunks need the START's auth
  if(upload.status == UPLOAD_FILE_END || upload.status == UPLOAD_FILE_ABORTED){
    authorized = false;
  }
  if(upload.status == UPLOAD_FILE_START){
    authorized = authenticate(authAdmin) && requestConfirmed();   // S30: as SD uploads (S28)
    if( ! authorized){
      { auto&& refused = server.client(); webCloseRefused(refused); }   // S37: refused: stop reading the body
      return;
    }
    // Files on flash must also survive a disconnect. Use a short sibling
    // independent of the target length (SPIFFS names are at most 31 B).
    upload.filename.toLowerCase();
    if(editReserved(upload.filename.c_str()+11)){
      authorized = false;
      return returnFail(F("Reserved flash staging name"), 423);
    }
    char tmp[20];
    snprintf_P(tmp,sizeof tmp,PSTR("/.edit-%08x"),unsigned(millis()));
    upload.name = tmp;
    if(upload.name != tmp || spiffsFileExists(tmp)){
      authorized = false;
      return unavailable();
    }
    spiffsWrite(tmp,"",false);
    if(!spiffsFileExists(tmp)){
      authorized = false;
      return returnFail(F("Couldn't create the file."));
    }
    uploadAccepted = true;
  } else if(upload.status == UPLOAD_FILE_WRITE){
    if(spiffsWrite(upload.name.c_str(), upload.buf, upload.currentSize, true) != upload.currentSize)
      uploadFailed = true;
  } else {
    if(upload.status == UPLOAD_FILE_END && !uploadFailed){
      if(spiffsPublishEdit(upload.name.c_str(),upload.filename.c_str()+11)) return;
      uploadFailed = true;
    }
    spiffsRemove(upload.name.c_str(),false);
  }
}

// Limit simultaneously open directories and stack frames, including the
// requested directory. As with other SD errors, earlier removals stand.
// Empty without enough memory. A path that lacks a part could be a neighbour's.
static __attribute__((noinline)) String childPath(const String& folder, const char* name){
  String path = folder;
  if(!path.concat("/") || !path.concat(name) || path.length() != folder.length() + 1 + strlen(name)) path = String();
  return path;
}

static bool deleteRecursive(const String& path, unsigned remaining){
  SdMedia::Stream file = SdMedia::open(path.c_str());
  if(!file.isDirectory()){
    file.close();
    return sdRemove(path);
  }
  file.rewindDirectory();
  while(SdMedia::Stream entry = file.openNextFile()){
    String child = childPath(path, entry.name());
    if(!child.length()) return false;
    bool directory = entry.isDirectory();
    entry.close();
    if(!(directory ? remaining > 1 && deleteRecursive(child, remaining - 1) : sdRemove(child))) return false;
    yield();
  }
  file.close();
  return SdMedia::rmdir(path.c_str());
}

// Every removal looks through its whole folder again (sdUnique) while nothing is sampled or logged. 100 files
// take about 10 seconds, 500 almost the 5 minutes of the datalog watchdog. False too if a folder can't be
// read to its end or is deeper than deleteRecursive() goes. One handle per level, nothing on the heap.
static bool countEntries(SdMedia::Fat& dir, unsigned remaining, unsigned& left){
  SdMedia::Fat entry;
  while(entry.openNext(&dir)){
    if(!left--) return false;
    if(entry.isDir() && (remaining < 2 || !countEntries(entry, remaining - 1, left))) return false;
    if(!entry.close()) return false;
    yield();
  }
  return !dir.getError();
}

static bool smallEnough(const String& path){
  SdMedia::Fat top;
  unsigned left = 100;
  return top.open(path.c_str(), O_RDONLY) && (!top.isDir() || countEntries(top, 6, left)) && top.close();
}

static void removePath(const String& path);

void handleDelete(){
  trace(T_WEB,9); 
  if(server.args() == 0) return returnFail(F("BAD ARGS"));
  removePath(server.arg(0));
}

// New callers only, so no exception for curl or typed addresses: every one
// sends the header. webEarlyCheck() has refused a body, so path= is the query's.
static void handleRemove(){
  if(!server.hasHeader(F("X-IotaWatt-Request"))) return returnFail(F("X-IotaWatt-Request: 1 required"), 428);
  removePath(server.arg(F("path")));
}

static void removePath(const String& path){
  if( ! sdPathSafe(path)) return returnFail(F("BAD PATH"), 400);     // S20
  if(path.startsWith(F("/esp_spiffs"))){
    if( ! spiffsRemove(path.c_str()+11)) return returnFail(F("BAD PATH"), 400);   // as for the SD card
    returnOK();
    return;
  } 
    if(path == "/" || !SdMedia::exists((char *)path.c_str())) {
    returnFail(F("BAD PATH"), 400);
    return;
  }

  String lowerPath = path;              // the SD card (FAT) ignores case, so must this check
  if(!lowerPath.length()) return unavailable();
  lowerPath.toLowerCase();
  if(lowerPath.startsWith(F(IOTA_CONFIG_PATH)) ||
     lowerPath == (F(IOTA_CURRENT_LOG_PATH)) ||
     lowerPath == (F(IOTA_HISTORY_LOG_PATH)) ||
     protectedSettings(lowerPath) ||
     lowerPath == F("/iotawatt") || lowerPath == F(IOTA_SYSTEM_DIR))   // the directory holding all of them
  {
    returnFail(F("Restricted File"), 423);
    return;
  }
  if(!smallEnough(path))
    return returnFail(F("Nothing deleted: over 100 files and folders in it, over 6 levels, or unreadable. Delete parts of it first, or use a card reader."), 409);
  if(!deleteRecursive(path, 6)) return returnFail(F("Unsafe SD delete"), 409);
  returnOK();
}

void handleCreate(){
  trace(T_WEB,10); 
  if(server.args() == 0) return returnFail(F("BAD ARGS"));
  String path = server.arg(0);
  if( ! sdPathSafe(path)) return returnFail(F("BAD PATH"), 400);     // S20

  if(path.startsWith(F("/esp_spiffs"))){
    if(editReserved(path.c_str()+11)) return returnFail(F("Reserved flash staging name"), 423);
    if(spiffsFileExists(path.substring(11).c_str())) return returnFail(F("BAD PATH"));
    spiffsWrite(path.substring(11).c_str(),"");
    returnOK();
    return;
  } 

  String lower = path;
  lower.toLowerCase();
  if(protectedSettings(lower) || lower == F(IOTA_CONFIG_PATH) || lower == F(IOTA_CONFIG_NEW_PATH))
    return returnFail(F("Protected"), 423);
  if(path == "/" || SdMedia::exists((char *)path.c_str())) {
    returnFail(F("BAD PATH"), 400);
    return;
  }

  if(path.indexOf('.') > 0){
    SdMedia::Stream file = SdMedia::open((char *)path.c_str(), FILE_WRITE);
    if(!file || !file.close()) return unavailable();
  } else {
    if(!SdMedia::mkdir(path.c_str())) return unavailable();
  }
  returnOK();
}

void printDirectory() {
  trace(T_WEB,7); 
  if(!server.hasArg(F("dir"))) return returnFail(F("BAD ARGS"));
  String response;
  String path = server.arg(F("dir"));
  if( ! sdPathSafe(path)) return returnFail(F("BAD PATH"), 400);     // S20
  if(path.startsWith(F("/esp_spiffs"))){
    response = spiffsDirectory(path.substring(11));
  }
  else {
    if(path != F("/") && !SdMedia::exists((char *)path.c_str())) return returnFail(F("BAD PATH"));
    if(!SdMedia::ready()) return unavailable();
    const auto owner = SdMedia::generation;
    Dir dir = SDFS.openDir(path);
    JsonDocument jsonDoc;
    JsonArray array = jsonDoc.to<JsonArray>();
    if(path == F("/")){
      JsonObject object = array.add<JsonObject>();
      object[F("type")] = F("dir");
      object[F("name")] = F("esp_spiffs");
    }
    if(!SdMedia::current(owner)) return unavailable();
    dir.rewind();
    while(SdMedia::current(owner) && dir.next()){
      if(dir.isDirectory() && !dir.fileName().equalsIgnoreCase(F("system volume information"))){
        JsonObject object = array.add<JsonObject>();
        object[F("type")] = F("dir");
        object[F("name")] = String(dir.fileName());
      }
    }
    if(!SdMedia::current(owner)) return unavailable();
    dir.rewind();
    while(SdMedia::current(owner) && dir.next()){
      if(dir.isFile()){
        JsonObject object = array.add<JsonObject>();
        object[F("type")] = F("file");
        object[F("name")] = String(dir.fileName());
      }
    }
    if(!SdMedia::current(owner)) return unavailable();
    serializeJson(array, response);
  }  
  server.send(200, appJson_P, response);
}

/************************************************************************************************
 * 
 * Following handlers added to WebServer for IotaWatt specific requests
 * 
 **********************************************************************************************/
static bool makePassword(std::unique_ptr<uint8_t[]>& dest, const char* name, const char* password){
  String digest = calcH1(name,deviceName,password);
  dest.reset(new (std::nothrow) uint8_t[16]);
  if(!dest || digest.length() != 32) return false;
  hex2bin(dest.get(),digest.c_str(),16);
  return true;
}

void handlePasswords(){
  trace(T_WEB,21);
  const String& encoded = server.arg(F("plain"));
  int len = encoded.length();
  if(len > 1024){                           // B140: a password request is a few hundred bytes at most (three
    server.send(400, txtPlain_P, F("Request too large."));   // long passphrases); larger only costs heap
    return;
  }
  std::unique_ptr<char[]> body(new (std::nothrow) char[(len + 2) * 3 / 4 + 1]);
  if(!body) return unavailable();
  len = base64_decode_chars(encoded.c_str(), len, body.get());
  if(len <= 0) return server.send(400, txtPlain_P, F("Json parse failed."));
  body[len] = 0;
  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, body.get(), size_t(len));
  JsonObject request = Json.as<JsonObject>();
  if(parseError || request.isNull()){
    server.send(400, txtPlain_P, F("Json parse failed."));
    return;
  }
  if(adminH1){
    if( ! request[F("oldadmin")].is<const char*>()){
      server.send(400, txtPlain_P, F("Current admin password required."));
      return;
    }
    String testH1 = calcH1("admin", deviceName, request[F("oldadmin")].as<const char*>());
    char curH1[33];
    bin2hex(adminH1, 16, curH1);
    if( adminH1 && ! testH1.equals(curH1)){
      server.send(400, txtPlain_P, F("Current admin password invalid."));
      return;
    }
  }
  
  if( ! request[F("newadmin")].isNull() && ! request[F("newadmin")].is<const char*>()){
    server.send(400, txtPlain_P, F("Invalid new admin password."));     // B108: 1 or [] cleared both
    return;
  }
  if( ! request[F("newuser")].isNull() && ! request[F("newuser")].is<const char*>()){
    server.send(400, txtPlain_P, F("Invalid new user password."));
    return;
  }
  AuthOptions next = authOptions;
  const bool passwords = !request[F("newadmin")].isNull();
  const bool mode = !request[F("readMode")].isNull();
  const bool token = !request[F("metricsToken")].isNull();
  if(!passwords && !mode && !token) return server.send(200, txtPlain_P, "");
  if(mode){
    JsonString value = request[F("readMode")].as<JsonString>();
    if(value.size() == 5 && !strcmp_P(value.c_str(),PSTR("login"))) next.mode = ReadMode::Login;
    else if(value.size() == 3 && !strcmp_P(value.c_str(),PSTR("lan"))) next.mode = ReadMode::Lan;
    else if(value.size() == 4 && !strcmp_P(value.c_str(),PSTR("open"))) next.mode = ReadMode::Open;
    else return server.send(400, txtPlain_P, F("Invalid read mode."));
  } else if(passwords && !request[F("localAccess")].isNull()){
    next.mode = jBool(request[F("localAccess")]) ? ReadMode::Lan : ReadMode::Login;
  }
  const char* newAdmin = request[F("newadmin")].as<const char*>();
  const bool enabled = passwords ? *newAdmin != 0 : adminH1 != nullptr;
  if(enabled && !adminH1 && !usableRealm(deviceName, strlen(deviceName)))
    return server.send(400, txtPlain_P, F("Change the device name first. A login needs one of at most 49 characters without \" and \\."));
  char issued[33]{};
  if(token){
    JsonString action = request[F("metricsToken")].as<JsonString>();
    if(action.size() == 5 && !strcmp_P(action.c_str(),PSTR("clear"))) next.token = false;
    else if(enabled && ((action.size() == 8 && !strcmp_P(action.c_str(),PSTR("generate"))) ||
                        (action.size() == 6 && !strcmp_P(action.c_str(),PSTR("rotate"))))){
      uint8_t random[16];
      if(!ESP.random(random,sizeof random)) return unavailable();
      bin2hex(random,sizeof random,issued);
      metricsHash(issued,next.hash);
      next.token = true;
    } else return server.send(400, txtPlain_P, F("Invalid token action or no admin password."));
  }
  if(!enabled) next.token = false;
  if(!next.token) memset(next.hash,0,sizeof next.hash);

  std::unique_ptr<uint8_t[]> admin, user;
  if(passwords && enabled){
    if(!makePassword(admin,"admin",newAdmin)) return unavailable();
    const char* newUser = request[F("newuser")].as<const char*>();
    if(newUser && *newUser && !makePassword(user,"user",newUser)) return unavailable();
  }
  // Keep both current logins for mode/token-only edits and on save failure.
  auto old = authOptions;
  uint8_t* oldAdmin = adminH1;
  uint8_t* oldUser = userH1;
  if(passwords){ adminH1 = admin.get(); userH1 = user.get(); }
  authOptions = next;
  bool mirrorFailed = false;
  if(!authSavePwds(&mirrorFailed)){
    adminH1 = oldAdmin;
    userH1 = oldUser;
    authOptions = old;
    return server.send(400, txtPlain_P, F("Error saving passwords."));
  }
  if(passwords){
    admin.release(); user.release();
    delete[] oldAdmin; delete[] oldUser;
  }
  log("Auth: settings saved.");
  if(mirrorFailed) return server.send(503, txtPlain_P, F("Saved on SD only. Keep card installed and retry."));
  if(*issued){
    server.sendHeader(F("Cache-Control"),F("no-store"));
    return server.send(200, txtPlain_P, issued);
  }
  server.send(200, txtPlain_P, F("Passwords reset."));
}

static auto timeSourceName(TimePolicy::Source source){
  switch(source){
    case TimePolicy::Rtc:    return F("rtc");
    case TimePolicy::RtcLow: return F("rtc_low");
    case TimePolicy::Ntp1:   return F("ntp1");
    case TimePolicy::Ntp2:   return F("ntp2");
    default:                 return F("none");
  }
}

// Zero-alloc direct JSON emitter over WebStream. Matches ArduinoJson 7.4.3's
// escaping (EscapeSequence::escapeChar) and float formatting (TextFormatter::writeFloat)
// byte-for-byte without constructing per-field JsonDocuments or StringNodes.
class StatusStream : public WebStream {
  uint32_t started = millis();
  bool first = true;

  static char jsonEscape(char c){
    switch(c){
      case '"':  return '"';
      case '\\': return '\\';
      case '\b': return 'b';
      case '\f': return 'f';
      case '\n': return 'n';
      case '\r': return 'r';
      case '\t': return 't';
      default:   return 0;
    }
  }

  void writeEscaped(const char* s, size_t n){
    size_t runStart = 0;
    for(size_t i = 0; i < n && !failed; ++i){
      char c = s[i];
      char esc = jsonEscape(c);
      if(esc || c == '\0' || (strictJson && uint8_t(c) < 0x20)){
        if(i > runStart) write(s + runStart, i - runStart);
        if(esc){
          char seq[2] = {'\\', esc};
          write(seq, 2);
        } else {
          char seq[7];
          snprintf_P(seq, sizeof seq, PSTR("\\u%04x"), unsigned(c));
          write(seq, 6);
        }
        runStart = i + 1;
      }
    }
    if(n > runStart && !failed) write(s + runStart, n - runStart);
  }

  void writeEscapedP(PGM_P s){
    char chunk[32];
    while(!failed){
      size_t n = 0;
      while(n < sizeof chunk){
        char c = char(pgm_read_byte(s++));
        if(!c) break;
        chunk[n++] = c;
      }
      if(n) writeEscaped(chunk, n);
      if(n < sizeof chunk) break;
    }
  }

  void writeUint32(uint32_t v){
    char tmp[12];
    char* end = tmp + sizeof tmp;
    char* p = end;
    do {
      *--p = char('0' + (v % 10));
      v /= 10;
    } while(v);
    write(p, size_t(end - p));
  }

  void writeUint64(uint64_t v){
    if(v <= UINT32_MAX){
      writeUint32(uint32_t(v));
      return;
    }
    char tmp[24];
    char* end = tmp + sizeof tmp;
    char* p = end;
    do {
      *--p = char('0' + (v % 10));
      v /= 10;
    } while(v);
    write(p, size_t(end - p));
  }

public:
  using WebStream::write;
  // V1 also escapes C0 controls that ArduinoJson copies literally. Keep
  // the legacy status serializer byte-compatible for existing clients.
  bool strictJson = false;
  void separator(){ if(!first) write(','); first = false; }

  void scalar(std::nullptr_t){ write("null", 4); }
  void scalar(bool value){
    if(value) write("true", 4);
    else write("false", 5);
  }
  void scalar(const char* s){
    if(!s){ write("null", 4); return; }
    write('"');
    writeEscaped(s, strlen(s));
    write('"');
  }
  void scalar(const __FlashStringHelper* s){
    if(!s){ write("null", 4); return; }
    write('"');
    writeEscapedP(reinterpret_cast<PGM_P>(s));
    write('"');
  }
  void scalar(const String& s){
    write('"');
    writeEscaped(s.c_str(), s.length());
    write('"');
  }
  // Mirror ArduinoJson 7.4.3's VariantData::setFloat narrowing and wire formatter.
  void scalar(double value){
    ArduinoJson::detail::TextFormatter<StatusStream&> json(*this);
    if(value == float(value)) json.writeFloat(float(value));
    else json.writeFloat(value);
  }
  void scalar(float value){
    ArduinoJson::detail::TextFormatter<StatusStream&> json(*this);
    json.writeFloat(value);
  }
  template<class T, typename std::enable_if<std::is_integral<T>::value && std::is_unsigned<T>::value && !std::is_same<T, bool>::value, int>::type = 0>
  void scalar(T value){
    writeUint64(uint64_t(value));
  }
  template<class T, typename std::enable_if<std::is_integral<T>::value && std::is_signed<T>::value && !std::is_same<T, bool>::value, int>::type = 0>
  void scalar(T value){
    uint64_t uv;
    if(value < 0){
      write('-');
      uv = uint64_t(0) - uint64_t(value);
    } else {
      uv = uint64_t(value);
    }
    writeUint64(uv);
  }

  template<class K, class V> void field(K key, const V& value){
    separator(); scalar(key); write(':'); scalar(value);
  }
  template<class K> void fieldConcat(K key, const char* a, const char* b){
    separator(); scalar(key); write(':'); write('"');
    if(a) writeEscaped(a, strlen(a));
    if(b) writeEscaped(b, strlen(b));
    write('"');
  }
  // Uploaders still report into a small JsonObject; stream one uploader at a time.
  bool members(JsonDocument& doc){
    if(doc.overflowed()) failed = true;
    for(JsonPair p : doc.as<JsonObject>()){
      separator(); scalar(p.key().c_str()); write(':'); serializeJson(p.value(), *this);
    }
    doc.clear();
    return check();
  }
  bool check(){ return !failed || abort(); }
  template<class K> void array(K key){
    separator(); scalar(key); write(':'); write('['); first = true;
  }
  template<class K> void object(K key){
    separator(); scalar(key); write(':'); write('{'); first = true;
  }
  bool object(){
    if(failed || uint32_t(millis() - started) >= 60000) return abort();
    separator(); write('{'); first = true; return true;
  }
  void close(char ch){ write(ch); first = false; }
};

#ifdef IOTAWATT_EMBED_WEBUI
static void handleInfo(){
  Theme::Choice choice;
  PGM_P reason = Theme::resolve(choice);
  const char* configured = *Theme::device ? Theme::device : nullptr;
  const char* overrideId = *choice.cookie ? choice.cookie : nullptr;
  const char* selected = overrideId ? overrideId : configured;
  server.sendHeader(F("Cache-Control"), F("no-store"));
  StatusStream out;
  out.strictJson = true;
  if(!out.begin(appJson_P, false)) return;
  out.write('{');
  out.field(F("api"), 1);
  out.field(F("api_min"), 1);
  out.array(F("caps"));
  out.scalar(F("themes")); out.write(','); out.scalar(F("gz")); out.write(','); out.scalar(F("etag"));
  out.write(','); out.scalar(F("remove"));
#ifdef CORE_3_0
  out.write(','); out.scalar(F("download-pieces"));
#endif
  out.close(']');
  out.field(F("fw"), F(IOTAWATT_VERSION));
  out.field(F("build"), Boot::ledger.build);
  out.field(F("product"), F(IOTAWATT_PRODUCT));
  out.field(F("name"), deviceName);
  out.field(F("tier"), uint8_t(Boot::ledger.tier));
  out.field(F("level"), auth(authAdmin) ? F("admin") : authLocalRead() ? F("local") : F("user"));
  out.object(F("theme"));
  auto themeId = [&](auto key, const char* id){
    if(id) out.field(key, id);
    else out.field(key, FPSTR(Theme::BUILTIN_DEFAULT));
  };
  themeId(F("selected"), selected);
  themeId(F("served"), choice.sd);
  themeId(F("default"), configured);
  out.field(F("reason"), FPSTR(reason));
  out.field(F("override"), overrideId);
  out.close('}');
  out.array(F("deprecated"));
  out.close(']');
  out.close('}');
  out.finish();
}
#endif

// Reuse the status numeric formatter and WebStream's bounded, yielding frames.
// Keep descriptors in flash. A label may cross any number of frame boundaries.
class MetricsStream : public StatusStream {
  PGM_P name;
  void metric(){ flash(PSTR("steadfast_")); flash(name); }
public:
  MetricsStream(){ limitDuration(15000); }
  PGM_P row;
  PGM_P flash(PGM_P s){
    while(ok()){
      char c = pgm_read_byte(s++);
      if(!c) break;
      write(c);
    }
    return s;
  }
  void label(const char* s){
    write('"');
    while(s && *s && ok()){
      char c = *s++;
      if(c == '\\' || c == '"' || c == '\n') write('\\');
      if(uint8_t(c) >= 0x80) c = '?';
      write(c == '\n' ? 'n' : c);
    }
    write('"');
  }
  PGM_P family(PGM_P id, PGM_P help, bool counter = false){
    name = id;
    flash(PSTR("# HELP ")); metric(); write(' '); PGM_P next = flash(help);
    flash(PSTR("\n# TYPE ")); metric(); flash(counter ? PSTR(" counter\n") : PSTR(" gauge\n"));
    return next;
  }
  void labels(PGM_P prefix){ metric(); flash(prefix); }
  void value(int32_t v){ write(' '); scalar(v); write('\n'); }
  void value(uint64_t v){ write(' '); scalar(v); write('\n'); }
  void value(double v){
    write(' ');
    if(isfinite(v)) scalar(v);
    else flash(PSTR("NaN"));
    write('\n');
  }
  void startSingle(bool counter = false){
    if(!ok()) return;
    row = family(row, row + strlen_P(row) + 1, counter);
    metric();
  }
  void single(int32_t v){ startSingle(); value(v); }
  void single(uint64_t v, bool counter = false){ startSingle(counter); value(v); }
  void single(double v){ startSingle(); value(v); }
  // Keep fractional seconds even after months of uptime. Rounding a large
  // counter through the float formatter can look like a reset to Prometheus.
  struct SecondsCounter { uint64_t us; };
  void single(SecondsCounter v){
    startSingle(true);
    write(' ');
    scalar(v.us / 1000000);
    ArduinoJson::detail::TextFormatter<StatusStream&> json(*this);
    json.writeDecimals(v.us % 1000000, 6);
    write('\n');
  }
  void logs(PGM_P id, PGM_P help, uint32_t current, uint32_t history){
    family(id, help);
    labels(PSTR("{log=\"Current\"}")); value(uint64_t(current));
    labels(PSTR("{log=\"History\"}")); value(uint64_t(history));
  }
  void inputs(channelTypes type, PGM_P id, PGM_P help){
    bool first = true;
    for(int i = 0; i < maxInputs && ok(); ++i){
      auto in = inputChannel[i];
      if(!in->isActive() || in->_type != type) continue;
      if(first){ family(id, help); first = false; }
      labels(PSTR("{channel=\"")); scalar(in->_channel);
      flash(PSTR("\",name=")); label(in->_name); write('}');
      // As for /status?inputs, without modifying the window used by scripts.
      double reading = in->_sampleFault == NoVoltage ? 0 : statRecord.accum1[i];
      if(type == channelTypePower) reading = fabs(reading) < 2 ? 0 : (round)(reading); // not Arduino's long macro
      value(reading);
    }
  }
};

// Fixed labels shared with /status. Never expose filenames or raw errors.
static auto logOpName(uint8_t op){
  switch(op){
    case LogIO::Open:   return F("open");
    case LogIO::Seek:   return F("seek");
    case LogIO::Read:   return F("read");
    case LogIO::Write:  return F("write");
    case LogIO::Sync:   return F("sync");
    case LogIO::Close:  return F("close");
    case LogIO::Rename: return F("rename");
    default:            return F("none");
  }
}

static void handleMetrics(){
  if(hasSD && metricsAccess() != MetricsAccess::User && metricsAccess() != MetricsAccess::Open)
    return server.send(404, txtPlain_P, F("Not found"));
  const auto& boot = Boot::ledger;
  const uint32_t heap = ESP.getFreeHeap(), block = ESP.getMaxFreeBlockSize();
  MetricsStream out;
  if(!out.begin(PSTR("text/plain; version=0.0.4; charset=utf-8"))) return;
  out.family(PSTR("build_info"), PSTR("Firmware and CPU."));
  out.labels(PSTR("{version=")); out.scalar(F(IOTAWATT_VERSION));
  out.flash(PSTR(",build=")); out.label(boot.build);
  out.flash(PSTR(",cpu_mhz=\"")); out.scalar(ESP.getCpuFreqMHz()); out.flash(PSTR("\"} 1\n"));
  const auto health = logHealth();
  const double age = Boot::progress.haveRecord ? double((monotonicMillis()-Boot::progress.written)/1000) : NAN;
  // One packed flash table. Generate the calls from the same rows so names and
  // values cannot get out of sync, without a second array on the stack.
#define METRIC_ROWS(X) \
  X("uptime_seconds", "Time since boot.", monotonicMillis()/1000) \
  X("reset_reason", "SDK reset code.", boot.reason) \
  X("crash_streak", "Crash streak.", boot.streak) \
  X("pressure_degraded", "Restart cap: heap 1, fragmentation 2, both 3.", boot.pressureDegraded()) \
  X("tier", "Recovery tier.", uint8_t(boot.tier)) \
  X("heap_free_bytes", "Free heap.", int32_t(heap)) \
  X("min_heap_bytes", "Boot heap minimum.", int32_t(boot.minHeap)) \
  X("max_free_block_bytes", "Largest free block.", int32_t(block)) \
  X("stack_free_bytes", "Stack low water.", int32_t(ESP.getFreeContStack())) \
  X("wifi_connected", "Station online.", int(WiFi.isConnected())) \
  X("wifi_rssi_dbm", "Station RSSI.", int32_t(WiFi.RSSI())) \
  X("wifi_reconnects_total", "Wi-Fi reconnects.", wifiReconnects, true) \
  X("wifi_restarts_total", "Radio restarts.", wifiRestarts, true) \
  X("sd_ok", "SD currently mounted.", int(hasSD)) \
  X("sd_readonly", "SD reads verified after write rejection; recording paused.", int(SdMedia::servingReadOnly())) \
  X("sd_mhz", "SD SPI setting in MHz or 0 offline.", int(hasSD ? SdMedia::mhz : 0)) \
  X("sd_recovery", "0 ready, 1 reset, 2 selector, 3 inspect, 4 auth, 5 config, 6 publish, 7 wait, 8 absent, 9 suspect.", int(SdMedia::status())) \
  X("sd_remounts_total", "Published runtime SD remounts.", uint64_t(SdMedia::remounts), true) \
  X("sd_cid_failures_total", "Failed SD CID probes.", uint64_t(SdMedia::cidFailures), true) \
  X("log_stalled", "Current stalled.", int(health.stalled)) \
  X("log_write_errors_total", "Failed Current writes.", health.writeErrors, true) \
  X("last_durable_key", "Synced Current Unix time or 0.", uint64_t(health.durableKey)) \
  X("storage_state", "0 waiting, 1 recording, 2 stalled, 3 degraded, 4 offline.", int(health.storage)) \
  X("log_pending", "Write pending.", int(Boot::progress.logPending)) \
  X("log_failed", "Terminal failure.", int(logFailed)) \
  X("log_age_seconds", "Last write age or NaN.", age) \
  X("rtc_ok", "RTC running.", int(RTCrunning)) \
  X("rtc_lowbat", "Low RTC battery.", int(RTClowBat)) \
  X("samples_per_cycle", "Samples per cycle.", samplesPerCycle) \
  X("sample_rate_hertz", "AC cycles per second.", cycleSampleRate) \
  X("line_frequency_hertz", "Line frequency.", frequency) \
  X("loop_gap_max_seconds", "Max loop gap over the last 150-300 s.", samplerHealth.recentGapMs() / 1000.0) \
  X("sampling_seconds_total", "Time spent sampling since boot.", MetricsStream::SecondsCounter{samplerHealth.sampleUs}) \
  X("sample_attempts_total", "Channel visits.", sampleAttempts, true) \
  X("sample_skips_total", "Skipped samples.", sampleSkips, true) \
  X("spi_skips_total", "Skipped SPI ops.", spiSkips, true) \
  X("syslog_sent_total", "Syslog sends.", RemoteLog::sender.sent, true) \
  X("syslog_dropped_total", "Syslog drops.", RemoteLog::sender.dropped, true)
#define DESCRIPTOR(id, help, ...) id "\0" help "\0"
  static const char descriptors[] PROGMEM = METRIC_ROWS(DESCRIPTOR);
#undef DESCRIPTOR
  out.row = descriptors;
#define EMIT(id, help, ...) out.single(__VA_ARGS__);
  METRIC_ROWS(EMIT)
#undef EMIT
#undef METRIC_ROWS
  out.family(PSTR("sd_io_errors_total"), PSTR("Failed log file operations since boot."), true);
  for(uint8_t op = 0; op < LogIO::None; ++op){
    out.labels(PSTR("{operation=")); out.scalar(logOpName(op)); out.write('}');
    out.value(uint64_t(LogIO::errors[op]));
  }
  out.family(PSTR("sd_last_failed_op"), PSTR("Last failed log file operation since boot."));
  out.labels(PSTR("{operation=")); out.scalar(logOpName(LogIO::last)); out.flash(PSTR("} 1\n"));
  out.family(PSTR("time_source"), PSTR("Clock source."));
  out.labels(PSTR("{source=")); out.scalar(timeSourceName(timeStatus().source)); out.flash(PSTR("} 1\n"));
  out.logs(PSTR("datalog_firstkey_seconds"), PSTR("First Unix time."), Current_log.firstKey(), History_log.firstKey());
  out.logs(PSTR("datalog_lastkey_seconds"), PSTR("Last Unix time."), Current_log.lastKey(), History_log.lastKey());
  out.logs(PSTR("datalog_size_bytes"), PSTR("File size."), Current_log.fileSize(), History_log.fileSize());
  out.inputs(channelTypePower, PSTR("input_power_watts"), PSTR("Active power."));
  out.inputs(channelTypeVoltage, PSTR("input_voltage_volts"), PSTR("RMS voltage."));
  out.finish();
}

static void emitBootStats(StatusStream& out, const Boot::Ledger& boot){
  out.field(F("uptime_ms"), boot.uptime());
  out.field(F("min_heap"), boot.minHeap);
  out.field(F("min_block"), boot.minBlock);
  out.field(F("reset_reason"), boot.reason);
  out.field(F("restart_tag"), uint8_t(boot.lastTag));
  out.field(F("prior_trace"), boot.priorTrace);
}

static void formatIPv4(IPAddress ip, char out[16]){
  if(!ip.isSet()){
    strcpy_P(out, PSTR("(IP unset)"));
    return;
  }
  uint32_t raw = uint32_t(ip);
  snprintf_P(out, 16, PSTR("%u.%u.%u.%u"),
             unsigned(raw & 0xFFu), unsigned((raw >> 8) & 0xFFu),
             unsigned((raw >> 16) & 0xFFu), unsigned((raw >> 24) & 0xFFu));
}

void handleStatus(){
  trace(T_WEB,0);
  // A dedicated settings request can challenge for Digest. Mixed polls
  // must still work for readers. auth(authAdmin) also admits first-time
  // setup, but not a locked unit. Only expose the warning flag at setup.
  const bool passwords = server.hasArg(F("passwords"));
  const bool showPasswords = (!server.args() || passwords) && auth(authAdmin);
  if(passwords && server.args() == 1 && adminH1 && !showPasswords) return requestAuth();
  StatusStream out;
  const bool wantIntegrations = hasSD && hasFlashArg(PSTR("integrations"));
  if(!out.begin(appJson_P, !wantIntegrations)) return;
  out.write('{');
  if(!server.args() || server.hasArg(F("stats")) || server.hasArg(F("update"))) OTA::emitStatus(out);
  if(server.hasArg(F("device"))){
    out.object(F("device"));
    out.field(F("name"), deviceName);
    out.field(F("timediff"), localTimeDiff);
    out.field(F("allowdst"), timezoneRule ? true : false);
    out.field(F("update"), F("NONE")); // legacy status field
    out.close('}');
  }

  if(!hasSD || server.hasArg(F("stats")) || (!server.args() && SdMedia::servingReadOnly())
#ifdef IOTAWATT_LAB
     || !server.args() // also expose flash interlocks on bare /status
#endif
  ){
    trace(T_WEB,14);
    out.object(F("stats"));
    trace(T_WEB,14);
    out.field(F("cyclerate"), samplesPerCycle);
    trace(T_WEB,14);
    out.field(F("chanrate"), cycleSampleRate);
    out.field(F("spi_skips"), spiSkips);
    out.field(F("sample_skips"), sampleSkips);
    out.field(F("sample_attempts"), sampleAttempts);
    out.field(F("max_loop_gap_ms"), samplerHealth.maxLoopGapMs);
    out.field(F("sampling_duty"), samplerHealth.duty());
    trace(T_WEB,14);
    out.field(F("starttime"), programStartTime);
    trace(T_WEB,14);
    out.field(F("currenttime"), timeValid ? UTCtime() : uint32_t(0));
    trace(T_WEB,14);
    out.field(F("runseconds"), monotonicMillis() / 1000);
    out.field(F("wifi_restarts"), wifiRestarts);
    out.field(F("syslog_sent"), RemoteLog::sender.sent);
    out.field(F("syslog_dropped"), RemoteLog::sender.dropped);
    trace(T_WEB,14);
    out.field(F("stack"), ESP.getFreeHeap());
    out.field(F("cpu_mhz"), ESP.getCpuFreqMHz());
    trace(T_WEB,14);
    out.field(F("version"), F(IOTAWATT_VERSION));
    out.field(F("build"), Boot::ledger.build);
    out.field(F("product"), F(IOTAWATT_PRODUCT));
    trace(T_WEB,14);
    out.field(F("frequency"), frequency);
    trace(T_WEB,14);
    out.field(F("lowbat"), RTClowBat);
    out.field(F("rtc_ok"), RTCrunning);
    out.field(F("rtc_lowbat"), RTClowBat);
    const auto& clock = timeStatus();
    out.field(F("time_source"), timeSourceName(clock.source));
    out.field(F("time_conflict"), clock.conflict);
    out.field(F("log_ahead"), clock.ahead);
    if(monotonicMillis() < clock.step.expires){
      out.object(F("time_step"));
      out.field(F("when"), clock.step.when);
      out.field(F("delta"), clock.step.delta);
      out.field(F("source"), timeSourceName(clock.step.source));
      out.close('}');
    } else out.field(F("time_step"), nullptr);
    out.field(F("time_valid"), timeValid);
    out.field(F("ntp_synced"), ntpSynced);
    if(spiffsUnavailable()) out.field(F("flash_unusable"), true);
    out.field(F("sd_ok"), hasSD);
    out.field(F("sd_readonly"), SdMedia::servingReadOnly());
    out.field(F("sd_mhz"), unsigned(hasSD ? SdMedia::mhz : 0));
    out.field(F("sd_recovery"), unsigned(SdMedia::status()));
    out.field(F("sd_cid_failures_total"), SdMedia::cidFailures);
    out.field(F("sd_remounts_total"), SdMedia::remounts);
    if(SdMedia::phase == SdMedia::Stopped || SdMedia::stage != SdMedia::Idle) out.field(F("sd_quiesced"), true);
#ifdef IOTAWATT_XFER
    out.field(F("xfer_selector_error"), Xfer::selectorError);
#ifdef IOTAWATT_LAB
    out.field(F("lab_scratch"), hasSD && Lab::scratch);
    out.field(F("lab_cmd10_last"), SdMedia::lastProbes);
    out.field(F("lab_cmd10_max"), SdMedia::maxProbes);
    out.field(F("lab_visit_max_us"), SdMedia::maxVisitUs);
    out.field(F("lab_sdro"), Lab::readOnly());
    out.field(F("lab_rtc_injected"), Lab::rtcInjected());
    const auto remaining = Lab::dnsPoll();
    out.field(F("lab_dns_override"), remaining != 0);
    if(remaining) out.field(F("lab_dns_remaining_s"), remaining);
    out.field(F("lab_dns_interrupted"), Lab::lease.interrupted);
#ifdef IOTAWATT_LAB_INFLUX
    out.field(F("lab_uploaders_suppressed"), !remaining);
    out.field(F("lab_dns_probe"), true);
#else
    out.field(F("lab_uploaders_suppressed"), true);
#endif
#endif
#endif
    const auto health = logHealth();
    out.field(F("log_stalled"), health.stalled);
    out.field(F("log_write_errors"), health.writeErrors);
    out.field(F("sd_last_failed_op"), logOpName(LogIO::last));
    out.object(F("sd_io_errors"));
    for(uint8_t op = 0; op < LogIO::None; ++op) out.field(logOpName(op), LogIO::errors[op]);
    out.close('}');
    out.field(F("last_durable_key"), health.durableKey);
    out.field(F("storage_state"), uint8_t(health.storage));
    out.field(F("log_failed"), logFailed);
    out.field(F("log_pending"), Boot::progress.logPending);
    // Without a card, even legacy non-stats polls get this section. Keep it unchanged.
    const auto hold = logHold.active();
    if(hasSD && !logFailed && hold){
      out.object(F("log_hold"));
      out.field(F("reason"), hold == LogHold::Clock ? F("clock") : hold == LogHold::History ? F("history") :
                             hold == LogHold::Rename ? F("rename") : F("gap"));
      out.field(F("since"), logHold.since);
      if(hold == LogHold::Clock) out.field(F("last"), logHold.detail);
      if(hold == LogHold::History || hold == LogHold::Rename) out.field(F("code"), logHold.detail);
      out.close('}');
    } else if(hasSD) out.field(F("log_hold"), nullptr);
    if(IotaLog::damagedHistory) out.field(F("history_damaged"), IotaLog::damagedHistory);
    if(Boot::progress.haveRecord) out.field(F("log_age_s"), (monotonicMillis() - Boot::progress.written) / 1000);
    else out.field(F("log_age_s"), nullptr);
    out.field(F("safe_mode"), Boot::ledger.tier != Boot::Normal);
    out.field(F("tier"), uint8_t(Boot::ledger.tier));
    out.field(F("crash_streak"), Boot::ledger.streak);
    out.field(F("pressure_degraded"), Boot::ledger.pressureDegraded());
    emitBootStats(out, Boot::ledger);
    if(Boot::previous.magic){
      out.object(F("previous_boot"));
      emitBootStats(out, Boot::previous);
      out.close('}');
    }
    out.close('}');
  }
  if(!out.check()) return;

  if(server.hasArg(F("inputs"))){
    trace(T_WEB,15);
    out.array(F("inputs"));
    for(int i=0; i<maxInputs; i++){
      if(inputChannel[i]->isActive()){
        if(!out.object()) return;
        out.field(F("channel"), inputChannel[i]->_channel);
        if(inputChannel[i]->_sampleFault != SampleOK)
          out.field(F("sample_fault"), uint8_t(inputChannel[i]->_sampleFault));
        // The stats window can still contain the pre-outage reading.
        bool off = inputChannel[i]->_sampleFault == NoVoltage;
        if(inputChannel[i]->_type == channelTypeVoltage){
          out.field(F("Vrms"), off ? 0.0 : statRecord.accum1[i]);
          out.field(F("Hz"), off ? 0.0 : statRecord.accum2[i]);
          out.field(F("phase"), inputChannel[i]->getPhase(inputChannel[i]->dataBucket.volts));
        }
        else if(inputChannel[i]->_type == channelTypePower){
          const double gap = inputChannel[i]->sampleGapSeconds();
          if(gap > 0) out.field(F("sample_gap_seconds"), gap);
          double watts = off ? 0.0 : statRecord.accum1[i];
          if(watts > -2 && watts < 2) watts = 0;  // Display only. Outputs use the measured watts.
          if(isfinite(watts)){
            char wbuf[48];
#ifdef IOTAWATT_HOST_TEST
            snprintf(wbuf, sizeof wbuf, "%.0f", watts);
#else
            // Match ESP8266 String(double, 0) -> dtostrf(watts, 2, 0, buf) byte-for-byte.
            if(fabs(watts) < 1e20) dtostrf(watts, 2, 0, wbuf);
            else snprintf_P(wbuf, sizeof wbuf, PSTR("%.0f"), watts);
#endif
            out.field(F("Watts"), wbuf);
          } else out.field(F("Watts"), nullptr);
          double pf = off ? 0.0 : statRecord.accum2[i];
          if(pf != 0){
            pf = watts / pf;
          }
          out.field(F("Pf"), pf);
          if(inputChannel[i]->_reversed){
            out.field(F("reversed"), true);
          }
          double volts = inputChannel[inputChannel[i]->_vchannel]->dataBucket.volts;
          double amps = (volts < 50) ? 0 : inputChannel[i]->dataBucket.VA / volts;
          out.field(F("phase"), inputChannel[i]->getPhase(amps));
          out.field(F("lastphase"), inputChannel[i]->_lastPhase);
        }
        out.close('}');
      }
    }
    out.close(']');
  }

  if(server.hasArg(F("outputs"))){
    trace(T_WEB,16);
    out.array(F("outputs"));
    Script* script = outputs->first();
    statRecord.UNIXtime = UTCtime();
    statRecord.logHours = 1;
    while(script){
      trace(T_WEB,16,1);
      if(!out.object()) return;
      out.field(F("name"), script->name());
      out.field(F("units"), script->getUnits_P());
      if(Boot::ledger.suppressOutputs()) out.field(F("value"), nullptr);
      else out.field(F("value"), script->run(nullptr, &statRecord));
      out.close('}');
      script = script->next();
    }
    out.close(']');
    trace(T_WEB,16,2);
  }

  if(server.hasArg(F("uploaders"))){
    JsonDocument jsonDoc;
    out.array(F("uploaders"));
    auto emit = [&](auto* uploader){
      if(!out.object()) return false;
      JsonObject status = jsonDoc.to<JsonObject>();
      uploader->getStatusJson(status);
      if(!out.members(jsonDoc)) return false;
      out.close('}');
      return true;
    };
    for(char** name = get_uploader_list(); *name; ++name){
      Uploader* uploader = get_uploader_instance(*name);
      if(uploader && !emit(uploader)) return;
    }
#if defined(IOTAWATT_LAB) && defined(IOTAWATT_LAB_INFLUX)
    if(Lab::probe && !emit(Lab::probe)) return;
#endif
    if(PVoutput && !emit(PVoutput)) return;
    out.close(']');
  }

  if(wantIntegrations){
    out.array(F("integrations"));
    for(auto s = integrations->first(); s; s = s->next()){
      auto in = static_cast<integrator*>(s->getParm());
      if(!in) continue;
      if(!out.object()) return;
      out.field(F("name"), s->name());
      out.field(F("state"), in->health());
      out.field(F("failures"), in->failures());
      uint32_t age = in->lastErrorAge();
      if(age == UINT32_MAX) out.field(F("last_error_age_s"), nullptr);
      else out.field(F("last_error_age_s"), age);
      out.close('}');
    }
    out.close(']');
  }

  if(server.hasArg(F("datalogs"))){
    out.array(F("datalogs"));
    auto emit = [&](auto id, IotaLog& data){
      if(!out.object()) return false;
      out.field(F("id"), id);
      out.field(F("firstkey"), data.firstKey());
      out.field(F("lastkey"), data.lastKey());
      out.field(F("size"), data.fileSize());
      out.field(F("interval"), data.interval());
      out.close('}');
      return true;
    };
    if(!emit(F("Current"), Current_log) || !emit(F("History"), History_log)) return;
    for(Script* script = integrations->first(); script; script = script->next()){
      integrator* intgr = (integrator*)script->getParm();
      IotaLog* data = intgr ? intgr->get_log() : nullptr;
      if(data && !emit(script->name(), *data)) return;
    }
    out.close(']');
  }

  if(hasSD && server.hasArg(F("wifi"))){
    trace(T_WEB,19,1);
    out.object(F("wifi"));
    out.field(F("connecttime"), timeValid ? wifiConnectTime : uint32_t(0));
    if(wifiConnectTime){
      out.field(F("SSID"), WiFi.SSID());
      char ipBuf[16];
      formatIPv4(WiFi.localIP(), ipBuf);
      out.field(F("IP"), ipBuf);
      const IPAddress ap = wifiPortalActive() ? IPAddress(setupIP) : wifiSetupAddress(WiFi.localIP(), WiFi.subnetMask());
      if(uint32_t(ap)){
        formatIPv4(ap, ipBuf);
        out.field(F("setupIP"), ipBuf);
      }
      out.field(F("channel"), WiFi.channel());
      out.field(F("RSSI"), WiFi.RSSI());
      out.field(F("mac"), WiFi.macAddress());
    }
    out.close('}');
  }

  if(showPasswords){
    trace(T_WEB,19,2);
    out.object(F("passwords"));
    out.field(F("admin"), adminH1 != nullptr);
    if(adminH1){
      out.field(F("user"), userH1 != nullptr);
      out.field(F("localAccess"), authOptions.mode == ReadMode::Lan);
      out.field(F("readMode"), authOptions.mode == ReadMode::Open ? F("open") :
                               authOptions.mode == ReadMode::Lan ? F("lan") : F("login"));
      out.field(F("authSource"), authSource == AuthSource::Flash ? F("flash") :
                                 authSource == AuthSource::SDCard ? F("sd") : F("none"));
    }
    out.close('}');
  }
  if(!out.check()) return;
  out.close('}');
  out.finish();
}

void handleVcal(){
  trace(T_WEB,1); 
  if( ! (server.hasArg(F("channel")) && server.hasArg(F("cal")))){
    server.send(400, txtJson_P, F("Missing parameters"));
    return;
  }
  JsonDocument jsonDoc;
  JsonObject root = jsonDoc.to<JsonObject>();
  int channel = server.arg(F("channel")).toInt();
  if(channel < 0 || channel >= maxInputs){
    server.send(400, txtJson_P, F("Invalid channel"));
    return;
  }
  float Vrms = sampleVoltage(channel, server.arg(F("cal")).toFloat());
  root[F("vrms")] = Vrms;
  String response = "";
  serializeJson(root, response);
  server.send(200, txtJson_P, response);  
}

#ifdef IOTAWATT_LAB
static void handleLabCommand(){
  if(!adminH1 || !auth(authAdmin)) return returnFail(F("Admin login required"), 423);
  if(server.header(F("X-IotaWatt-Request")) != F("1")) return returnFail(F("X-IotaWatt-Request: 1 required"), 428);
  if(!hasSD || !Lab::scratch) return returnFail(F("Scratch logs required"), 409);
  const String& action = server.arg(F("lab"));
  if(action == F("dnsrestore") && server.args() == 1){
    Lab::restoreDns();
    return returnOK();
  }
  if(action == F("dnsset")){
    uint32_t minutes = 30;
    const bool timed = hasFlashArg(PSTR("minutes"));
    const String& duration = server.arg(F("minutes"));
    if(server.args() != (timed ? 3 : 2) ||
       (timed && !parseUnixSeconds(duration.c_str(), duration.length(), minutes)))
      return returnFail(F("Invalid DNS command"), 400);
    int code = Lab::startDns(server.arg(F("ip")), minutes);
    if(code != 200) return returnFail(F("Cannot arm lab DNS"), code);
    return returnOK();
  }
  if(Lab::dnsPoll()) return returnFail(F("Restore DNS first"), 409);
  if(action == F("stall")){
    if(server.args() != 1) return returnFail(F("No stall parameters"), 400);
    if(Lab::readOnly() || Lab::rtcInjected() || SdMedia::status() || SdMedia::servingReadOnly())
      return returnFail(F("Need writable scratch and verified RTC"), 409);
    static uint64_t nextAllowed = 0;
    const uint64_t now = monotonicMillis();
    if(now < nextAllowed) return returnFail(F("Stall cooldown"), 429);
    nextAllowed = now + 15000;
    // Pause the cooperative sampler/logger, not the SDK or watchdog. No
    // queued work, timer, persistence or user-controlled duration.
    delay(2000);
    return returnOK();
  }
  if(action == F("sdro")){
    const String& on = server.arg(F("on"));
    if(server.args() != 2 || (on != F("1") && on != F("0")))
      return returnFail(F("Expected on=1 or on=0"), 400);
    Lab::setReadOnly(on == F("1"));
    return returnOK();
  }
  const bool restore = action == F("rtcrestore") && server.args() == 1;
  uint32_t epoch = 0;
  if(!restore){
    const String& utc = server.arg(F("utc"));
    if(action != F("rtcset") || server.args() != 2 || !parseUnixSeconds(utc.c_str(), utc.length(), epoch))
      return returnFail(F("Invalid lab command"), 400);
  }
  int code = Lab::writeRTC(restore, epoch);
  if(code != 200) return returnFail(code == 409 ? F("Need recent NTP pair") : F("RTC not set"), code);
  returnOK();
  delay(100);
  Boot::restart(Boot::Admin);
}
#endif

void handleCommand(){
#ifdef IOTAWATT_LAB
  if(hasFlashArg(PSTR("lab"))) return handleLabCommand();
#endif
  if(hasFlashArg(PSTR("resetintegration"))){
    if(SdMedia::blocked) return unavailable();
    if(!adminH1 || !auth(authAdmin)) return returnFail(F("Admin login required"), 423);
    const String& name = server.arg(0);
    if(server.args() != 1 || !name.length()) return returnFail(F("Expected one integration"), 400);
    for(unsigned i = 0; i < name.length(); ++i){
      if(!isalnum((unsigned char)name[i]) && name[i] != '_') return returnFail(F("Invalid name"), 400);
    }
    // Select an exact configured name, and reject ambiguous FAT case aliases.
    integrator* in = nullptr;
    for(auto s = integrations->first(); s; s = s->next()){
      if(strcasecmp(s->name(), name.c_str())) continue;
      if(in || strcmp(s->name(), name.c_str())) return returnFail(F("No unique integration"), 404);
      in = static_cast<integrator*>(s->getParm());
    }
    if(!in) return returnFail(F("No such integration"), 404);
    auto result = in->resetLog();
    if(result == integrator::resetBusy) return returnFail(F("Integration not ready or already rebuilt"), 409);
    if(result != integrator::resetStarted) return returnFail(F("Integration backup failed"), 500);
    return returnOK();
  }
  if(server.arg(F("rotatelogs")) == F("yes")){
    if(SdMedia::blocked) return unavailable();
    if(!adminH1 || !auth(authAdmin)) return returnFail(F("Admin login required"), 423);
    if(!timeValid || !timeStatus().ahead) return returnFail(F("No log ahead"), 409);
    if(rotateLogs(UTCtime())) returnOK();
    else {
      log("Clock recovery: log rotation failed");
      returnFail(F("Log rotation failed"), 500);
    }
    delay(100);
    return Boot::restart(Boot::Admin);
  }
  trace(T_WEB,2); 
  if(server.arg(F("safemode")) == F("exit")){
    // authAdmin alone also admits an unconfigured device. Require an actual Digest login.
    if(!adminH1 || !auth(authAdmin)) return returnFail(F("Admin login required"), 423);
    Boot::retry();
    return returnOK();
  }
  if(server.hasArg(F("restart"))) {
    trace(T_WEB,3); 
    log("Restart command received.");
    return Boot::restart(Boot::Admin, [](bool synced){
      server.send(200, txtPlain_P, synced ? F("ok") : F("Restarting; log sync failed"));
      delay(500);
    });
  }
  if(server.hasArg(F("vtphase"))){
    trace(T_WEB,4); 
    uint16_t chan = server.arg(F("vtphase")).toInt();
    int refChan = 0;
    if(server.hasArg(F("refchan"))){
      refChan = server.arg(F("refchan")).toInt();
    }
    uint16_t shift = 100;
    if(server.hasArg(F("shift"))){
      shift = server.arg(F("shift")).toInt();
    }
    if(chan >= maxInputs || refChan < 0 || refChan >= maxInputs){
      server.send(400, txtPlain_P, F("Invalid channel"));
      return;
    }
    if(shift < 1 || shift >= MAX_SAMPLES){    // B125: samplePhase allocates shift+1 samples
      server.send(400, txtPlain_P, F("Invalid shift"));
      return;
    }
    char response[100];
    snprintf_P(response, sizeof response, PSTR("Phase Shift chan %u ref %d, %.2f"), unsigned(chan), refChan, samplePhase(refChan, chan, shift));
    server.send(200, txtPlain_P, response);
    return; 
  }
  if(server.hasArg(F("sample"))){
    trace(T_WEB,5); 
    uint16_t chan = server.arg(F("sample")).toInt();
    if(chan >= maxInputs){
      server.send(400, txtPlain_P, F("Invalid channel"));
      return;
    }
    int rtc = sampleCycle(inputChannel[inputChannel[chan]->_vchannel], inputChannel[chan]);
    if(rtc){
      char response[100];
      snprintf_P(response, sizeof response, PSTR("Sample Channel %u, return code %d"), unsigned(chan), rtc);
      server.send(200, txtPlain_P, response);
      return;
    }
    getSamples();
    return; 
  }
  if(server.hasArg(F("disconnect"))) {
    trace(T_WEB,6); 
    server.send(200, txtPlain_P, "ok");
    log("Disconnect command received.");
    wifiForget();
    return;
  }
  if(server.hasArg(F("deletelog"))) {
    if(SdMedia::blocked) return unavailable();
    trace(T_WEB,21); 
    String arg = server.arg(F("deletelog"));
    log("deletelog=%s command received.", arg.c_str());
    bool current = arg == F("current") || arg == F("both");
    bool history = arg == F("history") || arg == F("both");
    if(!current && !history) return returnFail(F("Specify current, history, or both."), 400);
    if(current && history){
      current = SdMedia::exists(LIVE_CURRENT);
      history = SdMedia::exists(LIVE_HISTORY);
    }
    // Preflight both *before* retiring either writer, then check again at unlink.
    if((current && !sdCanRemove(LIVE_CURRENT, &Current_log)) ||
       (history && !sdCanRemove(LIVE_HISTORY, &History_log)))
      return returnFail(F("Unsafe SD delete"), 409);
    bool ok = SdMedia::ready() && (!current || Current_log.closeForRotation()) && (!history || History_log.closeForRotation()) &&
              (!current || (sdCanRemove(LIVE_CURRENT) && SdMedia::remove(LIVE_CURRENT) &&
                            IotaLog::retireCurrent())) && (!history || sdRemove(LIVE_HISTORY));
    if(ok) server.send(200, txtPlain_P, F("ok"));
    else returnFail(F("SD delete failed"), 409);
    delay(1000);
    return Boot::restart(Boot::Admin);
  }
  server.send(400, txtPlain_P, F("Unrecognized request"));
}

// Serialize one feed at a time: holding the complete array and a second
// copy of its JSON can exhaust the heap on a unit with many outputs.
void handleGetFeedList(){
  trace(T_WEB,18);
  StatusStream out;
  if(!out.begin(appJson_P)) return;
  out.write('[');
  auto feed = [&](const char* prefix, auto tag, const char* name){
    if(!out.object()) return false;
    out.fieldConcat(F("id"), prefix, name);
    out.field(F("tag"), tag);
    out.field(F("name"), name);
    out.close('}');
    return out.check();
  };
  for(int i=0; i<maxInputs; i++){
    auto* input = inputChannel[i];
    if(!input->isActive()) continue;
    if(input->_type == channelTypeVoltage){
      if(!feed("IV", F("Voltage"), input->_name)) return;
    } else if(input->_type == channelTypePower){
      if(!feed("IP", F("Power"), input->_name) || !feed("IE", F("Energy"), input->_name)) return;
    }
  }
  for(Script* script = outputs ? outputs->first() : nullptr; script; script = script->next()){
    const char* name = script->name();
    if(strchr(name, ' ')) continue;
    if(script->unit() == Volts){
      if(!feed("OV", F("Voltage"), name)) return;
    } else if(script->unit() == Watts){
      if(!feed("OP", F("Power"), name) || !feed("OE", F("Energy"), name)) return;
    } else if(!feed("OO", F("Outputs"), name)) return;
  }
  out.close(']');
  out.finish();
}

void handleGetFeedData(){
  serverAvailable = false;
  getFeedData();
  return;
}

void handleQuery(){
  const uint32_t start = millis();
  // Also reached through the legacy ?download=yes alias.
  if(!hasSD || !validConfig) return unavailable();
  // Series discovery uses configuration only, even during log recovery.
  if(strcasecmp_P(server.arg(F("show")).c_str(), PSTR("series")) != 0 &&
     (logFailed || Boot::ledger.tier == Boot::Restricted || !timeValid ||
      (!Current_log.isOpen() && !(SdMedia::servingReadOnly() && History_log.isOpen())))) return unavailable();
  trace(T_WEB,50);
  std::unique_ptr<CSVquery> query(new (std::nothrow) CSVquery());
  if(!query) return unavailable();
  bool ready = query->setup(start);
  if(query->rowDeadlineReached()){
    server.sendHeader(F("Retry-After"), F("60"));
    return server.send(503, txtPlain_P, F("Query timed out. Try a smaller range or a coarser group."));
  }
  if(!ready){
    trace(T_WEB,51);
    if(query->unavailable()){
      return unavailable();
    }
    String response(F("{\"error\":\"invalid query. "));
    response += query->failReason();
    response += F("\"}");
    server.send(400, txtPlain_P, response);
  } else {
    trace(T_WEB,52);
    const char* type = server.hasArg(F("download")) ? PSTR("application/octet-stream") :
                       query->isJson() ? appJson_P : txtPlain_P;
    WebStream stream(start, CSVquery::budgetMs);
    if(stream.begin(type)){
      bool finalized = false;
      while(true){
        size_t cap = stream.payloadCap();
        size_t n = query->readResult(stream.payloadBuf(), int(cap));
        if(!n) break;
        bool eof = n < cap && !query->timedOut() && !query->unavailable();
        uint32_t sending = millis();
        if(!stream.sendPayload(n, eof)){
          finalized = true;
          break;
        }
        query->frameTime(millis()-sending);
        if(eof){
          finalized = true;
          break;
        }
        yield();
      }
      if(stream.stalled || query->timedOut() || query->unavailable()){
        stream.abort();
        if(query->bufferFailed()) log("query: field buffer failed, transfer aborted.");
        else if(query->unavailable()) log("query: log read failed, transfer aborted.");
        else log("query: time limit reached, transfer aborted.");
      } else if(!finalized) stream.finish();
    }
  }
  trace(T_WEB,59);
}

        // Tools → Wi-Fi: switch a working IoTaWatt to another network, back to the old one if it doesn't
        // connect (wifiSwitch.h). Only acknowledge an accepted trial.

void handleWifiChange(){
  const bool setup = WebConnection::index(server.client()) == SOFTAP_IF + 1;
  if(setup) wifiPortalUsed();
  String ssid = server.arg(F("ssid"));
  String psk = server.arg(F("psk"));
  if( ! wifiCredentialsValid(ssid.c_str(), psk.c_str())){
    server.send(400, txtPlain_P, F("A network name of 1-32 characters, and a password of 8-63 characters (or none for an open network)."));
    return;
  }
  if(wifiSwitching()){
    server.send(409, txtPlain_P, F("A network change is already under way."));
    return;
  }
  String prior = WiFi.SSID();
  if(!wifiSwitchStart(ssid, psk)) return unavailable();
  if(setup) server.send(202, txtPlain_P, F("Trying for one minute. On success the setup hotspot closes."));
  else server.send(202, txtPlain_P, String(F("Switching to ")) + ssid + F(". If it can't connect within a minute, it goes back to ") +
              prior + F(". Then open the IoTaWatt again (its address may change on the new network)."));
}

void handleWifiScan(){
  String json = wifiScanJson();
  if( ! json.length()){
    server.send(202, appJson_P, F("{\"scanning\":true}"));
    return;
  }
  server.send(200, appJson_P, json);
}

  
    

/*****************************************************************************************************
 * Every source and policy change requires an admin password, a real Digest login
 * and a custom header (a cross-site form cannot supply it). The upload callback
 * runs before the dispatcher and must also check at START, before writing to SD.
 ****************************************************************************************************/

enum localUpdateRefusal { localUpdateOK = 0, localUpdateNoAdminPassword, localUpdateNotLoggedIn, localUpdateNoHeader,
#ifdef IOTAWATT_LAB
  localUpdateLabFault,
#endif
};

        // S37: the login is the request's own decision (made once, before any work): with an admin
        // password set, auth(authAdmin) means a real admin Digest login, since "Unrestricted LAN access"
        // never reaches the admin level. It can be asked any number of times.

static localUpdateRefusal localUpdateCheck(){
  if( ! adminH1) return localUpdateNoAdminPassword;
  if( ! auth(authAdmin)) return localUpdateNotLoggedIn;
  if(server.header(F("X-IotaWatt-Update")) != F("1")) return localUpdateNoHeader;
#ifdef IOTAWATT_LAB
  if(Lab::rtcInjected() || Lab::readOnly() || Lab::dnsPoll()) return localUpdateLabFault;
#endif
  return localUpdateOK;
}

        // Answer a refusal. Returns true if it was one.

static bool localUpdateAnswer(localUpdateRefusal refusal){
  switch(refusal){
    case localUpdateOK: return false;
#ifdef IOTAWATT_LAB
    case localUpdateLabFault:
      server.send(409, txtPlain_P, F("Restore DNS, clear sdro and verify RTC with two NTP addresses before updating."));
      break;
#endif
    case localUpdateNoAdminPassword:
      server.send(423, txtPlain_P, F("Set an admin password before using local updates."));
      break;
    case localUpdateNotLoggedIn:
      requestAuth();
      break;
    case localUpdateNoHeader:
      server.send(428, txtPlain_P, F("Use the Firmware Update page."));
      break;
  }
  return true;
}

void webUpdateBegin(){
  OTA::summary = {};
  OTA::refresh();
  sdRemove(F("download/upload.tmp")); // interrupted upload only, never a user-selected SD image
}

static bool uploadAuthorized = false;             // this request's upload passed localUpdateCheck()
static String uploadRequest;                      // that request's Authorization: identifies *** in the done handler
static bool uploadReceived = false;               // and its file part was stored completely
static uint32_t uploadSize = 0;
static uint32_t uploadStartMs = 0;                // when the file part started arriving (B143)


        // Room for a single staged image. Unknown: attempt checked writes.
static bool sdHasRoom(uint64_t bytes){
  fs::FSInfo64 info;
  if(!SdMedia::ready()) return false;
  if( ! SDFS.info64(info)) return true;
  return info.totalBytes - info.usedBytes >= bytes;
}

        // Answer and close at once, as for a refused login: receiving the rest of the image would only
        // hold up sampling and logging.
static void uploadRefuse(int code, PGM_P why){
  uploadAuthorized = false;
  uploadRequest = String();
  String reason(FPSTR(why));
  log("Updater: upload not stored: %s; logging continues.", reason.c_str());
  server.send(code, txtPlain_P, String(F("Upload not stored: ")) + reason + ".");
  auto&& client = server.client();
  webCloseRefused(client);
}

void handleUpdateUpload(){
  HTTPUpload& upload = server.upload();
  if(upload.status == UPLOAD_FILE_START){
    uploadFile.close(); // release even a stale previous upload before opening another
    uploadReceived = false;
    uploadSize = 0;
    uploadRequest = server.header(F("Authorization"));
    uploadAuthorized = !localUpdateAnswer(localUpdateCheck()) && !webGuardRefuse(webHeavy, false);
    if( ! uploadAuthorized){                        // S37: refused: answered now, and the connection
      { auto&& refused = server.client(); webCloseRefused(refused); }             // closed so the body isn't read (the library then
      return;                                       // reports the upload aborted; no done handler)
    }
    SdMedia::mkdir(F("download"));
    if(!sdRemove(F("download/upload.tmp"))) return uploadRefuse(409, PSTR("unsafe SD delete"));
    if( ! sdHasRoom(OTA::MaxBytes)) return uploadRefuse(413, PSTR("the SD card is too full"));
    uploadFile = SdMedia::open(F("download/upload.tmp"), FILE_WRITE);
    if(!uploadFile || uploadFile.size()){
      if(uploadFile) uploadFile.close();
      return uploadRefuse(500, PSTR("cannot create staging file"));
    }
    uploadStartMs = millis();
          // The request is received inside one server.handleClient() call, so the sampling and logging
          // services don't run until it is done: the data has a gap for the length of the transfer, and
          // the message log says so at both ends (B143).
    log("Updater: receiving a firmware upload; logging pauses until it is installed.");
  }
  else if( ! uploadAuthorized){
    return;
  }
  else if(upload.status == UPLOAD_FILE_WRITE){
          // B147: the receive runs inside one server.handleClient() call with logging paused, so the
          // datalog watchdog is held off while the file arrives; without this a slow transfer restarted
          // the device mid-receive (268 s once). Only for bytes that were stored.
          // S16: no larger than a release can be (an upload could otherwise fill the SD card and stop
          // data logging), and every write checked (a full card).
    uploadSize += upload.currentSize;
    const bool large = uploadSize > OTA::MaxBytes;
    if(!large && uploadFile.write(upload.buf, upload.currentSize) == upload.currentSize) return dataLogWDTFeed();
    uploadFile.close();
    sdRemove(F("download/upload.tmp"));
    uploadRefuse(413, large ? PSTR("too large for a release") : PSTR("SD card full"));
  }
  else if(upload.status == UPLOAD_FILE_END){
    if(uploadFile){
      uploadReceived = uploadFile.close();
      if(uploadReceived) log("Updater: upload received in %u seconds; the data has a gap for that time.",
                             (unsigned)((millis() - uploadStartMs + 500) / 1000));
    }
  }
  else if(upload.status == UPLOAD_FILE_ABORTED){
    if(uploadFile) uploadFile.close();
    sdRemove(F("download/upload.tmp"));
    uploadAuthorized = false;
    uploadEnded();
  }
}

static void installStaged(const String& path, OTA::Intent::Source source, uint32_t expected){
  SdMedia::Stream file = SdMedia::open(path.c_str(),FILE_READ);
  OTA::Intent result{};
  String error;
  int code = 400;
  if(file && !file.isDirectory() && (source == OTA::Intent::SDCard || file.size() == expected)){
    if(!IotaLog::syncAll()) error = F("Log sync failed");
    else code = OTA::install(file,source,server.arg(F("older")) == F("yes"),result,error);
  }
  if(file) file.close();
  if(source != OTA::Intent::SDCard){
    sdRemove(path);
    if(error.length() || code != 200) uploadEnded();
  }
  if(error.length()) return returnFail(error,400);
  if(code == 409) return returnFail(F("Older build. Allow downgrade to install."),409);
  if(code != 200) return returnFail(F("Image rejected. Check format, signature and policy."),code);
  server.sendHeader(F("X-IotaWatt-Build"),result.build);
  server.send(200,txtPlain_P,F("Firmware installed, restarting."));
  delay(1000);
  Boot::restart(Boot::Update);
}

void handleUpdateUploadDone(){
        // The file must be this request's own (S13): an earlier request's upload whose done handler the
        // library skipped has a different Authorization. Never carried over.
  bool thisRequest = uploadRequest.length() && server.header(F("Authorization")) == uploadRequest;
  bool received = thisRequest && uploadAuthorized && uploadReceived;
  bool refused = localUpdateAnswer(localUpdateCheck());
  if(uploadAuthorized && (!received || refused)) uploadEnded();
  uploadAuthorized = uploadReceived = false;
  uploadRequest = "";
  if(refused) return;
  if( ! received){
    server.send(400, txtPlain_P, F("No release file received."));
    return;
  }
  installStaged(F("download/upload.tmp"), OTA::Intent::Upload, uploadSize);
}

void handleUpdateMode(){
  if(localUpdateAnswer(localUpdateCheck())) return;
  int code = OTA::change(server.arg(F("mode")), server.arg(F("pem")),
    server.arg(F("also_release")) == F("yes"), server.arg(F("persistent")) == F("yes"),
    server.arg(F("confirm")) == F("unsigned"));
  if(code == 200) return returnOK();
  returnFail(F("Policy not saved. Check key, confirmation and SD card."),code);
}

void handleUpdateSD(){
  if(localUpdateAnswer(localUpdateCheck())) return;
  String path = server.arg(F("path"));
  if(!sdPathSafe(path) || path.length()<5 ||
     !path.substring(path.length()-4).equalsIgnoreCase(F(".bin")))
    return returnFail(F("Use an absolute .bin path"),400);
  installStaged(path,OTA::Intent::SDCard,0);
}

void handleDSTtest(){
    const String& from = server.arg(F("begin"));
    const String& to = server.arg(F("end"));
    uint32_t begin, end;
    if(!parseUnixSeconds(from.c_str(), from.length(), begin) ||
       !parseUnixSeconds(to.c_str(), to.length(), end) || begin > end){
      return returnFail(F("Invalid time range"), 400);
    }
    xbuf buf;
    while(begin <= end){
      buf.printf_P(PSTR("UTC %u, %s, Local %u, %s, UTC %u, %s"),
        unsigned(begin), datef(begin).c_str(),
        unsigned(localTime(begin)), datef(localTime(begin)).c_str(),
        unsigned(UTCtime(localTime(begin))), datef(UTCtime(localTime(begin))).c_str());
      if(begin != UTCtime(localTime(begin))){
        buf.print(F(" FAILED"));
      }
      buf.println();
      if(end - begin < 60) break;
      begin += 60;
      if(buf.available() > 8000){
        buf.println(F("too big"));
        break;
      }
    }
    server.send(200, txtPlain_P, buf.readString(buf.available()).c_str());
}
        // Seems to work better when sending chunk as a single write
        // including chunk header, body, and footer (\r\n).
        // This function accepts a char* buffer and length to send.
        // Buffer must have 6 bytes free at start for header and
        // must be long enough to add two byte footer.
        // bufPos is end of body (chunksize+6).

size_t sendChunk(char* buf, size_t bufPos){
  snprintf(buf, 6, "%04x\r", unsigned(bufPos - 6));
  *(buf+5) = '\n';
  memcpy(buf+bufPos,"\r\n",2);
  return server.client().write(buf,bufPos+2);
}
