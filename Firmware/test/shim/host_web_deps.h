// Host test stand-ins for the web server (webServer.cpp): a fake ESP8266WebServer that
// records responses, IPAddress, sampling and update hooks, auth storage, and the status globals.
// Builds on the uploader stand-ins so /status can report real uploader objects.
#pragma once
#ifndef MAX_SAMPLES
#define MAX_SAMPLES 1000                           // as IotaWatt.h
#endif
#if defined(IOTAWATT_HOST_WEB) && !defined(IOTAWATT_HOST_INTEGRATOR)
#define IOTAWATT_WEB_BUILD_INTEGRATOR
#define IOTAWATT_HOST_INTEGRATOR
#endif
#include "host_uploader_deps.h"
#include "host_xbuf.h"
#include "host_channel_deps.h"
#include "host_recovery.h"
#include "uploaders/Uploader.h"

#include "firmwareIdentity.h"
#define IOTA_SYSTEM_DIR       "/iotawatt/"            // as IotaWatt.h
#define IOTA_CURRENT_LOG_PATH "/iotawatt/iotalog.log"
#define IOTA_MESSAGE_LOG_PATH "/iotawatt/iotamsgs.txt"
#define IOTA_HISTORY_LOG_PATH "/iotawatt/histlog.log"
#define IOTA_INTEGRATIONS_DIR "/iotawatt/integrations/"
#define IOTA_AUTH_PATH        "/iotawatt/auth.txt"
#define IOTA_CONFIG_OLD_PATH  "/config-1.txt"
#define IOTA_CONFIG_PATH      "/config.txt"
#define IOTA_CONFIG_NEW_PATH  "/config+1.txt"

