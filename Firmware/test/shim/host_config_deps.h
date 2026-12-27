// Host test stand-ins for what setConfig.cpp uses beyond scripts: device globals, paths, the uploader
// registry and PVOutput (fakes that record their config), SPIFFS (in memory).
#pragma once
#include <map>
#include "host_iotawatt.h"
#include "host_script_deps.h"
#include "host_channel_deps.h"
#include "IotaLog.h"
bool loadConfig(bool upstream = false);
#include "timeServices.h"

#define IOTA_CONFIG_PATH      "/config.txt"
#define IOTA_CONFIG_NEW_PATH  "/config+1.txt"
#define IOTA_CONFIG_OLD_PATH  "/config-1.txt"
#define IOTA_CONFIG_BAD_PATH  "/config-bad.txt"
#define IOTA_TABLE_PATH       "/tables.txt"
#define MAXINPUTS 15
#define pin_CS_ADC0 0
#define pin_CS_ADC1 2

#ifndef IOTAWATT_HOST_AUTH  // already provided by the web/utility shims in test_auth
inline bool authNeedsRealm(){ return false; }
inline uint8_t   getNewConfig = false;
inline int32_t   localTimeDiff = 0;
inline tzRule*   timezoneRule = nullptr;
inline char*     deviceName = nullptr;
inline void authNameLoaded(char*, bool){}
inline bool usableRealm(const char*, size_t){ return false; }   // asked only when authNeedsRealm() says so
inline uint8_t*  adminH1 = nullptr;            // set: passwords are in use (B144)
inline bool      webuiFromSD = false;
inline char*     HTTPSproxy = nullptr;
inline uint8_t   configSHA256[32];
inline ScriptSet* outputs = new ScriptSet();
inline IotaLog   Current_log;
#endif
inline char*     ntpServers = nullptr;
inline uint32_t  timeSynchInterval = 3600;
inline bool      wifiRoam = true;
inline float     VrefVolts = 2.5;
inline uint8_t   ADC_selectPin[2] = {pin_CS_ADC0, pin_CS_ADC1};
inline bool      hasRTC = true;
inline int16_t*  masterPhaseArray = nullptr;

String JsonSummary(File file, int depth);
char*  JsonDetail(File file, JsonArray locator);
#ifndef IOTAWATT_HOST_AUTH
// SPIFFS in memory
inline std::map<std::string, std::string> hostSpiffs;
#include "host_flash.h"
inline bool   spiffsFileExists(const char* p) { return hostSpiffs.count(p); }
#endif
inline bool spiffsRename(const char* from, const char* to) {
  if(!hostSpiffs.count(from)) return false;
  hostSpiffs[to] = hostSpiffs[from]; hostSpiffs.erase(from); return true;
}
struct HostFlashWriter {
  std::string& file;
  explicit operator bool() const { return true; }
  size_t write(const uint8_t* bytes, size_t n){ file.append((const char*)bytes,n); return n; }
  void close() {}
};
inline HostFlashWriter spiffsOpenWrite(const char* path){
  hostSpiffs[path].clear();
  return {hostSpiffs[path]};
}
#ifndef IOTAWATT_HOST_AUTH
inline String spiffsRead(const char* p) { auto it = hostSpiffs.find(p); return it == hostSpiffs.end() ? String() : String(it->second); }
inline size_t spiffsWrite(const char* p, String c, bool append = false) {
  if (append) hostSpiffs[p] += c.str(); else hostSpiffs[p] = c.str(); return c.length();
}

// Uploaders: record the config each one is given.
class Uploader {
 public:
  std::string name, lastConfig; bool accept = true, ended = false;
  virtual ~Uploader() {}
  virtual bool config(const char* json) { lastConfig = json ? json : ""; return accept; }
  virtual void end() { ended = true; }
};
inline const char* hostUploaderNames[] = {"Emoncms", "influxDB", "influxDB2", nullptr};
inline std::map<std::string, Uploader*> hostUploaders;
inline bool hostUploaderAccept = true;
inline char** get_uploader_list() { return (char**)hostUploaderNames; }
inline Uploader* new_uploader(const char* id) {
  auto& u = hostUploaders[id]; if (!u) { u = new Uploader(); u->name = id; } u->accept = hostUploaderAccept; return u;
}
inline bool delete_uploader(const char* id) {
  auto it = hostUploaders.find(id); if (it == hostUploaders.end()) return false;
  delete it->second; hostUploaders.erase(it); return true;
}

class PVoutput_uploader {
 public:
  std::string lastConfig; bool ended = false;
  bool config(const char* json) { lastConfig = json ? json : ""; return true; }
  void end() { ended = true; }
};
inline PVoutput_uploader* PVoutput = nullptr;
#endif
