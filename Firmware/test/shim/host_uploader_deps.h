// Host test stand-ins for the uploaders (Uploader, influxDB v1/v2, Emoncms) and the real utilities.cpp:
// a fake asyncHTTPrequest that records each request and returns scripted responses, WiFi, the
// scheduler's NewService, HTTP tokens, a deterministic random(), and the device globals they use.
#pragma once
#define IOTAWATT_HOST_REAL_UTILITIES                 // this suite builds the real utilities.cpp
#include "trace.h"                                   // T_* ids; must precede the no-op trace() macro
#include <deque>
#include <functional>
#include <map>
#include "host_iotawatt.h"
#ifndef IOTA_REAL_HTTP                               // test/alloc/test_transport links the vendored transport
#include "host_xbuf.h"
#endif
#include "host_script_deps.h"
#include "jsonUtil.h"
#include "IotaLog.h"
#include "timeServices.h"
#include "utilities.h"
#include <SHA256.h>
#include <AES.h>
#include <Ed25519.h>

// ---- globals ----
inline int32_t   localTimeDiff = 0;
inline tzRule*   timezoneRule = nullptr;
inline char*     HTTPSproxy = nullptr;
inline IotaLog   Current_log;
uint32_t logLastKey();
inline IotaLog   History_log(256, 60, 3650, 0);
inline int32_t   uploaderBufferLimit = 3000;
inline int32_t   uploaderBufferTotal = 6000;
inline uint32_t  bingoTime = 0x7FFFFFFF;            // hostMicros is 0 on the host: never "time to sample"
#ifndef IOTAWATT_HOST_TIMEWARP
inline TimePolicy::Status hostTime;
inline const TimePolicy::Status& timeStatus(){ return hostTime; }
inline uint32_t  hostUTC = 1795561084;
inline uint32_t  UTCtime() { return hostUTC; }
inline uint32_t  UTCtime(uint32_t local) { return local2UTC(local); }
#endif
inline uint8_t   publicKey[32];
inline char*     deviceName = (char*)"IotaWatt";
inline const char hexcodes_P[] = "0123456789abcdef";                 // as common.cpp
inline const char base64codes_P[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
inline int hostSpiffsWrites = 0;
inline std::map<std::string, std::string> hostSpiffs;
inline bool spiffsFileExists(const char* p){ return hostSpiffs.count(p); }
inline size_t spiffsWrite(const char* p, uint8_t* buf, size_t n, bool append = false){
  ++hostSpiffsWrites;
  if(!append) hostSpiffs[p].clear();
  hostSpiffs[p].append((const char*)buf,n);
  return n;
}
inline size_t spiffsWrite(const char* p, String s, bool append = false){
  return spiffsWrite(p,(uint8_t*)s.c_str(),s.length(),append);
}

// ---- WiFi, HTTP tokens, scheduler ----
constexpr int WIFI_AP = 2;
struct HostWiFi {
  int mode = 1;
  int getMode(){ return mode; }
  IPAddress apIP{192,168,4,1}, staIP{192,168,1,50};
  IPAddress softAPIP(){ return apIP; }
  IPAddress subnetMask(){ return IPAddress(255,255,255,0); }
  bool connected = true; int disconnects = 0;
  bool isConnected() { return connected; }
  String SSID() { return String("TestNet"); }
  IPAddress localIP() { return staIP; }
  int channel() { return 6; }
  int RSSI() { return -61; }
  String macAddress() { return String("AA:BB:CC:DD:EE:FF"); }
  void disconnect(bool = false) { disconnects++; }
};
inline HostWiFi WiFi;
inline int hostHttpTokens = 0;                       // tokens issued
inline int hostHttpHeld = 0;                         // issued and not yet released
inline bool hostHttpBusy = false;                     // another service has the only slot
inline uint32_t HTTPreserve(uint16_t, bool = false) { if(hostHttpBusy) return 0; ++hostHttpHeld; return ++hostHttpTokens; }
inline void HTTPrelease(uint32_t token) { if (token) --hostHttpHeld; }

#ifndef IOTAWATT_HOST_TIMEWARP
enum priorities : uint8_t { priorityLow = 1, priorityMed = 2, priorityHigh = 3 };
struct serviceBlock;
typedef std::function<uint32_t(struct serviceBlock*)> Service;
struct serviceBlock {
  serviceBlock* next = nullptr; uint32_t scheduleTime = 1; Service service; void* serviceParm = nullptr;
  priorities priority = priorityMed; uint8_t taskID = 0;
};
inline std::vector<serviceBlock*> hostServices;
inline serviceBlock* NewService(Service s, const uint8_t taskID = 0, void* parm = 0) {
  auto* b = new serviceBlock(); b->service = s; b->taskID = taskID; b->serviceParm = parm; hostServices.push_back(b); return b;
}
#else
#include "serviceBlock.h"
#endif

// ---- deterministic random() and ESP.random() fill hook (Emoncms IVs) ----
inline uint32_t hostRandomSeed = 1;
inline long random(long howbig) { hostRandomSeed = hostRandomSeed * 1103515245u + 12345u; return (hostRandomSeed >> 16) % howbig; }
inline uint8_t* hostFillRandom(uint8_t* buf, size_t len) {
  for (size_t i = 0; i < len; ++i) buf[i] = uint8_t(random(256));
  return buf;
}

#ifndef IOTA_REAL_HTTP
// ---- fake HTTP ----
struct HostHttpRequest { std::string method, url, body; std::map<std::string, std::string> headers; };
struct HostHttpReply {
  int code; std::string text; std::map<std::string, std::string> headers = {};
  std::string (*respond)(const HostHttpRequest&) = nullptr;
};
inline std::vector<HostHttpRequest> hostHttpLog;
inline std::deque<HostHttpReply> hostHttpReplies;    // code 0: the request is never answered
inline int hostHttpAborts = 0;
inline int hostHttpLive = 0;                          // requests allocated and not yet deleted
inline bool hostSendFails = false;                    // the next send() consumes the body, then fails
inline bool hostResponseNoRAM = false;                // the next non-empty responseText() finds no buffer
class asyncHTTPrequest {
 public:
  asyncHTTPrequest() { ++hostHttpLive; }
  ~asyncHTTPrequest() { --hostHttpLive; }
  bool open(const char* method, const char* url) { _cur = HostHttpRequest(); _cur.method = method; _cur.url = url; _state = 1; return true; }
  void setReqHeader(const char* n, const char* v) { if(!v) ::abort(); _cur.headers[n] = v; } // the library calls strlen(v)
  void setTimeout(int) {}
  void setRxLimit(size_t = 0) {}
  // The whole reply is ready at once here, so a reader set with onData() is never called: the
  // uploader reads it all at completion. test/alloc/test_transport covers the real callback.
  void onData(std::function<void(void*, asyncHTTPrequest*, size_t)>, void* = nullptr) {}
  void setDebug(bool) {}
  bool debug() { return false; }
  bool send() { return finish(); }
  bool send(const char* body) { _cur.body = body ? body : ""; return finish(); }
  bool send(xbuf* b, size_t n) { std::string s(n, 0); b->read((uint8_t*)&s[0], n); _cur.body = s; if (hostSendFails) return hostSendFails = false; return finish(); }
  int  readyState() { return _state; }
  void abort() { hostHttpAborts++; if (_state != 4) { _state = 4; _code = -11; } }   // HTTPCODE_TIMEOUT
  int  responseHTTPcode() { return _code; }
  String responseText() { // as the library: no buffer gives "" and changes the code
    if(hostResponseNoRAM && _text.size()){ hostResponseNoRAM = false; _code = -8; return String(); } // HTTPCODE_TOO_LESS_RAM
    return String(_text);
  }
  size_t available() { return _text.size() - _readPos; }
  size_t responseRead(uint8_t* b, size_t n) { n = std::min(n, available()); memcpy(b, _text.data() + _readPos, n); _readPos += n; return n; }
  typedef const __FlashStringHelper* FSH;      // the device library also takes flash strings
  void setReqHeader(FSH n, const char* v) { setReqHeader(reinterpret_cast<const char*>(n), v); }
  void setReqHeader(FSH n, FSH v) { setReqHeader(reinterpret_cast<const char*>(n), reinterpret_cast<const char*>(v)); }
  bool respHeaderExists(FSH n) { return respHeaderExists(reinterpret_cast<const char*>(n)); }
  char* respHeaderValue(FSH n) { return respHeaderValue(reinterpret_cast<const char*>(n)); }
  bool respHeaderExists(const char* n) { return _hdrs.count(n); }
  char* respHeaderValue(const char* n) { auto it = _hdrs.find(n); return it == _hdrs.end() ? nullptr : (char*)it->second.c_str(); }
 private:
  bool finish() {
    hostHttpLog.push_back(_cur);
    if (hostHttpReplies.empty()) { _code = -4; _text = ""; }     // no reply scripted: like a timeout
    else if (hostHttpReplies.front().code == 0) { hostHttpReplies.pop_front(); _code = 0; _state = 1; return true; }  // never answered
    else {
      const auto& reply = hostHttpReplies.front();
      _code = reply.code; _text = reply.respond ? reply.respond(_cur) : reply.text; _hdrs = reply.headers;
      hostHttpReplies.pop_front();
    }
    _readPos = 0;
    _state = 4; return true;
  }
  HostHttpRequest _cur; int _state = 0, _code = 0; std::string _text; size_t _readPos = 0;
  std::map<std::string, std::string> _hdrs;
};
#endif