// ---- fake web server ----
enum HTTPMethod { HTTP_ANY, HTTP_GET, HTTP_HEAD, HTTP_POST, HTTP_PUT, HTTP_PATCH, HTTP_DELETE, HTTP_OPTIONS };
#define CONTENT_LENGTH_UNKNOWN ((size_t)-1)
enum HTTPUploadStatus { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
struct HTTPUpload { HTTPUploadStatus status; String filename, name, type; size_t totalSize = 0, currentSize = 0, contentLength = 0; uint8_t buf[2048]; };
struct ESP8266WebServer {
  enum ClientFuture { CLIENT_MUST_STOP, CLIENT_REQUEST_CAN_CONTINUE, CLIENT_IS_GIVEN, CLIENT_REQUEST_IS_HANDLED };
  using ContentTypeFunction = void*;
};
struct HostClient {
  uint8_t netifIndex = 1; // STA, independent of the peer and local addresses
  IPAddress local = WiFi.localIP();
  IPAddress localIP(){ return local; }
  const char* peekBuffer(){ return received.data(); }
  size_t span = SIZE_MAX;
  size_t peekAvailable(){ if(received.empty() && idleMs) hostMillis += idleMs; return std::min(span,received.size()); }
  uint32_t idleMs = 0;
  void peekConsume(size_t count){ received.erase(0, count); }
  bool stopped = false; std::string written;
  bool gone = false;                               // a client that disappeared mid-reply (B127)
  bool connected() { return ! stopped && ! gone; }
  void stop(unsigned = 0) { stopped = true; }
  unsigned timeout = 5000, writes = 0, shortAt = 0;
  bool noDelay = false, sawNoDelay = false;
  unsigned getTimeout() const { return timeout; }
  void setTimeout(unsigned ms){ timeout = ms; }
  bool getNoDelay() const { return noDelay; }
  void setNoDelay(bool nd){ noDelay = nd; sawNoDelay |= nd; }
  // Optional two-MSS send buffer. One millisecond per poll while a flight
  // is outstanding; a cumulative ACK releases the flight after ackMs.
  uint32_t ackMs = 0, firstSent = 0;
  unsigned unacked = 0;
  int availableForWrite(){
    if(unacked){
      ++hostMillis;
      if(millis() - firstSent >= ackMs) unacked = 0;
    }
    return 2920 - int(unacked);
  }
  bool finalChunk = false, capture = false, http10 = false;
  bool headerDone = false;
  char capturedHeader[128] = {};
  size_t capturedHeaderLen = 0;
  std::string rxWire;
  size_t chunkRem = 0;
  int chunkState = 0;                              // 0=size line, 1=body, 2=body CRLF, 3=done
  std::string* sink = nullptr;
  uint32_t stall = 0;
  unsigned stallAt = 0;
  int disconnectAfter = -1;
  std::string received;                            // S37: unread request bytes (webCloseRefused drains them)
  int available() { return (int)received.size(); }
  int read(uint8_t* b, size_t n) { n = std::min(n, received.size()); memcpy(b, received.data(), n); received.erase(0, n); return (int)n; }
  IPAddress ip = IPAddress(192, 168, 1, 10);       // tests may change the caller
  IPAddress remoteIP() { return ip; }
  bool aborted = false;
  void abort(){ aborted = stopped = true; }
  size_t write(const char* b, size_t n) { return write((const uint8_t*)b,n); }
  size_t write(const uint8_t* b, size_t n) {
    ++writes;
    auto data = (const char*)b;
    size_t sent = writes == shortAt ? (n ? n - 1 : 0) : n;
    if(sink){
      if(writes == stallAt) stall = 10000;
      hostMillis += std::min(stall, timeout);
      if(stall >= timeout) sent = 0;
      if(sent){
        if(ackMs){
          if(unacked + sent > 2920) return 0;
          if(!unacked) firstSent = millis();
          unacked += sent;
        }
        rxWire.append(data, sent);
        // Track zero-chunk completion explicitly in strict chunked parser.
        if(!headerDone){
          size_t end = rxWire.find("\r\n\r\n");
          if(end != std::string::npos){
            capturedHeaderLen = std::min(end + 4, sizeof(capturedHeader) - 1);
            memcpy(capturedHeader, rxWire.data(), capturedHeaderLen);
            capturedHeader[capturedHeaderLen] = '\0';
            rxWire.erase(0, end + 4);
            headerDone = true;
          }
        }
        if(headerDone){
          if(http10){
            sink->append(rxWire);
            rxWire.clear();
          } else {
            while(!rxWire.empty() && chunkState != 3){
              if(chunkState == 0){
                size_t eol = rxWire.find("\r\n");
                if(eol == std::string::npos) break;
                char* endp = nullptr;
                std::string hex = rxWire.substr(0, eol);
                unsigned long len = strtoul(hex.c_str(), &endp, 16);
                if(!eol || !endp || size_t(endp - hex.c_str()) != eol) break;
                rxWire.erase(0, eol + 2);
                if(len == 0){
                  chunkState = 4; // awaiting terminating CRLF after 0\r\n
                } else {
                  chunkRem = len;
                  chunkState = 1;
                }
              } else if(chunkState == 1){
                size_t take = std::min(chunkRem, rxWire.size());
                sink->append(rxWire.data(), take);
                rxWire.erase(0, take);
                chunkRem -= take;
                if(!chunkRem) chunkState = 2;
              } else if(chunkState == 2){
                if(rxWire.size() < 2) break;
                if(rxWire[0] != '\r' || rxWire[1] != '\n') break;
                rxWire.erase(0, 2);
                chunkState = 0;
              } else if(chunkState == 4){
                if(rxWire.size() < 2) break;
                if(rxWire[0] != '\r' || rxWire[1] != '\n') break;
                rxWire.erase(0, 2);
                finalChunk = true;
                chunkState = 3;
              }
            }
          }
        }
        if(disconnectAfter > 0 && !--disconnectAfter) gone = true;
      }
    }
    if(!sink || capture) written.append(data, sent);
    return sent;
  }
  size_t write(File& f) { uint8_t b[512]; int n; size_t t = 0; while ((n = f.read(b, sizeof b)) > 0) { written.append((char*)b, n); t += n; } return t; }
};
typedef HostClient WiFiClient;
struct HostResponse {
  int code; std::string type, body;
  HostResponse(int c, std::string t, std::string b) : code(c), type(std::move(t)), body(std::move(b)) {
    if(code == 403){ fputs("a 403 can cut the caller off from the meter (#195)\n", stderr); abort(); }
  }
};
inline void (*hostRequestReset)() = nullptr;     // S37: auth.cpp's per-request login, cleared by reset()
class HostWebServer {
 public:
  std::map<std::string, std::string> argv, reqHeaders, sentHeaders;
  std::string _uri = "/"; HTTPMethod _method = HTTP_GET;
  std::vector<HostResponse> responses; std::string content; size_t contentLength = 0;
  int sendsBeforeGone = -1;                        // models a client that disappears mid-reply (B127)
  void chunkSent() { if(sendsBeforeGone > 0 && --sendsBeforeGone == 0) _client.gone = true; }
  HostClient _client; HTTPUpload _upload;
  uint32_t millisPerChunk = 0;                    // models the time each streamed chunk takes
  void reset() { if(hostRequestReset) hostRequestReset(); millisPerChunk = 0; argv.clear(); reqHeaders.clear(); sentHeaders.clear(); responses.clear(); content.clear(); _client = HostClient(); _uri = "/"; _method = HTTP_GET; _keepAlive = true; sendsBeforeGone = -1; }
  bool hasArg(const char* k) { return argv.count(k); }
  bool hasArg(const String& k) { return hasArg(k.c_str()); }
  String arg(const char* k) { auto it = argv.find(k); return it == argv.end() ? String() : String(it->second); }
  String arg(const String& k) { return arg(k.c_str()); }
  int args() { return (int)argv.size(); }
  String argName(int i) { auto it = argv.begin(); std::advance(it, i); return String(it->first); }
  String arg(int i) { if(i < 0 || i >= (int)argv.size()) return String(); auto it = argv.begin(); std::advance(it, i); return String(it->second); }
  String uri() { return String(_uri); }
  String hostHeader() { return header("Host"); }
  HTTPMethod method() { return _method; }
  bool _keepAlive = true;
  void keepAlive(bool on) { _keepAlive = on; }
  void send(int code, const char* type, const String& body) { responses.push_back({code, type ? type : "", body.str()}); }
  void send(int code, const String& type, const String& body) { send(code, type.c_str(), body); }
  void send(int code, const char* type, const char* body) { send(code, type, String(body)); }
  void send(int code, const char* type = "") { send(code, type, String()); }
  void send_P(int code, const char* type, const char* data, size_t n) {
    // ESP8266WebServer::sendContent suppresses the payload, not its length, for HEAD.
    contentLength = n;
    responses.push_back({code, type ? type : "", _method == HTTP_HEAD ? std::string() : std::string(data, n)});
  }
  void sendHeader(const String& n, const String& v, bool = false) { sentHeaders[n.str()] = v.str(); }
  void setContentLength(size_t n) { contentLength = n; }
  void sendContent(const String& s) { chunkSent(); content += s.str(); hostMillis += millisPerChunk; }
  void sendContent(const char* s, size_t n) { chunkSent(); content.append(s, n); hostMillis += millisPerChunk; }
  void endDownload(){ downloadEnded = millis(); }
  uint32_t downloadEnded = 0;
  void beginEdit(){ _method = HTTP_POST; reqHeaders.clear(); }
  bool editHeader(const String& name, const String& value){ reqHeaders[name.str()] = value.str(); return true; }
  bool allocateUpload(){ _upload = {}; return true; }
  void endEdit(){ _upload = {}; }
  unsigned dispatches = 0;
  void handleClient(){ ++dispatches; }
  bool streamHeader(String& header, const char* type, size_t length){
    setContentLength(length);
    send(200,type,"");
    _client.sink = &content;
    _client.stall = millisPerChunk;
    _client.disconnectAfter = sendsBeforeGone;
    if(length != CONTENT_LENGTH_UNKNOWN){
      _client.http10 = true; // decode raw body, not chunk framing
      header = String("HTTP/1.1 200 OK\r\nContent-Length: ") + String(length) + "\r\n\r\n";
      return false;
    }
    header = _client.http10 ? "HTTP/1.0 200 OK\r\nConnection: close\r\n\r\n" : "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    return !_client.http10;
  }
  HostClient& client() { return _client; }
  HTTPUpload& upload() { return _upload; }
  bool hasHeader(const char* n) { return reqHeaders.count(n); }
  String header(const char* n) { auto it = reqHeaders.find(n); return it == reqHeaders.end() ? String() : String(it->second); }
  bool hasHeader(const __FlashStringHelper* n) { return hasHeader(reinterpret_cast<const char*>(n)); }   // FPSTR names
  String header(const __FlashStringHelper* n) { return header(reinterpret_cast<const char*>(n)); }
  template <class F> size_t streamFile(F& f, const String& type) { responses.push_back({200, type.str(), ""}); return _client.write(f); }
  template <class... A> void on(A&&...) {}
  template <class... A> void onNotFound(A&&...) {}
  template <class... A> void collectHeaders(A&&...) {}
  void begin() {}
};
inline HostWebServer server;
inline bool serverAvailable = true;
inline bool webuiFromSD = false;

// ---- status globals ----
inline TimePolicy::Status hostTime;
inline const TimePolicy::Status& timeStatus(){ return hostTime; }
inline IotaLogRecord statRecord;
inline uint64_t  spiSkips = 0, sampleSkips = 0;
inline float     samplesPerCycle = 640, cycleSampleRate = 40;
inline uint32_t  programStartTime = 0, wifiConnectTime = 0;
#ifndef IOTAWATT_HOST_HISTORY
inline bool      RTCrunning = true;
#endif
inline bool      RTClowBat = false, localAccess = false;
inline uint8_t*  adminH1 = nullptr;
inline uint8_t*  userH1 = nullptr;
inline ScriptSet* outputs = new ScriptSet();

// ---- hooks the handlers call (recorded) ----
inline bool hostAuthResult = true;
inline std::vector<uint32_t> hostWDTFeeds;        // B147: dataLogWDTFeed() calls during uploads (the real
#ifndef IOTAWATT_HOST_HISTORY
inline void dataLogWDTFeed(){ hostWDTFeeds.push_back(hostMillis); }   // one is dataLog.cpp's, tested there)
#endif
#ifndef IOTAWATT_HOST_AUTH                         // these come from the real auth.cpp in its own tests
inline int hostSavedPwds = 0;
inline bool authLocalRead() { return false; }
inline bool authSavePwds(bool*) { hostSavedPwds++; return !SD.failCreate; }
inline void requestAuth() {
  server.sendHeader("WWW-Authenticate", "challenge");
  server.send(401, "text/plain", "auth");
}
inline std::string hostDecidedAuthorization;        // S37: what the request hook passed to authDecide()
inline int hostDecides = 0;
inline void authDecide(const char*, const String&, const String& a, uint32_t) { hostDecides++; hostDecidedAuthorization = a.str(); }
inline String calcH1(const char* user, const char* realm, const char* pwd) {
  // Stand-in for MD5(user:realm:pwd) (the device's ROM MD5 isn't on the host): any 32 hex digits that
  // depend on all three inputs serve the handler logic under test.
  std::string s = std::string(user ? user : "") + ":" + (realm ? realm : "") + ":" + (pwd ? pwd : "");
  uint64_t h = 1469598103934665603ULL, g = 1099511628211ULL; for (char c : s) { h ^= (uint8_t)c; h *= g; g = g * 31 + 7; }
  char out[33]; snprintf(out, sizeof out, "%016llx%016llx", (unsigned long long)h, (unsigned long long)(h * 0x9E3779B97F4A7C15ULL)); return String(out);
}
#endif
inline float hostVrms = 121.5f;
inline int   hostSampleCycleRc = 0;
inline float sampleVoltage(uint8_t, float) { return hostVrms; }
inline float samplePhase(uint8_t, uint8_t, int) { return 1.25f; }
inline int   sampleCycle(IotaInputChannel*, IotaInputChannel*, int = 0, int = 0) { return hostSampleCycleRc; }
inline void  getSamples() { server.send(200, "text/plain", "samples"); }
#ifndef IOTAWATT_HOST_FEED                         // the real GetFeedData.cpp in its own tests
inline uint32_t getFeedData() { return 0; }          // GetFeedData.cpp: uint32_t getFeedData()
#else
uint32_t getFeedData();
#endif
inline std::vector<std::pair<std::string, std::string>> hostWifiSwitches;   // wifiSwitchStart() calls (WiFi.cpp)
inline uint32_t wifiRestarts = 3, wifiReconnects = 0;
inline uint64_t sampleAttempts = 0;
constexpr int STATION_IF = 0, SOFTAP_IF = 1;
struct WebConnection {
  static uint8_t index(WiFiClient& client){ return client.netifIndex; }
};
inline bool hostPortal = false;
inline bool wifiPortalActive(){ return hostPortal; }
inline int hostSetupUses = 0;
inline void wifiPortalUsed(){ hostSetupUses++; }
inline void wifiForget(){ WiFi.disconnect(false); }
inline bool   hostWifiSwitching = false, hostWifiRefuse = false;
inline String hostWifiScan;                       // "" = still scanning
inline bool   wifiSwitchStart(const String& s, const String& p) { if(hostWifiRefuse) return false; hostWifiSwitches.push_back({s.str(), p.str()}); return true; }
inline bool   wifiSwitching() { return hostWifiSwitching; }
inline String wifiScanJson() { return hostWifiScan; }
inline uint8_t getNewConfig = false;
inline uint8_t configSHA256[32];

#include "host_flash.h"
inline String spiffsRead(const char* p) { return hostSpiffs.count(p) ? String(hostSpiffs[p]) : String(); }
inline bool   spiffsRemove(const char* p, bool = true) { return hostSpiffs.erase(p); }
inline bool spiffsPublishEdit(const char* stage, const char* path){
  if(!hostSpiffs.count(stage)) return false;
  hostSpiffs[path] = hostSpiffs[stage]; hostSpiffs.erase(stage); return true;
}
inline String spiffsDirectory(String) { return String("[]"); }

// ---- uploaders reported by /status ----
inline std::vector<Uploader*> hostWebUploaders;
inline const char* hostWebUploaderNames[] = {"Emoncms", "influxDB", "influxDB2", nullptr};
inline char** get_uploader_list() { return (char**)hostWebUploaderNames; }
inline Uploader* get_uploader_instance(const char* id) {
  for (auto* u : hostWebUploaders) if (u && strcmp(u->id(), id) == 0) return u; return nullptr;
}
class PVoutput_uploader {
 public:
  void invalidateBase(){}
  void getStatusJson(JsonObject& s) { s["id"] = "PVoutput"; s["status"] = "stopped"; }
};
inline PVoutput_uploader* PVoutput = nullptr;
#ifdef IOTAWATT_WEB_BUILD_INTEGRATOR
#include "integrator.cpp"  // exercise real integration log transitions through /command and /status
#endif
#ifndef IOTAWATT_HOST_HISTORY
inline unsigned hostReadMs = 0;
inline int logReadKey(IotaLogRecord* r) { hostMillis += hostReadMs; return Current_log.readKey(r); }   // history log not open
inline uint32_t logFirstKey() { return Current_log.firstKey(); }
inline uint32_t logLastKey() { return Current_log.lastKey(); }
#endif
