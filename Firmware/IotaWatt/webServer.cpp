#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
#include "webServer.h"
#include "webui.h"
#else
#include "IotaWatt.h"
#include "uploaders/Uploader_Registry.h"
#endif
#include "webGuard.h"
#include "monotonic.h"
#include "logRotation.h"
#include "wifiSwitch.h"
#include "sdPath.h"
#include "configFile.h"
#include "sdDelete.h"
#include "releaseVersion.h"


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

WebGuard webGuard;                      // overload guard state (webGuard.h)

        // Refuse a request with 503 when the guard says so; log the refusals at most once a minute.

static void webGuardLog(){
  log("webServer: busy, refused %u request(s) for low memory (heap %u) and %u for coming too fast",
      webGuard.refusedHeap, ESP.getFreeHeap(), webGuard.refusedFast);
  webGuard.refusedHeap = webGuard.refusedFast = 0;
  webGuard.lastLogMs = millis();
  webGuard.logged = true;
}

static bool webGuardRefuse(const String& uri, bool charge = true){
  bool deviceOnly = server.args() == 1 && server.hasArg(F("device"));      // the menu bar's /status?device=yes
  webGuardReason reason = webGuardCheck(webGuard, webRequestCost(uri.c_str(), deviceOnly), ESP.getFreeHeap(), millis(),
                                        (uint32_t)server.client().remoteIP(), charge);
  bool due = millis() - webGuard.lastLogMs >= 60000UL;
  if(reason == webGuardOK){
    if(due && (webGuard.refusedHeap || webGuard.refusedFast)) webGuardLog();   // the refusals since the last line
    return false;
  }
  if(reason == webGuardLowHeap) webGuard.refusedHeap++;
  else webGuard.refusedFast++;
  if( ! webGuard.logged || due) webGuardLog();
  server.sendHeader(F("Retry-After"), String(webGuardRetryAfter(reason)));
  server.send(503, txtPlain_P, F("Busy, try again shortly\r\n"));
  return true;
}

/*****************************************************************************************************
 * Requests that change something, sent by a browser from another web site, are refused (S28). Modern
 * browsers say where a request comes from in Sec-Fetch-Site: "none" (typed into the address bar),
 * "same-origin" (the IoTaWatt's own pages), "same-site"/"cross-site" (another site, e.g. a page that
 * posts a form to the IoTaWatt). Scripts and curl send no Sec-Fetch-Site. So a change is refused only
 * when the browser says it came from another site, unless it carries X-IotaWatt-Request, which the web
 * pages send with every request (iotanav.js) and another site can't (a custom header needs a CORS
 * preflight this server never grants). Scripts, typed URLs and the pages work as before, with or
 * without passwords. Covered: GETs and POSTs that change state; read-only requests (Home Assistant's
 * polling of /status and /query among them) and PUT/DELETE (already preflighted) are unchanged.
 * Browsers too old to send Sec-Fetch-Site (before 2023) aren't protected: an admin password is.
 ****************************************************************************************************/

bool requestChangesState(const String& uri){
  if(server.method() == HTTP_POST){
    return uri == F("/graph/create") || uri == F("/graph/update") || uri == F("/graph/delete") ||
           uri == F("/auth") || uri == F("/edit") || uri == F("/wifi");
  }
  if(server.method() == HTTP_GET){
    if(uri == F("/update")) return true;                          // installs a release
    if(uri == F("/command")){
      return server.hasArg(F("restart")) || server.hasArg(F("disconnect")) ||
             server.hasArg(F("deletelog")) || server.hasArg(F("rotatelogs")) || server.hasArg(F("safemode"));
    }
  }
  return false;
}

bool requestConfirmed(){
  if(server.hasHeader(F("X-IotaWatt-Request"))) return true;
  String site = server.header(F("Sec-Fetch-Site"));
  if( ! site.equals(F("cross-site")) && ! site.equals(F("same-site"))) return true;   // typed, own page, or a script
  server.send(403, txtPlain_P, F("Refused: a change requested by another web site. Use the IoTaWatt's own pages."));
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
static const char rStatus[]   PROGMEM = "/status";
static const char rVcal[]     PROGMEM = "/vcal";
static const char rCommand[]  PROGMEM = "/command";
static const char rList[]     PROGMEM = "/list";
static const char rEdit[]     PROGMEM = "/edit";
static const char rFeedList[] PROGMEM = "/feed/list.json";
static const char rFeedData[] PROGMEM = "/feed/data.json";
static const char rGCreate[]  PROGMEM = "/graph/create";
static const char rGUpdate[]  PROGMEM = "/graph/update";
static const char rGDelete[]  PROGMEM = "/graph/delete";
static const char rGGetall[]  PROGMEM = "/graph/getall";
static const char rGGetplus[] PROGMEM = "/graph/getallplus";
static const char rAuth[]     PROGMEM = "/auth";
static const char rNullreq[]  PROGMEM = "/nullreq";
static const char rQuery[]    PROGMEM = "/query";
static const char rDSTtest[]  PROGMEM = "/DSTtest";
static const char rWifi[]     PROGMEM = "/wifi";
static const char rWifiScan[] PROGMEM = "/wifi/scan";
static const char rUpdUpload[] PROGMEM = "/update/upload";
static const char rUpdKey[]   PROGMEM = "/update/key";

static const webRoute webRoutes[] PROGMEM = {
  {rStatus,   HTTP_GET,    authUser,  handleStatus},
  {rVcal,     HTTP_GET,    authAdmin, handleVcal},
  {rCommand,  HTTP_GET,    authAdmin, handleCommand},
  {rList,     HTTP_GET,    authAdmin, printDirectory},        // control plane (Files): see Docs/api.rst
  {rEdit,     HTTP_DELETE, authAdmin, handleDelete},
  {rEdit,     HTTP_PUT,    authAdmin, handleCreate},
  {rEdit,     HTTP_POST,   authAdmin, nullptr},               // SD upload: server.on() (Setup.cpp)
  {rFeedList, HTTP_GET,    authUser,  handleGetFeedList},
  {rFeedData, HTTP_GET,    authUser,  handleGetFeedData},
  {rGCreate,  HTTP_POST,   authAdmin, handleGraphCreate},
  {rGUpdate,  HTTP_POST,   authAdmin, handleGraphCreate},
  {rGDelete,  HTTP_POST,   authAdmin, handleGraphDelete},
  {rGGetall,  HTTP_GET,    authUser,  handleGraphGetall},
  {rGGetplus, HTTP_GET,    authUser,  handleGraphGetallplus},
  {rAuth,     HTTP_POST,   authAdmin, handlePasswords},
  {rNullreq,  HTTP_GET,    authUser,  returnOK},
  {rQuery,    HTTP_GET,    authUser,  handleQuery},
  {rDSTtest,  HTTP_GET,    authAdmin, handleDSTtest},         // a diagnostic, not data
  {rWifi,     HTTP_POST,   authAdmin, handleWifiChange},      // control plane (wifiSwitch.h)
  {rWifiScan, HTTP_GET,    authAdmin, handleWifiScan},
  {rUpdUpload, HTTP_POST,  authAdmin, nullptr},               // local firmware update: server.on() (Setup.cpp)
  {rUpdKey,   HTTP_POST,   authAdmin, handleUpdateKey},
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
        // checks (S3). Root files, /user/ and /graphs/ are for the user login; /config* and every other
        // folder need the admin login, as do the ESP's files (/esp_spiffs/: settings, S25). A folder
        // serves its index.htm: loadFromSdCard() asks again with that path.

authLevel sdLevel(const String& path){
  String lower = path;
  lower.toLowerCase();
  if( ! lower.startsWith("/")) lower = '/' + lower;
  if(lower.startsWith(F("/esp_spiffs/")) || lower.startsWith(F("/config"))) return authAdmin;
  if(lower.startsWith(F("/user/")) || lower.startsWith(F("/graphs/"))) return authUser;
  return lower.substring(1).indexOf('/') == -1 ? authUser : authAdmin;
}

authLevel webLevel(const String& uri, HTTPMethod method){
  webRoute r;
  if(webRouteFind(uri.c_str(), method, r)) return r.level;
  return sdLevel(uri);
}

static void unavailable(){
  server.sendHeader(F("Retry-After"), F("60"));
  server.send(503, txtPlain_P, F("Unavailable during recovery"));
}

// A buffered request can outlive the AP, but its prefix may also be a
// routed LAN. Reserve it only from successful setup through socket drain.
static uint32_t setupIP = 0, setupMask = 0;
static uint64_t setupDrainUntil = 0;
bool webSetupNetwork(){
  ip_info ap{};
  if(wifi_get_ip_info(SOFTAP_IF, &ap) && ap.ip.addr && ap.netmask.addr){
    setupIP = ap.ip.addr;
    setupMask = ap.netmask.addr;
    setupDrainUntil = 0;
    return true;
  }
  return false;
}

void webPollSetupNetwork(){
  if(!setupIP) return;
  if(WiFi.getMode() & WIFI_AP) setupDrainUntil = 0;
  else if(!setupDrainUntil) setupDrainUntil = monotonicMillis() + 10000;
  else if(monotonicMillis() >= setupDrainUntil) setupIP = setupMask = 0;
}

static bool setupClient(WiFiClient& client){
  if(!setupIP || !setupMask) return false;
  // lwIP may accept the station address on the AP interface. A new STA
  // lease can also reuse the former AP address while sockets drain.
  const uint32_t sta = WiFi.isConnected() ? uint32_t(WiFi.localIP()) : 0;
  if(uint32_t(client.localIP()) == setupIP && setupIP != sta) return true;
  const uint32_t peer = client.remoteIP();
  if((peer ^ setupIP) & setupMask) return false;
  // The cached AP subnet can be today's LAN. If both match, the local
  // address decides; the hook still requires a live station socket.
  const uint32_t mask = WiFi.subnetMask();
  return !sta || !mask || ((peer ^ sta) & mask);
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
  server.send(200, F("text/html"), F(
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>IoTaWatt Wi-Fi</title><style>body{font:1rem system-ui;margin:2rem auto;"
    "max-width:22rem;padding:1rem}input,button{display:block;margin:.4rem 0 1rem;"
    "padding:.6rem;font:inherit;width:100%;box-sizing:border-box}</style>"
    "<h1>IoTaWatt Wi-Fi</h1><p>Connect to a 2.4 GHz network. Settings are saved only after a successful connection.</p>"
    "<form method=post action=/wifi><label>Network name<input name=ssid maxlength=32 required autocapitalize=none></label>"
    "<label>Password (blank for open networks)<input name=psk type=password maxlength=64 autocomplete=off></label>"
    "<button>Connect</button></form></html>"));
}

void handleRequest(){
        // B142: only the heap is checked before the login. A 401 challenge reaches no handler, so it
        // costs the caller nothing: Home Assistant authenticates every request, and the guard used to
        // spend its burst twice over that way. The bucket is charged once a handler is about to run.
        // S37: then the login, before any other work: a request that needs one and hasn't got it gets
        // its 401 here (or earlier, in the request hook), whatever it asks for.
  String uri = server.uri();
  HTTPMethod method = server.method();
  if(webGuardRefuse(uri, false)) return;                            // B142: heap only
  if(setupClient(server.client())){
    if(!wifiPortalActive()) return server.client().stop();
    if(method == HTTP_GET) return setupPage();
    const String host = IPAddress(setupIP).toString();
    const String origin = server.header(F("Origin"));
    if(method != HTTP_POST || uri != F("/wifi") || !host.length() || server.hostHeader() != host ||
       !origin.startsWith(F("http://")) || origin.length() != 7 + host.length() || !origin.endsWith(host)){
      server.send(403, txtPlain_P, F("Use the setup page."));
      return;
    }
  }
  if( ! authenticate(webLevel(uri, method))) return;                // S37: the login, before anything else
  if(!hasSD){
    // The password file is on the card. Only public, embedded assets and diagnostics are available.
    if(method == HTTP_GET && uri == F("/status")){
      if(!webGuardRefuse(uri)) handleStatus();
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
  String message = "Not found: ";
  message += (server.method() == HTTP_GET)?"GET":"POST";
  message += ", URI: ";
  message += server.uri();
  server.send(404, txtPlain_P, message);
}

/*****************************************************************************************************
 * S37: refuse a request before the library reads its body. The library reads a POST's whole body into
 * memory before any handler runs, and keeps reading an upload's body after its handler refused it;
 * meanwhile the main loop doesn't sample or log, and after 300 s the datalog WDT restarts the device.
 * So the server's request hook (core 3, set in Setup.cpp) calls webEarlyCheck() right after the
 * request line, with the bytes already received: if the whole header block is there, the login is
 * decided from it (authDecide: reused by every later check of the request), and a request with a body
 * that may not proceed is answered and closed at once. A request without a body is left to the router,
 * which answers it in the usual way (the connection stays open for the client's retry). If the headers
 * aren't all there yet, nothing is decided and the router decides as before.
 *
 * A body the handlers will read whole (anything but an upload) is bounded: the largest one the pages
 * send is a saved graph (at most GRAPH_FILE_MAX of JSON, URL-encoded: up to three times that).
 ****************************************************************************************************/

#define WEB_MAX_POST_BODY (3UL * 8192UL + 64UL)   // admin: a saved graph (GRAPH_FILE_MAX), URL-encoded
#define WEB_MAX_USER_BODY 1024UL                   // user level: no page posts there at all

        // The header block the hook can see: the bytes after the request line, in the first packet. A
        // request with no headers starts with the blank line itself. Only the values used are copied.

static String webHeaderValue(const char* block, size_t v, size_t vEnd){
  while(v < vEnd && (block[v] == ' ' || block[v] == '\t')) v++;
  while(vEnd > v && (block[vEnd-1] == ' ' || block[vEnd-1] == '\t')) vEnd--;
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
  while(line + 2 < end){
    size_t eol = line;
    while(eol + 1 < end && ! (block[eol] == '\r' && block[eol+1] == '\n')) eol++;
    size_t colon = line;
    while(colon < eol && block[colon] != ':') colon++;
    if(colon < eol){
      size_t nameLen = colon - line;
      const char* name = block + line;
      if(nameLen == 13 && strncasecmp(name, "Authorization", 13) == 0) h.authorization = webHeaderValue(block, colon + 1, eol);
      else if(nameLen == 14 && strncasecmp(name, "Content-Length", 14) == 0) h.contentLength = strtoul(webHeaderValue(block, colon + 1, eol).c_str(), nullptr, 10);
      else if(nameLen == 12 && strncasecmp(name, "Content-Type", 12) == 0) h.multipart = webHeaderValue(block, colon + 1, eol).startsWith(F("multipart/"));
      else if(nameLen == 17 && strncasecmp(name, "Transfer-Encoding", 17) == 0) h.chunked = webHeaderValue(block, colon + 1, eol).indexOf(F("chunked")) >= 0;
    }
    line = eol + 2;
  }
  return h;
}

        // A refused request's connection is closed. First what has already arrived is read and dropped:
        // closing with unread data makes TCP answer with a reset, which can make the client lose the 401
        // it was just sent (a browser then shows "connection reset" instead of asking for the password).
        // Only what is already here: nothing more of the body is waited for.

void webCloseRefused(WiFiClient& client){
  uint8_t drop[128];
  for(int i = 0; i < 64 && client.available() > 0; i++){  // at most 8 KB: a few packets
    if(client.read(drop, sizeof drop) <= 0) break;
  }
  client.stop();
}

static HTTPMethod webMethod(const char* name){
  if(strcmp(name, "POST") == 0) return HTTP_POST;
  if(strcmp(name, "PUT") == 0) return HTTP_PUT;
  if(strcmp(name, "DELETE") == 0) return HTTP_DELETE;
  if(strcmp(name, "PATCH") == 0) return HTTP_PATCH;
  if(strcmp(name, "HEAD") == 0) return HTTP_HEAD;
  if(strcmp(name, "OPTIONS") == 0) return HTTP_OPTIONS;
  return HTTP_GET;
}

webEarlyAction webEarlyCheck(const char* method, const String& path, const char* block, size_t len,
                             uint32_t remoteIP, size_t& headerLength){
  webHeaders h = webPeekHeaders(block, len);
  headerLength = h.length;
  if( ! h.complete) return webEarlyContinue;            // the router decides, as before
  const char* hashMethod = strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 ||
                           strcmp(method, "DELETE") == 0 ? method : "GET";   // as the hash has always named them
  authDecide(hashMethod, path, h.authorization, remoteIP);
  if( ! h.contentLength && ! h.chunked) return webEarlyContinue;   // no body: the router answers
  HTTPMethod m = webMethod(method);
  authLevel level = webLevel(path, m);
  if( ! auth(level)) return webEarlyRefuse;
  webRoute route;
  bool upload = webRouteFind(path.c_str(), m, route) && ! route.fn && h.multipart;   // streamed to the SD card
  if(upload) return webEarlyContinue;
  uint32_t limit = level == authUser ? WEB_MAX_USER_BODY : WEB_MAX_POST_BODY;      // a body held in memory
  if(h.chunked || h.contentLength > limit) return webEarlyTooLarge;
  return webEarlyContinue;
}

#ifdef CORE_3_0
ESP8266WebServer::ClientFuture webRequestHook(const String& method, const String& url, WiFiClient* client,
                                              ESP8266WebServer::ContentTypeFunction){
  authRequestReset();                                   // a new request: nothing of the last one carries over
  // Upload handlers bypass handleRequest(). Do not expose them (or other
  // maintenance routes) on the setup network, even during mode changes.
  if(setupClient(*client)){
    if(!wifiPortalActive() || !(method == F("GET") || (method == F("POST") && url == F("/wifi"))))
      return ESP8266WebServer::CLIENT_MUST_STOP;
  } else if(!WiFi.isConnected() || !uint32_t(client->localIP()) || client->localIP() != WiFi.localIP()){
    return ESP8266WebServer::CLIENT_MUST_STOP;
  }
  size_t headerLength = 0;
  webEarlyAction action = webEarlyCheck(method.c_str(), url, client->peekBuffer(), client->peekAvailable(),
                                        (uint32_t)client->remoteIP(), headerLength);
  if(action == webEarlyContinue) return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
  String reply;
  if(action == webEarlyRefuse){
    reply = F("HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: ");
    reply += authChallenge();
    reply += F("\r\nContent-Type: text/html\r\nContent-Length: 14\r\nConnection: close\r\n\r\nIoTaWatt-Login");
  }
  else {
    reply = F("HTTP/1.1 413 Payload Too Large\r\nContent-Type: text/plain\r\nContent-Length: 24\r\nConnection: close\r\n\r\nRequest body too large\r\n");
  }
  client->peekConsume(headerLength);                    // the headers are read; the body never will be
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

static const struct { char ext[5]; char type[23]; } contentTypes[] PROGMEM = {
  {".htm", "text/html"}, {".css", "text/css"}, {".js", "application/javascript"},
  {".png", "image/png"}, {".gif", "image/gif"}, {".jpg", "image/jpeg"}, {".ico", "image/x-icon"},
  {".xml", "text/xml"}, {".pdf", "application/pdf"}, {".zip", "application/zip"}
};

static String contentType(const String& path, const String& fallback){
  for(auto& t : contentTypes){
    if(path.endsWith(String(FPSTR(t.ext)))) return String(FPSTR(t.type));
  }
  return fallback;
}

static bool protectedSettings(const String& lower){
  return lower.startsWith(F("/iotawatt/auth.")) || lower.startsWith(F("/iotawatt/config.")) ||
         lower == F(IOTA_UPDATE_KEY_PATH);
}

bool loadFromSdCard(String path){
  trace(T_WEB,13);
  if( ! path.startsWith("/")) path = '/' + path;
  String dataType = FPSTR(txtPlain_P);
  if(path.endsWith("/")) path += F("index.htm");
  if(path.equals(F("/edit")) || path.equals(F("/graph")) || path.equals(F("/graph2"))){
    path += F(".htm");
  }
  
  if(path.endsWith(F(".src"))) path = path.substring(0, path.lastIndexOf("."));
  else dataType = contentType(path, dataType);
  if( ! sdPathSafe(path.c_str())){                  // S20: what the checks below see is what SdFat opens
    returnFail(F("BAD PATH"), 400);
    return true;
  }

  if(!hasSD){
#ifdef IOTAWATT_EMBED_WEBUI
    return webuiServe(path.c_str(), dataType.c_str());
#else
    return false;
#endif
  }
  if(path.startsWith(F("/esp_spiffs/"))){
    if( ! authenticate(sdLevel(path))) return true; // S25: settings (the burden file): control plane, admin
    return loadFromSpiffs(path.substring(11), dataType);
  }

  String lowerPath = path;              // S3: the SD card (FAT) ignores case, so must these checks
  lowerPath.toLowerCase();
  if(protectedSettings(lowerPath)){
    returnFail(F("Protected"), 403);
    return true;                          // B107: answered (false made the caller add a 404)
  }

  if(lowerPath == F(IOTA_CONFIG_PATH)){
    if(!authenticate(authAdmin)) return true;
    ConfigFile config;
    bool repair = !validConfig && !getNewConfig;
    if(!config.open(configSource())){
      if(!repair || configSource() != Legacy || SD.exists(F(IOTA_CONFIG_PATH))){
        returnFail(F("Config unavailable"), 503);
        return true;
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
      return true;
    }
    if(server.arg(F("download")) == "true") dataType = F("application/octet-stream");
    server.sendHeader(F("X-configSHA256"), base64encode(config.hash, 32));
    server.setContentLength(config.size());
    server.send(200, dataType.c_str(), "");
    uint8_t buf[512];
    for(size_t left=config.size(); left; ){
      size_t n = MIN(left, sizeof buf);
      if(!config.read(buf,n)){ server.client().stop(); break; }
      server.sendContent((const char*)buf,n);
      left -= n;
    }
    return true;
  }

  File dataFile = SD.open(path.c_str());
  if(dataFile.isDirectory()){
    path += F("/index.htm");
    dataType = F("text/html");
    dataFile = SD.open(path.c_str());
  }

  if( ! authenticate(sdLevel(path))) return true;  // S37: the same rule as the router's (a folder: its index.htm)

#ifdef IOTAWATT_EMBED_WEBUI
  const char* movedTo = webuiRedirect(path.c_str(), (bool)dataFile && ! dataFile.isDirectory());
  if(movedTo){
    server.sendHeader(F("Location"), movedTo);
    server.send(302, F("text/plain"), "");   // 302: not cached, so the SD override still works later
    return true;
  }
  {
          // The embedded copy is gzipped. A client that doesn't accept gzip (curl without --compressed,
          // scripts) gets the SD copy if there is one (B75); ?download=true is a download either way.
    bool sdCopy = (bool)dataFile && ! dataFile.isDirectory();
    bool gzipOK = server.header(F("Accept-Encoding")).indexOf(F("gzip")) >= 0;
    if(webuiUseEmbedded(path.c_str(), sdCopy, Boot::ledger.tier != Boot::Normal || server.arg(F("ui")) == "embedded") &&
       (gzipOK || !sdCopy || Boot::ledger.tier != Boot::Normal)){
      bool download = server.arg(F("download")) == "true";
      webuiServe(path.c_str(), download ? "application/octet-stream" : dataType.c_str());
      return true;
    }
  }
#endif

  if (server.hasArg(F("download"))){
    if(server.arg(F("download")) == "true") dataType = F("application/octet-stream");  
    else if(server.arg(F("download")) == "yes"){
      handleQuery();
      return true;
    }
  } 

  if (!dataFile){
    return false;
  }

  if(server.hasArg(F("textpos"))){
    sendMsgFile(dataFile, server.arg(F("textpos")).toInt());
  }

  else {
    size_t sent = server.streamFile(dataFile, dataType);
    if ( sent != dataFile.size()) {
      Serial.printf_P(PSTR("Server: sent less data than expected. file %s, sent %d, expected %d\r\n"), dataFile.name(), sent, dataFile.size());
    }
  }
  dataFile.close();
  return true;
}

bool loadFromSpiffs(String path, String dataType){
  if( ! spiffsFileExists(path.c_str())){
    server.send(404, txtPlain_P, "Not Found");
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
#if defined(CORE_3_0) || defined(IOTAWATT_HOST_TEST)
  return SD.rename(part, path);
#else
  return SDFS.rename(part, path);
#endif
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

static void finishConfigUpload(Settings::Slots& slots){
  ConfigFile parsed;
  if(slots.length() && (!slots.finish() || !parsed.open(slots.staging(),slots.length()))){
    uploadFailed = true;
    return;
  }
  if(!slots.length() || !parsed.parse()){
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

void handleFileUpload(){
  trace(T_WEB, 11);
  static File uploadFile;
  static std::unique_ptr<Settings::Slots> pendingConfig;
  static String partPath;
  HTTPUpload& upload = server.upload();
  trace(T_WEB, 11, upload.status);
  if(upload.status == UPLOAD_FILE_START){
    if(pendingConfig) pendingConfig->abandon();
    pendingConfig.reset();
    uploadFile.close();
    uploadStarted = true;                 // uploadFailed stays: a failed earlier file of this POST counts
    uploadAccepted = false;
  }
  if(upload.filename.startsWith(F("/esp_spiffs/"))){
    handleSpiffsUpload();
    return;
  }
  
  if(upload.status == UPLOAD_FILE_START){
    if(server.uri() != "/edit") return;
    if( ! authenticate(authAdmin)){                   // S37: refused: answer now and stop reading. The
      { auto&& refused = server.client(); webCloseRefused(refused); }               // request hook already refuses an upload without
      return;                                         // a login on core 3; this is the fallback
    }
    if( ! requestConfirmed()) return;                 // S28: an upload changes the SD card
    upload.filename.toLowerCase();
    if(!upload.filename.startsWith("/")){
      upload.filename = "/" + upload.filename;
    }
    if( ! sdPathSafe(upload.filename.c_str())){      // S20
      returnFail(F("BAD PATH"), 400);
      return;
    }
    if(upload.filename.startsWith(F(IOTA_CONFIG_PATH)) ||
       upload.filename.startsWith(F(IOTA_CONFIG_NEW_PATH ".")) ||
       upload.filename.startsWith(F(IOTA_SYSTEM_DIR))){
      returnFail(F("Protected"), 403);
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
    if(!sdRemove(partPath)) return returnFail(F("Unsafe SD delete"), 409);
    if( ! (uploadFile = SD.open(partPath.c_str(), FILE_WRITE))){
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
    } else if(uploadFile) {
      if(uploadFile.write(upload.buf, upload.currentSize) != upload.currentSize) uploadFailed = true;
    }
  }

  else if(upload.status == UPLOAD_FILE_END && pendingConfig){
    if(!uploadFailed) finishConfigUpload(*pendingConfig);
    pendingConfig->abandon();
    pendingConfig.reset();
  }
  else if(upload.status == UPLOAD_FILE_END){
    if(uploadFile){
      uploadFile.close();
      if(uploadFailed){
        sdRemove(partPath.c_str());
        return;
      }
      if(SD.exists(upload.filename.c_str())){
        File old = SD.open(upload.filename.c_str());
        bool directory = old && old.isDirectory();
        if(old) old.close();
        if(directory){                    // a directory of that name: refuse, keep everything as it was
          sdRemove(partPath.c_str());
          uploadFailed = true;
          return;
        }
        if(!sdRemove(upload.filename)){
          uploadAccepted = false;
          return returnFail(F("Unsafe SD delete"), 409);
        }
      }
      if( ! uploadPutInPlace(partPath.c_str(), upload.filename.c_str())){
        sdRemove(partPath.c_str());
        uploadFailed = true;
        return;
      }
    }
  } else if(upload.status == UPLOAD_FILE_ABORTED){
    if(pendingConfig) pendingConfig->abandon();
    pendingConfig.reset();
    if(uploadFile){
      uploadFile.close();
      sdRemove(partPath.c_str());
    }
    uploadAccepted = uploadFailed = uploadStarted = false;      // the core calls no final handler after this
    log("WebServer: Upload aborted: %s", upload.filename.c_str());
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
    uploadAccepted = true;                // B106: handleUploadDone() answers
    upload.filename.toLowerCase();
    spiffsWrite(upload.filename.substring(11).c_str(), "", 0);        // Create a null file

  } else if(upload.status == UPLOAD_FILE_WRITE){
      spiffsWrite(upload.filename.substring(11).c_str(), upload.buf, upload.currentSize, true);   // append to the file (true)
  }
}

bool deleteRecursive(String path){
  File file = SD.open(path.c_str());
  if(!file.isDirectory()){
    file.close();
    return sdRemove(path);
  }
  file.rewindDirectory();
  while(File entry = file.openNextFile()){
    String child = path + "/" + entry.name();
    bool directory = entry.isDirectory();
    entry.close();
    if(!(directory ? deleteRecursive(child) : sdRemove(child))) return false;
    yield();
  }
  file.close();
  return SD.rmdir(path.c_str());
}

void handleDelete(){
  trace(T_WEB,9); 
  if(server.args() == 0) return returnFail(F("BAD ARGS"));
  String path = server.arg(0);
  if( ! sdPathSafe(path.c_str())) return returnFail(F("BAD PATH"), 400);     // S20
  if(path.startsWith(F("/esp_spiffs"))){
    if( ! spiffsRemove(path.substring(11).c_str())) return returnFail(F("BAD PATH"), 400);   // as for the SD card
    returnOK();
    return;
  } 
    if(path == "/" || !SD.exists((char *)path.c_str())) {
    returnFail(F("BAD PATH"), 400);
    return;
  }

  String lowerPath = path;              // the SD card (FAT) ignores case, so must this check
  lowerPath.toLowerCase();
  if(lowerPath.startsWith(F(IOTA_CONFIG_PATH)) ||
     lowerPath == (F(IOTA_CURRENT_LOG_PATH)) ||
     lowerPath == (F(IOTA_HISTORY_LOG_PATH)) ||
     protectedSettings(lowerPath) ||
     lowerPath == F("/iotawatt") || lowerPath == F(IOTA_SYSTEM_DIR))   // the directory holding all of them
  {
    returnFail(F("Restricted File"), 403);
    return;
  }
  if(!deleteRecursive(path)) return returnFail(F("Unsafe SD delete"), 409);
  returnOK();
}

void handleCreate(){
  trace(T_WEB,10); 
  if(server.args() == 0) return returnFail(F("BAD ARGS"));
  String path = server.arg(0);
  if( ! sdPathSafe(path.c_str())) return returnFail(F("BAD PATH"), 400);     // S20

  if(path.startsWith(F("/esp_spiffs"))){
    if(spiffsFileExists(path.substring(11).c_str())) return returnFail(F("BAD PATH"));
    spiffsWrite(path.substring(11).c_str(),"");
    returnOK();
    return;
  } 

  String lower = path;
  lower.toLowerCase();
  if(protectedSettings(lower) || lower == F(IOTA_CONFIG_PATH) || lower == F(IOTA_CONFIG_NEW_PATH))
    return returnFail(F("Protected"), 403);
  if(path == "/" || SD.exists((char *)path.c_str())) {
    returnFail(F("BAD PATH"), 400);
    return;
  }

  if(path.indexOf('.') > 0){
    File file = SD.open((char *)path.c_str(), FILE_WRITE);
    if(file){
      file.write((const char *)0);
      file.close();
    }
  } else {
    SD.mkdir((char *)path.c_str());
  }
  returnOK();
}

void printDirectory() {
  trace(T_WEB,7); 
  if(!server.hasArg("dir")) return returnFail(F("BAD ARGS"));
  String response;
  String path = server.arg("dir");
  if( ! sdPathSafe(path.c_str())) return returnFail(F("BAD PATH"), 400);     // S20
  if(path.startsWith("/esp_spiffs")){
    response = spiffsDirectory(path.substring(11));
  }
  else {
    if(path != "/" && !SD.exists((char *)path.c_str())) return returnFail(F("BAD PATH"));
    Dir dir = SDFS.openDir(path);
    JsonDocument jsonDoc;
    JsonArray array = jsonDoc.to<JsonArray>();
    if(path == "/"){
      JsonObject object = array.add<JsonObject>();
      object["type"] = "dir";
      object["name"] = "esp_spiffs";
    }
    dir.rewind();
    while(dir.next()){
      if(dir.isDirectory() && !dir.fileName().equalsIgnoreCase(F("system volume information"))){
        JsonObject object = array.add<JsonObject>();
        object["type"] = "dir";
        object["name"] = String(dir.fileName());
      }
    }
    dir.rewind();
    while(dir.next()){
      if(dir.isFile()){
        JsonObject object = array.add<JsonObject>();
        object["type"] = "file";
        object["name"] = String(dir.fileName());
      }
    }
    serializeJson(array, response);
  }  
  server.send(200, appJson_P, response);
}

/************************************************************************************************
 * 
 * Following handlers added to WebServer for IotaWatt specific requests
 * 
 **********************************************************************************************/
void handlePasswords(){
  trace(T_WEB,21);
  int len = server.arg("plain").length();
  if(len > 1024){                           // B140: a password request is a few hundred bytes at most (three
    server.send(400, txtPlain_P, F("Request too large."));   // long passphrases); larger only costs heap
    return;
  }
  char* buff = new char[(len + 2) * 3 / 4];
  len = base64_decode_chars(server.arg("plain").c_str(), len, buff);
  buff[len] = 0;
  String body = buff;
  delete[] buff;
  JsonDocument Json;
  DeserializationError parseError = deserializeJson(Json, body);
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
    if( adminH1 && ! testH1.equals(bin2hex(adminH1,16))){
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
  if( ! request[F("newadmin")].isNull()){
    uint8_t* oldAdmin = adminH1;
    uint8_t* oldUser = userH1;
    bool oldLocal = localAccess;
    adminH1 = userH1 = nullptr;
    const char* newAdmin = request[F("newadmin")].as<const char*>();
    if(*newAdmin){
      String newAdminH1 = calcH1("admin", deviceName, newAdmin);
      adminH1 = new uint8_t[16];
      hex2bin(adminH1, newAdminH1.c_str(), 16);
    } 
    if(adminH1 && !request[F("newuser")].isNull()){
      const char* newUser = request[F("newuser")].as<const char*>();
      if(*newUser){
        String newUserH1 = calcH1("user", deviceName, newUser);
        userH1 = new uint8_t[16];
        hex2bin(userH1, newUserH1.c_str(), 16);
      } 
    }
    if( ! request[F("localAccess")].isNull()){
      localAccess = jBool(request[F("localAccess")]);
    }
    if(authSavePwds()){
      delete[] oldAdmin;
      delete[] oldUser;
      server.send(200, txtPlain_P, F("Passwords reset."));
      log("New passwords saved.");
    } else {
      delete[] adminH1;
      delete[] userH1;
      adminH1 = oldAdmin;
      userH1 = oldUser;
      localAccess = oldLocal;
      server.send(400, txtPlain_P, F("Error saving passwords."));
      log("Password save failed.");
    } 
  } else {
    server.send(200, txtPlain_P, "");
  } 
  return;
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

static void bootStats(JsonObject stats, const Boot::Ledger& boot){
  stats[F("uptime_ms")] = boot.uptime();
  stats[F("min_heap")] = boot.minHeap;
  stats[F("min_block")] = boot.minBlock;
  stats[F("reset_reason")] = boot.reason;
  stats[F("restart_tag")] = uint8_t(boot.lastTag);
  stats[F("prior_trace")] = boot.priorTrace;
}

void handleStatus(){
  trace(T_WEB,0);
  uint32_t heapEntry = ESP.getFreeHeap();
  String response = "";
  {
    JsonDocument jsonDoc;
    JsonObject root = jsonDoc.to<JsonObject>();

    if(server.hasArg(F("device"))){
      JsonObject device = root[F("device")].to<JsonObject>();
      device[F("name")] = deviceName;
      device[F("timediff")] = localTimeDiff;
      device[F("allowdst")] = timezoneRule?true:false;
      device[F("update")] = updateClass;
    }
    
    if(!hasSD || server.hasArg(F("stats"))){
      trace(T_WEB,14);
      JsonObject stats = root[F("stats")].to<JsonObject>();
      trace(T_WEB,14);
      stats[F("cyclerate")] = samplesPerCycle;
      trace(T_WEB,14);
      stats[F("chanrate")] = cycleSampleRate;
      trace(T_WEB,14);
      stats[F("starttime")] = programStartTime;
      trace(T_WEB,14);
      stats[F("currenttime")] = timeValid ? UTCtime() : 0;
      trace(T_WEB,14);
      stats[F("runseconds")] = monotonicMillis() / 1000;
      stats[F("wifi_restarts")] = wifiRestarts;
      trace(T_WEB,14);
      stats[F("stack")] = ESP.getFreeHeap();
      trace(T_WEB,14);
      stats[F("version")] = IOTAWATT_VERSION;
      stats[F("product")] = IOTAWATT_PRODUCT;
      trace(T_WEB,14);
      stats[F("frequency")] = frequency;
      trace(T_WEB,14);
      stats[F("lowbat")] = RTClowBat;
      stats[F("rtc_ok")] = RTCrunning;
      stats[F("rtc_lowbat")] = RTClowBat;
      const auto& clock = timeStatus();
      stats[F("time_source")] = timeSourceName(clock.source);
      stats[F("time_conflict")] = clock.conflict;
      stats[F("log_ahead")] = clock.ahead;
      if(monotonicMillis() < clock.step.expires){
        JsonObject step = stats[F("time_step")].to<JsonObject>();
        step[F("when")] = clock.step.when;
        step[F("delta")] = clock.step.delta;
        step[F("source")] = timeSourceName(clock.step.source);
      } else stats[F("time_step")] = nullptr;
      stats[F("time_valid")] = timeValid;
      stats[F("ntp_synced")] = ntpSynced;
      stats[F("sd_ok")] = hasSD;
      stats[F("log_failed")] = logFailed;
      stats[F("log_pending")] = Boot::progress.logPending;
      if(Boot::progress.haveRecord) stats[F("log_age_s")] = (monotonicMillis() - Boot::progress.written) / 1000;
      else stats[F("log_age_s")] = nullptr;
      stats[F("safe_mode")] = Boot::ledger.tier != Boot::Normal;
      stats[F("tier")] = uint8_t(Boot::ledger.tier);
      stats[F("crash_streak")] = Boot::ledger.streak;
      bootStats(stats, Boot::ledger);
      if(Boot::previous.magic) bootStats(stats[F("previous_boot")].to<JsonObject>(), Boot::previous);
    }
    
    if(server.hasArg(F("inputs"))){
      trace(T_WEB,15);
      JsonArray channelArray = root["inputs"].to<JsonArray>();
      for(int i=0; i<maxInputs; i++){
        if(inputChannel[i]->isActive()){
          JsonObject channelObject = channelArray.add<JsonObject>();
          channelObject[F("channel")] = inputChannel[i]->_channel;
          if(inputChannel[i]->_type == channelTypeVoltage){
            channelObject[F("Vrms")] = statRecord.accum1[i];
            channelObject[F("Hz")] = statRecord.accum2[i];
            channelObject["phase"] = inputChannel[i]->getPhase(inputChannel[i]->dataBucket.volts);
          }
          else if(inputChannel[i]->_type == channelTypePower){
            if(statRecord.accum1[i] > -2 && statRecord.accum1[i] < 2) statRecord.accum1[i] = 0;
            if(isfinite(statRecord.accum1[i])) channelObject[F("Watts")] = String(statRecord.accum1[i],0);
            else channelObject[F("Watts")] = nullptr;
            double pf = statRecord.accum2[i];
            if(pf != 0){
              pf = statRecord.accum1[i] / pf;
            }
            channelObject["Pf"] = pf;
            if(inputChannel[i]->_reversed){
              channelObject[F("reversed")] = true;
            }
            double volts = inputChannel[inputChannel[i]->_vchannel]->dataBucket.volts;
            double amps = (volts < 50) ? 0 : inputChannel[i]->dataBucket.VA / volts;
            channelObject["phase"] = inputChannel[i]->getPhase(amps);
            channelObject["lastphase"] = inputChannel[i]->_lastPhase;
          }
        }
      }
    }

    if(server.hasArg(F("outputs"))){
      trace(T_WEB,16);
      JsonArray outputArray = root["outputs"].to<JsonArray>();
      Script* script = outputs->first();
      statRecord.UNIXtime = UTCtime();
      statRecord.logHours = 1;
      while(script){
        trace(T_WEB,16,1);
        JsonObject channelObject = outputArray.add<JsonObject>();
        channelObject[F("name")] = script->name();
        channelObject[F("units")] = script->getUnits();
        if(Boot::ledger.tier == Boot::Restricted) channelObject[F("value")] = nullptr;
        else channelObject[F("value")] = script->run(nullptr, &statRecord);
        script = script->next();
      }
      trace(T_WEB,16,2);
    }

    if(server.hasArg(F("uploaders"))){
      char **uploader_names = get_uploader_list();
      int i = -1;
      JsonArray uploaders = root[F("uploaders")].to<JsonArray>();
      while(uploader_names[++i]){
        Uploader *uploader = get_uploader_instance(uploader_names[i]);
        if (uploader){
          JsonObject status = uploaders.add<JsonObject>();
          uploader->getStatusJson(status);
        }
      }

      trace(T_WEB,17,4);
      if(PVoutput){
        JsonObject status = uploaders.add<JsonObject>();
        PVoutput->getStatusJson(status);
      }
    }

    if(server.hasArg(F("datalogs"))){
      trace(T_WEB,18,1);
      JsonArray datalogs = root[F("datalogs")].to<JsonArray>();

      JsonObject currlog = datalogs.add<JsonObject>();
      currlog[F("id")] = "Current";
      currlog[F("firstkey")] = Current_log.firstKey();
      currlog[F("lastkey")] = Current_log.lastKey();
      currlog[F("size")] = Current_log.fileSize();
      currlog[F("interval")] = Current_log.interval();
      //currlog["wrap"] = Current_log._wrap ? true : false;

      trace(T_WEB,18,2);  
      JsonObject histlog = datalogs.add<JsonObject>();
      histlog[F("id")] = "History";
      histlog[F("firstkey")] = History_log.firstKey();
      histlog[F("lastkey")] = History_log.lastKey();
      histlog[F("size")] = History_log.fileSize();
      histlog[F("interval")] = History_log.interval();

      trace(T_WEB,18,3);  
      Script *script = integrations->first();
      while(script){
        integrator *intgr = (integrator *)script->getParm();
        IotaLog *log = intgr ? intgr->get_log() : nullptr;
        if( ! log){                           // integration log not open (yet)
          script = script->next();
          continue;
        }
        JsonObject intlog = datalogs.add<JsonObject>();
        intlog[F("id")] = script->name();
        intlog[F("firstkey")] = log->firstKey();
        intlog[F("lastkey")] = log->lastKey();
        intlog[F("size")] = log->fileSize();
        intlog[F("interval")] = log->interval();
        script = script->next();
      }

      trace(T_WEB,18,4);
    }

    if(hasSD && server.hasArg(F("wifi"))){
      trace(T_WEB,19,1);
      JsonObject wifi = root[F("wifi")].to<JsonObject>();
      wifi[F("connecttime")] = timeValid ? wifiConnectTime : 0;
      if(wifiConnectTime){
        wifi[F("SSID")] = WiFi.SSID();
        String ip = WiFi.localIP().toString();
        wifi[F("IP")] = ip;
        const IPAddress ap = wifiPortalActive() ? IPAddress(setupIP) : wifiSetupAddress(WiFi.localIP(), WiFi.subnetMask());
        if(uint32_t(ap)) wifi[F("setupIP")] = ap.toString();
        wifi[F("channel")] = WiFi.channel();
        wifi[F("RSSI")] = WiFi.RSSI();
        wifi[F("mac")] = WiFi.macAddress();
      }
    }

    if(server.hasArg(F("passwords"))){
      trace(T_WEB,19,2);
      JsonObject passwords = root[F("passwords")].to<JsonObject>();
      passwords[F("admin")] = adminH1 != nullptr;
      passwords[F("user")] = userH1 != nullptr;
      passwords[F("localAccess")] = localAccess;
    }
    serializeJson(root, response);
  }
  server.send(200, appJson_P, response);
}

void handleVcal(){
  trace(T_WEB,1); 
  if( ! (server.hasArg(F("channel")) && server.hasArg("cal"))){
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
  float Vrms = sampleVoltage(channel, server.arg("cal").toFloat());
  root["vrms"] = Vrms;
  String response = "";
  serializeJson(root, response);
  server.send(200, txtJson_P, response);  
}

void handleCommand(){
  if(server.arg(F("rotatelogs")) == F("yes")){
    if(!adminH1 || !auth(authAdmin)) return returnFail(F("Admin login required"), 403);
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
    if(!adminH1 || !auth(authAdmin)) return returnFail(F("Admin login required"), 403);
    Boot::retry();
    return returnOK();
  }
  if(server.hasArg(F("restart"))) {
    trace(T_WEB,3); 
    server.send(200, "text/plain", "ok");
    log("Restart command received.");
    delay(500);
    Boot::restart(Boot::Admin);
  }
  if(server.hasArg(F("vtphase"))){
    trace(T_WEB,4); 
    uint16_t chan = server.arg("vtphase").toInt();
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
    sprintf_P(response, PSTR("Phase Shift chan %d ref %d, %.2f"), chan, refChan, samplePhase(refChan, chan, shift));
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
      sprintf_P(response, PSTR("Sample Channel %d, return code %d"), chan, rtc);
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
    trace(T_WEB,21); 
    String arg = server.arg(F("deletelog"));
    log("deletelog=%s command received.", arg.c_str());
    bool current = arg == F("current") || arg == F("both");
    bool history = arg == F("history") || arg == F("both");
    if(!current && !history) return returnFail(F("Specify current, history, or both."), 400);
    if(current && history){
      current = SD.exists(IOTA_CURRENT_LOG_PATH);
      history = SD.exists(IOTA_HISTORY_LOG_PATH);
    }
    // Preflight both *before* retiring either writer, then check again at unlink.
    if((current && !sdCanRemove(IOTA_CURRENT_LOG_PATH, &Current_log)) ||
       (history && !sdCanRemove(IOTA_HISTORY_LOG_PATH, &History_log)))
      return returnFail(F("Unsafe SD delete"), 409);
    bool ok = (!current || Current_log.closeForRotation()) && (!history || History_log.closeForRotation()) &&
              (!current || sdRemove(IOTA_CURRENT_LOG_PATH)) && (!history || sdRemove(IOTA_HISTORY_LOG_PATH));
    if(ok) server.send(200, txtPlain_P, F("ok"));
    else returnFail(F("SD delete failed"), 409);
    delay(1000);
    return Boot::restart(Boot::Admin);
  }
  server.send(400, txtPlain_P, F("Unrecognized request"));
}

void handleGetFeedList(){ 
  trace(T_WEB,18);
  String response;
  {
    JsonDocument jsonDoc;
    JsonArray array = jsonDoc.to<JsonArray>();
    for(int i=0; i<maxInputs; i++){
      if(inputChannel[i]->isActive()){
        if(inputChannel[i]->_type == channelTypeVoltage){
          JsonObject voltage = array.add<JsonObject>();
          voltage["id"] = String("IV") + String(inputChannel[i]->_name);
          voltage["tag"] = F("Voltage");
          voltage["name"] = inputChannel[i]->_name;
        } 
        else
          if(inputChannel[i]->_type == channelTypePower){
          JsonObject power = array.add<JsonObject>();
          power["id"] = String("IP") + String(inputChannel[i]->_name);
          power["tag"] = F("Power");
          power["name"] = inputChannel[i]->_name;
          JsonObject energy = array.add<JsonObject>();
          energy["id"] = String("IE") + String(inputChannel[i]->_name);
          energy["tag"] = F("Energy");
          energy["name"] = inputChannel[i]->_name;
        }
      }
    }
    trace(T_WEB,18);
    if(outputs){
      Script* script = outputs->first();
      int outndx = 100;
      while(script){
        if(String(script->name()).indexOf(' ') == -1){
          String units = script->getUnits();
          if(units.equalsIgnoreCase("volts")){
            JsonObject voltage = array.add<JsonObject>();
            voltage["id"] = String("OV") + String(script->name());
            voltage["tag"] = F("Voltage");
            voltage["name"] = script->name();
          } 
          else if(units.equalsIgnoreCase("watts")) {
            JsonObject power = array.add<JsonObject>();
            power["id"] = String("OP") + String(script->name());
            power["tag"] = F("Power");
            power["name"] = script->name();
            JsonObject energy = array.add<JsonObject>();
            energy["id"] = String("OE") + String(script->name());
            energy["tag"] = F("Energy");
            energy["name"] = script->name();
          }
          else {
            JsonObject other = array.add<JsonObject>();
            other["id"] = String("OO") + String(script->name());
            other["tag"] = F("Outputs");
            other["name"] = script->name();
          }
        }
        script = script->next();
      }
    }
    serializeJson(array, response);
  }
  server.send(200, appJson_P,response);
}

void handleGetFeedData(){
  serverAvailable = false;
  getFeedData();
  return;
}

// Had to roll our own streamFile function so we can set the actual partial
// file length rather than the total file length.  Safari won't work otherwise.
// No big deal.  BTW/ This instance of Client.send is depricated in the newer
// ESP8266WiFiClient, so probably change at some point. (Remove buffer size parameter).

void sendMsgFile(File &dataFile, int32_t relPos){
    trace(T_WEB,20);
    int32_t absPos = relPos;
    if(relPos < 0) absPos = dataFile.size() + relPos;
    dataFile.seek(absPos);
    while(dataFile.available()){
      if(dataFile.read() == '\n') break;
    }
    absPos = dataFile.position();
    server.setContentLength(dataFile.size() - absPos);
    server.send(200, txtPlain_P, "");
    WiFiClient _client = server.client();
#ifdef CORE_3_0
    dataFile.sendAll(_client);                // core 3: WiFiClient::write(Stream&) is deprecated
#else
    _client.write(dataFile);
#endif
}


void handleQuery(){
  // Also reached through the legacy ?download=yes alias.
  if(!hasSD || !validConfig) return unavailable();
  // Series discovery uses configuration only, even during log recovery.
  if(!server.arg(F("show")).equalsIgnoreCase("series") &&
     (logFailed || Boot::ledger.tier == Boot::Restricted || !timeValid || !Current_log.isOpen())) return unavailable();
  trace(T_WEB,50);
  CSVquery* query = new CSVquery();
  if( ! query->setup()){
    trace(T_WEB,51);
    if(query->unavailable()){
      delete query;
      return unavailable();
    }
    String response("{\"error\":\"invalid query. ");
    response += query->failReason() + "\"}";
    server.send(400, txtPlain_P, response);
  } else {
    trace(T_WEB,52);
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    if(server.hasArg(F("download"))){
      trace(T_WEB,53);
      server.send(200,"application/octet-stream","");
    }
    else if(query->isJson()){
      trace(T_WEB,54);
      server.send(200, appJson_P, "");
    }
    else {
      trace(T_WEB,55);
      server.send(200, txtPlain_P, "");
    }
      
    uint8_t* buf = new uint8_t[1440];
    int read = 0;
    size_t size = 0;
    trace(T_WEB,56);
    bool clientGone = false;
    while((read = query->readResult(buf, 1440))){
      trace(T_WEB,57);
      server.sendContent((char*)buf, read);
      size += read;
      trace(T_WEB,58);
      clientGone = ! server.client().connected();     // B127: nobody is listening; don't read the log for it
      if(clientGone){
        log("query: client disconnected, transfer stopped after %u bytes.", (unsigned)size);
        break;
      }
      yield();
    }
    trace(T_WEB,56);
    if(!clientGone && (query->timedOut() || query->unavailable())){
      log("query: %s, transfer aborted.", query->timedOut() ? "time limit reached" : "log read failed");
      server.client().stop();                 // no final chunk: the client sees an error, not partial data
    }
    delete[] buf;
  }
  delete query;
  trace(T_WEB,59);
}

        // Tools → Wi-Fi: switch a working IoTaWatt to another network, back to the old one if it doesn't
        // connect (wifiSwitch.h). Only acknowledge an accepted trial.

void handleWifiChange(){
  const bool setup = setupClient(server.client());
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
 * Local firmware update: POST /update/upload (multipart, admin) with a release file (scripts/
 * make_release.py). Stored as download/upload.tmp, renamed to download/<version>.bin from its header,
 * then checked with unpackLocalUpdate() (the release key built into this firmware, or the update-key
 * HMAC when allowed) and installed. POST /update/key sets the update key (key = 64 hex digits; empty
 * removes it).
 *
 * Both change the firmware or what it accepts, so beyond the admin check they require (S11, S13):
 *  - an admin password: without one, any page a browser on the network opens could post here;
 *  - a real Digest login: "local access without a password" (localAccess) doesn't count here;
 *  - the header X-IotaWatt-Update. Another web site can't send it: a cross-site request with a custom
 *    header needs a CORS preflight, which this server never grants. The update page sends it.
 * A release older than the running firmware is refused unless the request says ?older=yes.
 ****************************************************************************************************/

enum localUpdateRefusal { localUpdateOK = 0, localUpdateNoAdminPassword, localUpdateNotLoggedIn, localUpdateNoHeader };

        // S37: the login is the request's own decision (made once, before any work): with an admin
        // password set, auth(authAdmin) means a real admin Digest login, since "Unrestricted LAN access"
        // never reaches the admin level. It can be asked any number of times.

static localUpdateRefusal localUpdateCheck(){
  if( ! adminH1) return localUpdateNoAdminPassword;
  if( ! auth(authAdmin)) return localUpdateNotLoggedIn;
  if( ! server.hasHeader(F("X-IotaWatt-Update"))) return localUpdateNoHeader;
  return localUpdateOK;
}

        // Answer a refusal. Returns true if it was one.

static bool localUpdateAnswer(localUpdateRefusal refusal){
  switch(refusal){
    case localUpdateOK: return false;
    case localUpdateNoAdminPassword:
      server.send(403, txtPlain_P, F("Set an admin password before using local updates."));
      break;
    case localUpdateNotLoggedIn:
      requestAuth();
      break;
    case localUpdateNoHeader:
      server.send(403, txtPlain_P, F("Use the Firmware Update page."));
      break;
  }
  return true;
}

static bool uploadUnsafe = false;
static bool uploadAuthorized = false;             // this request's upload passed localUpdateCheck()
static String uploadRequest;                      // that request's Authorization: identifies it in the done handler
static bool uploadReceived = false;               // and its file part was stored completely
static uint32_t uploadSize = 0;
static const char* uploadError = nullptr;         // why the file part wasn't stored (S16)
static uint32_t uploadStartMs = 0;                // when the file part started arriving (B143)
#define UPLOAD_MAX_BYTES 2000000                  // a release: 1 MB firmware + the web UI, with room to spare

        // Room on the SD card for an upload: the file and its unpacked copy (S16). Unknown: go ahead.
static bool sdHasRoom(uint64_t bytes){
  fs::FSInfo64 info;
  if( ! SDFS.info64(info)) return true;
  return info.totalBytes - info.usedBytes >= bytes;
}

void handleUpdateUpload(){
  static File uploadFile;
  HTTPUpload& upload = server.upload();
  if(upload.status == UPLOAD_FILE_START){
    uploadReceived = uploadUnsafe = false;
    uploadSize = 0;
    uploadError = nullptr;
    uploadRequest = server.header(F("Authorization"));
    uploadAuthorized = ! localUpdateAnswer(localUpdateCheck());
    if( ! uploadAuthorized){                        // S37: refused: answered now, and the connection
      { auto&& refused = server.client(); webCloseRefused(refused); }             // closed so the body isn't read (the library then
      return;                                       // reports the upload aborted; no done handler)
    }
    SD.mkdir("download");
    if(!sdRemove("download/upload.tmp")){
      uploadUnsafe = true;
      uploadAuthorized = false;
      return; // the done handler answers the authorized request once
    }
    if( ! sdHasRoom(2 * (uint64_t)UPLOAD_MAX_BYTES)){
      uploadError = "the SD card is too full (an update needs 4 MB free)";
      return;
    }
    uploadFile = SD.open("download/upload.tmp", FILE_WRITE);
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
          // the device mid-receive (268 s once). Only an authorized upload: a login that was refused
          // keeps the old behaviour, where the WDT ends a stalled unauthorized POST.
    dataLogWDTFeed();
          // S16: no larger than a release can be (an upload could otherwise fill the SD card and stop
          // data logging), and every write checked (a full card).
    if( ! uploadFile || uploadError) return;
    uploadSize += upload.currentSize;
    if(uploadSize > UPLOAD_MAX_BYTES) uploadError = "too large for a release";
    else if(uploadFile.write(upload.buf, upload.currentSize) != upload.currentSize) uploadError = "SD card full";
    if(uploadError){
      uploadFile.close();
      sdRemove("download/upload.tmp");
    }
  }
  else if(upload.status == UPLOAD_FILE_END){
    if(uploadFile){
      uploadFile.close();
      uploadReceived = ! uploadError;
      if(uploadReceived) log("Updater: upload received in %u seconds; the data has a gap for that time.",
                             (unsigned)((millis() - uploadStartMs + 500) / 1000));
    }
  }
  else if(upload.status == UPLOAD_FILE_ABORTED){
    if(uploadFile) uploadFile.close();
    sdRemove("download/upload.tmp");
    uploadAuthorized = false;
  }
}

void handleUpdateUploadDone(){
        // The file must be this request's own (S13): an earlier request's upload whose done handler the
        // library skipped has a different Authorization. Never carried over.
  bool thisRequest = uploadRequest.length() && server.header(F("Authorization")) == uploadRequest;
  bool unsafe = thisRequest && uploadUnsafe;
  bool received = thisRequest && uploadAuthorized && uploadReceived;
  uploadAuthorized = uploadReceived = uploadUnsafe = false;
  uploadRequest = "";
  if(localUpdateAnswer(localUpdateCheck())) return;
  if(unsafe) return returnFail(F("Unsafe SD delete"), 409);
  if(uploadError){
    log("Updater: upload not stored: %s.", uploadError);
    server.send(413, txtPlain_P, String(F("Upload not stored: ")) + uploadError + ".");
    uploadError = nullptr;
    return;
  }
  if( ! received){
    server.send(400, txtPlain_P, F("No release file received."));
    return;
  }
  File f = SD.open("download/upload.tmp", FILE_READ);
  char header[17] = {0};
  if( ! f || f.read((uint8_t*)header, 16) != 16 || memcmp(header, "IotaWatt", 8) != 0){
    if(f) f.close();
    sdRemove("download/upload.tmp");
    server.send(400, txtPlain_P, F("Not an IoTaWatt release file."));
    return;
  }
  f.close();
  String version(header + 8);
  if( ! releaseVersionValid(version.c_str())){
    sdRemove("download/upload.tmp");
    server.send(400, txtPlain_P, F("Invalid version in release header."));
    return;
  }
  if(releaseVersionCompare(version.c_str(), IOTAWATT_VERSION) < 0 && ! server.arg(F("older")).equals("yes")){   // B104
    sdRemove("download/upload.tmp");
    log("Updater: uploaded release %s is older than %s, not installed.", version.c_str(), IOTAWATT_VERSION);
    server.send(409, txtPlain_P, F("This release is older than the installed firmware. Allow an older version to install it."));
    return;
  }
  String path = "download/" + version + ".bin";
  if(!sdRemove(path)) return returnFail(F("Unsafe SD delete"), 409);
  if( ! SDFS.rename("download/upload.tmp", path.c_str())){
    sdRemove("download/upload.tmp");
    server.send(500, txtPlain_P, F("Cannot store the release on the SD card."));
    return;
  }
  log("Updater: uploaded release %s", version.c_str());
  if( ! unpackLocalUpdate(version)){
    sdRemove(path.c_str());
    server.send(400, txtPlain_P, F("Release not accepted (signature, update key, or format). See the message log."));
    return;
  }
  if( ! installUpdate(version)){
    server.send(500, txtPlain_P, F("Firmware update failed. See the message log."));
    return;
  }
  sdRemove(path.c_str());                          // installed: the release file isn't needed any more
  log("Updater: firmware %s installed from upload, restarting.", version.c_str());
  server.sendHeader(F("X-IotaWatt-Version"), version);      // B139: the page compares this with what the
  server.send(200, txtPlain_P, F("Firmware installed, restarting."));   // device reports after the restart
  delay(1000);
  Boot::restart(Boot::Update);
}

void handleUpdateKey(){
  if(localUpdateAnswer(localUpdateCheck())) return;
  String key = server.arg(F("key"));
  if(key.length() == 0){
    if(!sdRemove(IOTA_UPDATE_KEY_PATH)) return returnFail(F("Unsafe SD delete"), 409);
    log("Updater: update key removed.");
    server.send(200, txtPlain_P, F("Update key removed."));
    return;
  }
        // 32 random bytes as 64 hex digits (the Firmware Update page generates one). Not a passphrase:
        // a release file made with the key must not allow guessing it offline (S12).
  key.toLowerCase();
  bool hex = key.length() == 64;
  for(unsigned int i = 0; hex && i < key.length(); i++) hex = isxdigit((unsigned char)key[i]);
  if( ! hex){
    server.send(400, txtPlain_P, F("The update key must be 64 hexadecimal digits (32 random bytes). Use Generate."));
    return;
  }
  if(!sdRemove(IOTA_UPDATE_KEY_PATH)) return returnFail(F("Unsafe SD delete"), 409);
  File f = SD.open(IOTA_UPDATE_KEY_PATH, FILE_WRITE);
  if( ! f){
    server.send(500, txtPlain_P, F("Cannot write the update key."));
    return;
  }
  f.write((const uint8_t*)key.c_str(), 64);
  f.close();
  log("Updater: update key set.");
  server.send(200, txtPlain_P, F("Update key set."));
}

void handleDSTtest(){
    uint32_t begin = server.arg(F("begin")).toInt();
    uint32_t end = server.arg(F("end")).toInt();
    xbuf buf;
    while(begin <= end){
      buf.printf_P(PSTR("UTC %d, %s, Local %d, %s, UTC %d, %s"),
        begin, datef(begin).c_str(),
        localTime(begin), datef(localTime(begin)).c_str(),
        UTCtime(localTime(begin)), datef(UTCtime(localTime(begin))).c_str());
      if(begin != UTCtime(localTime(begin))){
        buf.print(" FAILED");
      }
      buf.println();
      begin += 60;
      if(buf.available() > 8000){
        buf.println("too big");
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
  sprintf(buf,"%04x\r",bufPos-6);
  *(buf+5) = '\n';
  memcpy(buf+bufPos,"\r\n",2);
  return server.client().write(buf,bufPos+2);
}